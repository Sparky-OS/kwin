/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
// An output's colour intensity (Sparky Stereo OS row 687) as the DRM output pass applies it: the scanout pass's shader
// (MapTexture | TransformColorspace) with setOutputIntensityUniforms(), on the GPU the test runs on, into
// targets of 8, 10, 12 and 16 bits per channel. Every value is compared with the same arithmetic done here in double; greys
// must not move at all, Oklab lightness and hue must stay, chroma must scale, a ramp must keep the levels its target
// carries. cost() prints what the pass costs on this GPU (information, not a check).
#include <QTest>

#include "core/colorspace.h"
#include "opengl/eglcontext.h"
#include "opengl/egldisplay.h"
#include "opengl/glframebuffer.h"
#include "opengl/glshader.h"
#include "opengl/glshadermanager.h"
#include "opengl/gltexture.h"
#include "opengl/outputintensity.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <time.h>

using namespace KWin;

namespace
{

using Vec = std::array<double, 3>;
using Mat = std::array<Vec, 3>;

Mat fromQMatrix(const QMatrix4x4 &m)
{
    Mat r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i][j] = m(i, j);
        }
    }
    return r;
}

Vec mul(const Mat &m, const Vec &v)
{
    return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
            m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
            m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]};
}

Mat mul(const Mat &a, const Mat &b)
{
    Mat r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                r[i][j] += a[i][k] * b[k][j];
            }
        }
    }
    return r;
}

Mat inverse(const Mat &m)
{
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    Mat r;
    r[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
    r[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
    r[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
    r[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
    r[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
    r[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
    r[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
    r[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
    r[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
    return r;
}

// Oklab (Bjorn Ottosson, 2020, https://bottosson.github.io/posts/oklab/)
const Mat xyzToLms{{{0.8189330101, 0.3618667424, -0.1288597137}, {0.0329845436, 0.9293118715, 0.0361456387}, {0.0482003018, 0.2643662691, 0.6338517070}}};
const Mat lmsToLab{{{0.2104542553, 0.7936177850, -0.0040720468}, {1.9779984951, -2.4285922050, 0.4505937099}, {0.0259040371, 0.7827717662, -0.8086757660}}};
const Mat labToLms{{{1.0, 0.3963377774, 0.2158037573}, {1.0, -0.1055613458, -0.0638541728}, {1.0, -0.0894841775, -1.2914855480}}};

// the ColorChecker Classic after November 2014, CIELAB D50 (X-Rite, 2016, as colour-science 0.4 ships it)
const double s_chartLabD50[24][3] = {
    {37.54, 14.37, 14.92}, {64.66, 19.27, 17.5}, {49.32, -3.82, -22.54}, {43.46, -12.74, 22.72}, {54.94, 9.61, -24.79}, {70.48, -32.26, -0.37},
    {62.73, 35.83, 56.5}, {39.43, 10.75, -45.17}, {50.57, 48.64, 16.67}, {30.1, 22.54, -20.87}, {71.77, -24.13, 58.19}, {71.51, 18.24, 67.37},
    {28.37, 15.42, -49.8}, {54.38, -39.72, 32.27}, {42.43, 51.05, 28.62}, {81.8, 2.67, 80.41}, {50.63, 51.28, -14.12}, {49.57, -29.71, -28.32},
    {95.19, -1.03, 2.93}, {81.29, -0.57, 0.44}, {66.89, -0.75, -0.06}, {50.76, -0.13, 0.14}, {35.63, -0.46, -0.48}, {20.64, 0.07, -0.46}};

Vec labD50ToXyz(const double *lab)
{
    const double eps = 216.0 / 24389.0;
    const double kappa = 24389.0 / 27.0;
    const double fy = (lab[0] + 16) / 116;
    const double fx = fy + lab[1] / 500;
    const double fz = fy - lab[2] / 200;
    const auto finv = [&](double f) {
        return f * f * f > eps ? f * f * f : (116 * f - 16) / kappa;
    };
    const double yr = lab[0] > kappa * eps ? fy * fy * fy : lab[0] / kappa;
    const XYZ white = xy{0.3457, 0.3585}.toXYZ();
    return {finv(fx) * white.X, yr * white.Y, finv(fz) * white.Z};
}

// What the output pass does, in double: the same steps as applyOutputIntensity()
struct Intensity
{
    Mat toLms;
    Mat fromLms;
    double scale;

    Intensity(const Colorimetry &container, double s)
        : scale(s)
    {
        Mat m = mul(xyzToLms, mul(fromQMatrix(Colorimetry::BT709.toXYZ()), fromQMatrix(container.relativeColorimetricTo(Colorimetry::BT709))));
        const Vec white = mul(m, Vec{1, 1, 1});
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                m[i][j] /= white[i];
            }
        }
        toLms = m;
        fromLms = inverse(m);
    }
    Vec lab(const Vec &rel) const
    {
        Vec lms = mul(toLms, rel);
        for (double &c : lms) {
            c = std::cbrt(c);
        }
        return mul(lmsToLab, lms);
    }
    Vec relative(const Vec &lab) const
    {
        Vec lms = mul(labToLms, lab);
        for (double &c : lms) {
            c = c * c * c;
        }
        return mul(fromLms, lms);
    }
    static bool inside(const Vec &v)
    {
        return std::ranges::all_of(v, [](double c) {
            return c >= -0.00001 && c <= 1.00001;
        });
    }
    // the screen's range stops the scale before the intensity
    bool limited(const Vec &rel) const
    {
        if (scale <= 1) {
            return false;
        }
        const Vec l = lab(rel);
        if (l[1] * l[1] + l[2] * l[2] < 4.0e-10) {
            return false;
        }
        const Vec base = relative(l);
        const Vec scaled = relative({l[0], l[1] * scale, l[2] * scale});
        return !inside(Vec{rel[0] + scaled[0] - base[0], rel[1] + scaled[1] - base[1], rel[2] + scaled[2] - base[2]});
    }
    Vec apply(const Vec &rel) const
    {
        const Vec l = lab(rel);
        if (l[1] * l[1] + l[2] * l[2] < 4.0e-10) {
            return rel;
        }
        const Vec base = relative(l);
        const auto at = [&](double f) {
            const Vec scaled = relative({l[0], l[1] * f, l[2] * f});
            return Vec{rel[0] + scaled[0] - base[0], rel[1] + scaled[1] - base[1], rel[2] + scaled[2] - base[2]};
        };
        Vec result = at(scale);
        if (scale > 1 && !inside(result)) {
            double in = 1;
            double out = scale;
            for (int i = 0; i < 10; ++i) {
                const double mid = 0.5 * (in + out);
                (inside(at(mid)) ? in : out) = mid;
            }
            result = at(in);
        }
        return result;
    }
};

struct Target
{
    GLenum internalFormat;
    int bits;
};

std::unique_ptr<EglDisplay> s_display;
std::shared_ptr<EglContext> s_context;

std::shared_ptr<ColorDescription> blendingSpace(const QString &name)
{
    // as DrmOutput::createColorDescription() makes an SDR output's description: gamma 2.2 from 0.01 to 200 nits
    const TransferFunction tf(TransferFunction::gamma22, 0.01, 200);
    if (name == QLatin1String("srgb")) {
        return std::make_shared<ColorDescription>(Colorimetry::BT709, tf, 200, 0.01, 200, 200);
    } else if (name == QLatin1String("p3")) {
        const Colorimetry p3(xy{0.680, 0.320}, xy{0.265, 0.690}, xy{0.150, 0.060}, xy{0.3127, 0.3290});
        return std::make_shared<ColorDescription>(p3, tf, 200, 0.01, 200, 200);
    } else {
        // night light at about 4500 K moves the blending white
        return std::make_shared<ColorDescription>(Colorimetry::BT709, tf, 200, 0.01, 200, 200)->withWhitepoint(xyY{0.3608, 0.3635, 1.0});
    }
}

// the test colours of a blending space, as its relative linear values (0 to 1)
struct Sample
{
    QString kind;
    Vec rel;
};

QList<Sample> samples(const Colorimetry &container)
{
    QList<Sample> ret;
    const Mat fromXyz = fromQMatrix(container.fromXYZ());
    const Mat adapt = fromQMatrix(Colorimetry::chromaticAdaptationMatrix(xy{0.3457, 0.3585}.toXYZ(), container.white()));
    for (int i = 0; i < 24; ++i) {
        Vec rgb = mul(fromXyz, mul(adapt, labD50ToXyz(s_chartLabD50[i])));
        for (double &c : rgb) {
            c = std::clamp(c, 0.0, 1.0);
        }
        ret.push_back({i < 18 ? QStringLiteral("chart") : QStringLiteral("neutral"), rgb});
    }
    for (int i = 0; i <= 10; ++i) {
        const double v = std::pow(i / 10.0, 2.2);
        ret.push_back({QStringLiteral("grey"), {v, v, v}});
    }
    for (const Vec &p : {Vec{1, 0, 0}, Vec{0, 1, 0}, Vec{0, 0, 1}, Vec{0, 1, 1}, Vec{1, 0, 1}, Vec{1, 1, 0}}) {
        ret.push_back({QStringLiteral("primary"), p});
        ret.push_back({QStringLiteral("primary"), {p[0] * 0.2176, p[1] * 0.2176, p[2] * 0.2176}});
    }
    for (int i = 0; i < 1024; ++i) {
        const double v = std::pow((0x8000 + i) / 65535.0, 2.2);
        ret.push_back({QStringLiteral("grey ramp"), {v, v, v}});
    }
    for (int i = 0; i < 1024; ++i) {
        ret.push_back({QStringLiteral("red ramp"), {std::pow((0x8000 + i) / 65535.0, 2.2), std::pow(0x4000 / 65535.0, 2.2), std::pow(0x2000 / 65535.0, 2.2)}});
    }
    return ret;
}

uint16_t encode16(double rel)
{
    return uint16_t(std::lround(std::pow(std::clamp(rel, 0.0, 1.0), 1 / 2.2) * 65535));
}

// the samples as a texture of one line: the 16 bits the shadow buffer holds
std::unique_ptr<GLTexture> upload(const QList<Sample> &list)
{
    QImage image(list.size(), 1, QImage::Format_RGBX64);
    auto *line = reinterpret_cast<QRgba64 *>(image.scanLine(0));
    for (int i = 0; i < list.size(); ++i) {
        line[i] = QRgba64::fromRgba64(encode16(list[i].rel[0]), encode16(list[i].rel[1]), encode16(list[i].rel[2]), 0xffff);
    }
    auto texture = GLTexture::upload(image);
    if (texture) {
        texture->setFilter(GL_NEAREST);
    }
    return texture;
}

// the output pass into a target of that format, read back as 16 bits per channel
QList<std::array<uint16_t, 4>> render(GLTexture *texture, GLenum internalFormat, const std::shared_ptr<ColorDescription> &blending, double intensity)
{
    const QSize size = texture->size();
    const auto target = GLTexture::allocate(internalFormat, size);
    if (!target) {
        return {};
    }
    GLFramebuffer framebuffer(target.get());
    if (!framebuffer.valid()) {
        return {};
    }
    ShaderBinder binder(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace);
    QMatrix4x4 projection;
    projection.scale(1, -1);
    projection.ortho(QRectF(QPointF(), size));
    binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, projection);
    binder.shader()->setColorspaceUniforms(blending, blending, RenderingIntent::AbsoluteColorimetricNoAdaptation);
    setOutputIntensityUniforms(binder.shader(), blending, intensity);
    s_context->pushFramebuffer(&framebuffer);
    glDisable(GL_BLEND);
    texture->render(size);
    QList<std::array<uint16_t, 4>> ret(size.width() * size.height());
    glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_SHORT, ret.data());
    s_context->popFramebuffer();
    setOutputIntensityUniforms(binder.shader(), blending, 1.0);
    return ret;
}

double quantized(double encoded, int bits)
{
    const double max = (1 << bits) - 1;
    return std::round(std::clamp(encoded, 0.0, 1.0) * max) / max;
}

double hueDegrees(const Vec &lab)
{
    return std::atan2(lab[2], lab[1]) * 180 / M_PI;
}

double hueDifference(double a, double b)
{
    return std::remainder(b - a, 360.0);
}

}

class OutputIntensityTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void chart_data();
    void chart();
    void ized3d();
    void cost();
    void cleanupTestCase();
};

void OutputIntensityTest::initTestCase()
{
    s_display = EglDisplay::create(eglGetDisplay(EGL_DEFAULT_DISPLAY), nullptr);
    QVERIFY(s_display);
    s_context = EglContext::create(s_display.get(), EGL_NO_CONFIG_KHR, nullptr);
    QVERIFY(s_context);
    QVERIFY(s_context->makeCurrent());
    qInfo("GL_RENDERER %s", reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
    qInfo("GL_VERSION %s", reinterpret_cast<const char *>(glGetString(GL_VERSION)));
}

void OutputIntensityTest::chart_data()
{
    QTest::addColumn<QString>("space");
    QTest::addColumn<double>("intensity");
    QTest::addColumn<int>("format");
    QTest::addColumn<int>("bits");
    for (const QString &space : {QStringLiteral("srgb"), QStringLiteral("p3"), QStringLiteral("nightlight")}) {
        for (double intensity : {0.0, 0.5, 0.8, 1.2, 1.5, 2.0}) {
            // 12 bits too: deep colour is the whole standard (10, 12 and 16 bits per channel)
            for (const auto &[format, bits] : {std::pair{GL_RGBA8, 8}, std::pair{GL_RGB10_A2, 10}, std::pair{GL_RGBA12, 12}, std::pair{GL_RGBA16, 16}}) {
                QTest::addRow("%s-%.1f-%d", qPrintable(space), intensity, bits) << space << intensity << int(format) << bits;
            }
        }
    }
}

void OutputIntensityTest::chart()
{
    QFETCH(QString, space);
    QFETCH(double, intensity);
    QFETCH(int, format);
    QFETCH(int, bits);
    QVERIFY(s_context->makeCurrent());
    const auto blending = blendingSpace(space);
    const Colorimetry &container = blending->containerColorimetry();
    const QList<Sample> list = samples(container);
    const auto texture = upload(list);
    QVERIFY(texture);
    const auto measured = render(texture.get(), format, blending, intensity);
    const auto unchanged = render(texture.get(), format, blending, 1.0);
    QCOMPARE(measured.size(), list.size());
    QCOMPARE(unchanged.size(), list.size());

    const Intensity model(container, intensity);
    const Intensity neutral(container, 1.0);
    const double lsb = 1.0 / ((1 << bits) - 1);
    // the arithmetic of the GPU is single precision: a value may round to the next level at 8 and 10 bits, and stay
    // within a few levels at 16
    const double tolerance = bits == 16 ? 8 * lsb : lsb;
    double worst = 0;
    double worstHue = 0;
    double worstLightness = 0;
    double worstChroma = 0;
    int greysMoved = 0;
    std::set<uint16_t> redLevels;
    std::set<uint16_t> redLevelsPredicted;
    std::set<uint16_t> greyLevels;
    std::set<uint16_t> greyLevelsUnchanged;
    for (int i = 0; i < list.size(); ++i) {
        const Sample &sample = list[i];
        // the input is what the texture holds
        const Vec in{std::pow(encode16(sample.rel[0]) / 65535.0, 2.2), std::pow(encode16(sample.rel[1]) / 65535.0, 2.2), std::pow(encode16(sample.rel[2]) / 65535.0, 2.2)};
        const Vec predicted = model.apply(in);
        Vec got;
        const bool limited = model.limited(in);
        for (int c = 0; c < 3; ++c) {
            // the target's own level (GL widens 8 and 10 bits to 16 on reading back), and the predicted level
            const double max = (1 << bits) - 1;
            const double encoded = std::round(measured[i][c] / 65535.0 * max) / max;
            const double expected = quantized(std::pow(std::max(predicted[c], 0.0), 1 / 2.2), bits);
            const double levelsOff = std::abs(encoded - expected) / lsb;
            // near black the encoding is steep: a linear difference of 2e-5 of white is hundreds of 16-bit levels
            // there; and where the screen's range stops the scale, single and double precision may end the bisection
            // one step apart (a scale (intensity - 1) / 1024 apart)
            const double linearOff = std::abs(std::pow(encoded, 2.2) - std::max(predicted[c], 0.0));
            const bool ok = levelsOff <= tolerance / lsb + 1e-6 || linearOff <= 2e-5 || (limited && linearOff <= 1e-3);
            if (!limited && expected > 0.05) {
                worst = std::max(worst, levelsOff);
            }
            QVERIFY2(ok, qPrintable(QStringLiteral("%1 %2 channel %3: %4 levels (%5 of white in linear light) from the prediction").arg(sample.kind).arg(i).arg(c).arg(levelsOff).arg(linearOff)));
            got[c] = std::pow(encoded, 2.2);
        }
        const bool grey = in[0] == in[1] && in[1] == in[2];
        if (grey) {
            // a grey is never changed: the same bits as the pass without intensity
            if (measured[i] != unchanged[i]) {
                greysMoved++;
            }
        }
        if (sample.kind == QLatin1String("grey ramp")) {
            // levels of the target itself: a driver may keep a 12-bit target in 16 bits
            greyLevels.insert(uint16_t(std::lround(measured[i][0] / 65535.0 * ((1 << bits) - 1))));
            greyLevelsUnchanged.insert(uint16_t(std::lround(unchanged[i][0] / 65535.0 * ((1 << bits) - 1))));
        }
        if (sample.kind == QLatin1String("red ramp")) {
            redLevels.insert(uint16_t(std::lround(measured[i][0] / 65535.0 * ((1 << bits) - 1))));
            redLevelsPredicted.insert(uint16_t(std::lround(quantized(std::pow(std::max(predicted[0], 0.0), 1 / 2.2), bits) * ((1 << bits) - 1))));
        }
        // lightness and hue in Oklab, at 16 bits where the rounding does not hide them
        if (bits == 16 && !grey && (sample.kind == QLatin1String("chart") || sample.kind == QLatin1String("primary"))) {
            const Vec before = neutral.lab(in);
            const Vec after = neutral.lab(got);
            const double chromaBefore = std::hypot(before[1], before[2]);
            const double chromaAfter = std::hypot(after[1], after[2]);
            worstLightness = std::max(worstLightness, std::abs(after[0] - before[0]));
            if (intensity > 0 && chromaBefore > 0.02) {
                worstHue = std::max(worstHue, std::abs(hueDifference(hueDegrees(before), hueDegrees(after))));
            }
            // chroma: scaled by the intensity, or less where the screen's range stops it (never more)
            if (chromaBefore > 0.02) {
                const double ratio = chromaAfter / chromaBefore;
                if (!model.limited(in)) {
                    worstChroma = std::max(worstChroma, std::abs(ratio - intensity));
                }
                QVERIFY(ratio <= intensity + 0.01);
                if (intensity > 1) {
                    QVERIFY(ratio >= 1 - 0.001);
                }
            }
        }
    }
    qInfo("%s intensity %.1f, %d bits: worst %.2f levels from the prediction (values above 5 %% where the screen does not stop the scale); greys moved %d; Oklab lightness %.5f, hue %.3f deg, "
          "chroma off the intensity %.4f where not limited by the screen; grey ramp %zu levels (%zu unchanged), red ramp %zu levels (%zu predicted)",
          qPrintable(space), intensity, bits, worst, greysMoved, worstLightness, worstHue, worstChroma, greyLevels.size(), greyLevelsUnchanged.size(),
          redLevels.size(), redLevelsPredicted.size());
    QCOMPARE(greysMoved, 0);
    QCOMPARE(greyLevels.size(), greyLevelsUnchanged.size());
    // at 8 and 10 bits a ramp has as many levels as predicted (one more or less where a value sits on a rounding
    // tie); at 16 bits single precision moves a few ties (within 1 %)
    const int rampTolerance = bits >= 12 ? std::max(2, int(redLevelsPredicted.size() / 100)) : 1;
    QVERIFY(std::abs(int(redLevels.size()) - int(redLevelsPredicted.size())) <= rampTolerance);
    if (bits == 16) {
        QVERIFY(worstLightness < 0.002);
        QVERIFY(worstHue < 0.2);
    }
}

// The iZ3D pair (ized3d.frag): the intensity on each eye's picture alike, then the panel formula. Formula 0 (CF) with the
// linear transfer: the back panel is the mean of the two eyes, the front panel the right eye's share of their sum, per
// channel. Each eye stepped alone by the output pass is the prediction; at 1 the panels are the published ones.
void OutputIntensityTest::ized3d()
{
    QVERIFY(s_context->makeCurrent());
    const auto blending = blendingSpace(QStringLiteral("srgb"));
    const QList<Sample> left = samples(blending->containerColorimetry());
    QList<Sample> right = left;
    std::reverse(right.begin(), right.end());
    const auto leftTexture = upload(left);
    const auto rightTexture = upload(right);
    QVERIFY(leftTexture && rightTexture);
    const QSize size = leftTexture->size();
    GLTexture *second = rightTexture.get();
    const auto draw = [&](GLShader *shader, int panel, std::optional<double> intensity) {
        const auto target = GLTexture::allocate(GL_RGBA16, size);
        GLFramebuffer framebuffer(target.get());
        ShaderBinder binder(shader);
        QMatrix4x4 projection;
        projection.scale(1, -1);
        projection.ortho(QRectF(QPointF(), size));
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, projection);
        if (intensity) {
            shader->setColorspaceUniforms(blending, blending, RenderingIntent::AbsoluteColorimetricNoAdaptation);
            setOutputIntensityUniforms(shader, blending, *intensity);
        }
        shader->setUniform("leftEye", 0);
        shader->setUniform("rightEye", 1);
        shader->setUniform("panel", panel);
        shader->setUniform("formula", 0);
        shader->setUniform("transfer", 1);
        s_context->pushFramebuffer(&framebuffer);
        glDisable(GL_BLEND);
        glActiveTexture(GL_TEXTURE1);
        second->bind();
        glActiveTexture(GL_TEXTURE0);
        leftTexture->render(size);
        glActiveTexture(GL_TEXTURE1);
        second->unbind();
        glActiveTexture(GL_TEXTURE0);
        QList<std::array<uint16_t, 4>> ret(size.width() * size.height());
        glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_SHORT, ret.data());
        s_context->popFramebuffer();
        return ret;
    };
    const auto published = ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), QStringLiteral(":/opengl/ized3d.frag"));
    const auto shader = ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), QStringLiteral(":/opengl/ized3d.frag"));
    QVERIFY(published && shader);
    for (int panel : {0, 1}) {
        // at 1, the same bits as a shader given no colour uniforms at all (the published pass)
        const auto atOne = draw(shader.get(), panel, 1.0);
        const auto plain = draw(published.get(), panel, std::nullopt);
        int differ = 0;
        int largest = 0;
        for (int i = 0; i < atOne.size(); ++i) {
            for (int c = 0; c < 4; ++c) {
                largest = std::max(largest, std::abs(int(atOne[i][c]) - int(plain[i][c])));
            }
            differ += atOne[i] != plain[i];
        }
        qInfo("ized3d panel %d at 1: %d pixels differ from the pass without colour uniforms, by up to %d levels", panel, differ, largest);
        QCOMPARE(differ, 0);
    }
    for (double intensity : {0.5, 1.5}) {
        const auto leftStepped = render(leftTexture.get(), GL_RGBA16, blending, intensity);
        const auto rightStepped = render(rightTexture.get(), GL_RGBA16, blending, intensity);
        const auto back = draw(shader.get(), 0, intensity);
        const auto front = draw(shader.get(), 1, intensity);
        // both eyes the same picture: the front panel is the same at any intensity
        second = leftTexture.get();
        const auto sameEyes = draw(shader.get(), 1, intensity);
        const auto sameEyesAtOne = draw(shader.get(), 1, 1.0);
        // the share of two equal values is a half up to the division's own rounding (one level)
        int frontMoved = 0;
        for (int i = 0; i < sameEyes.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                frontMoved += std::abs(int(sameEyes[i][c]) - int(sameEyesAtOne[i][c])) > 1;
            }
        }
        second = rightTexture.get();
        // where the screen's range stops the scale the bisection may end a step apart in the two passes (as chart() allows)
        const Intensity model(blending->containerColorimetry(), intensity);
        const auto input = [](const Sample &sample) {
            return Vec{std::pow(encode16(sample.rel[0]) / 65535.0, 2.2), std::pow(encode16(sample.rel[1]) / 65535.0, 2.2), std::pow(encode16(sample.rel[2]) / 65535.0, 2.2)};
        };
        double worstBack = 0;
        double worstFront = 0;
        double worstLimited = 0;
        for (int i = 0; i < left.size(); ++i) {
            const bool limited = model.limited(input(left[i])) || model.limited(input(right[i]));
            for (int c = 0; c < 3; ++c) {
                if (limited) {
                    const double l = leftStepped[i][c] / 65535.0;
                    const double r = rightStepped[i][c] / 65535.0;
                    worstLimited = std::max(worstLimited, std::abs(std::pow(back[i][c] / 65535.0, 2.2) - std::pow((l + r) / 2, 2.2)));
                    continue;
                }
                const double l = leftStepped[i][c] / 65535.0;
                const double r = rightStepped[i][c] / 65535.0;
                worstBack = std::max(worstBack, std::abs(back[i][c] / 65535.0 - (l + r) / 2) * 65535);
                if (l + r > 0.05) {
                    worstFront = std::max(worstFront, std::abs(front[i][c] / 65535.0 - r / (l + r)) * 65535);
                }
            }
        }
        qInfo("ized3d intensity %.1f: back panel %.2f levels from the mean of the eyes stepped alone, front panel %.2f levels from their share "
              "(where the screen's range stops neither eye's scale; %.6f of white in linear light where it does); "
              "front panel with both eyes the same picture: %d channels moved by more than one level",
              intensity, worstBack, worstFront, worstLimited, frontMoved);
        QVERIFY(worstBack <= 1.0);
        QVERIFY(worstFront <= 2.0);
        QVERIFY(worstLimited <= 1e-3);
        QCOMPARE(frontMoved, 0);
    }
}

void OutputIntensityTest::cost()
{
    QVERIFY(s_context->makeCurrent());
    const QSize size(1920, 1080);
    QImage image(size, QImage::Format_RGBX64);
    for (int y = 0; y < size.height(); ++y) {
        auto *line = reinterpret_cast<QRgba64 *>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            line[x] = QRgba64::fromRgba64(x * 65535 / (size.width() - 1), y * 65535 / (size.height() - 1), 0x8000, 0xffff);
        }
    }
    const auto texture = GLTexture::upload(image);
    QVERIFY(texture);
    const auto blending = blendingSpace(QStringLiteral("srgb"));
    const bool timer = !s_context->isOpenGLES() && s_context->hasOpenglExtension(QByteArrayLiteral("GL_ARB_timer_query"));
    for (const auto &[format, bits] : {std::pair{GL_RGBA16, 16}, std::pair{GL_RGBA8, 8}}) {
        const auto target = GLTexture::allocate(format, size);
        QVERIFY(target);
        GLFramebuffer framebuffer(target.get());
        QVERIFY(framebuffer.valid());
        for (double intensity : {1.0, 0.5, 1.5, 2.0}) {
            ShaderBinder binder(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace);
            QMatrix4x4 projection;
            projection.scale(1, -1);
            projection.ortho(QRectF(QPointF(), size));
            binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, projection);
            binder.shader()->setColorspaceUniforms(blending, blending, RenderingIntent::AbsoluteColorimetricNoAdaptation);
            setOutputIntensityUniforms(binder.shader(), blending, intensity);
            s_context->pushFramebuffer(&framebuffer);
            glDisable(GL_BLEND);
            texture->render(size);
            glFinish();
            const int frames = 60;
            GLuint query = 0;
            if (timer) {
                glGenQueries(1, &query);
            }
            quint64 gpuNanoseconds = 0;
            timespec cpuStart;
            timespec wallStart;
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuStart);
            clock_gettime(CLOCK_MONOTONIC, &wallStart);
            for (int i = 0; i < frames; ++i) {
                if (timer) {
                    glBeginQuery(GL_TIME_ELAPSED, query);
                }
                texture->render(size);
                if (timer) {
                    glEndQuery(GL_TIME_ELAPSED);
                    GLuint64 elapsed = 0;
                    glGetQueryObjectui64v(query, GL_QUERY_RESULT, &elapsed);
                    gpuNanoseconds += elapsed;
                }
                glFinish();
            }
            timespec cpuEnd;
            timespec wallEnd;
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpuEnd);
            clock_gettime(CLOCK_MONOTONIC, &wallEnd);
            if (timer) {
                glDeleteQueries(1, &query);
            }
            s_context->popFramebuffer();
            setOutputIntensityUniforms(binder.shader(), blending, 1.0);
            const double cpu = ((cpuEnd.tv_sec - cpuStart.tv_sec) * 1e3 + (cpuEnd.tv_nsec - cpuStart.tv_nsec) / 1e6) / frames;
            const double wall = ((wallEnd.tv_sec - wallStart.tv_sec) * 1e3 + (wallEnd.tv_nsec - wallStart.tv_nsec) / 1e6) / frames;
            qInfo("cost: 1920x1080 into %d bits, intensity %.1f: processor %.3f ms, wall %.3f ms, GPU %s ms per pass", bits, intensity, cpu, wall,
                  timer ? qPrintable(QString::number(gpuNanoseconds / 1e6 / frames, 'f', 3)) : "(no timer query)");
        }
    }
}

void OutputIntensityTest::cleanupTestCase()
{
    // the context and the display go before the application, not with the program's static objects
    s_context.reset();
    s_display.reset();
}

QTEST_GUILESS_MAIN(OutputIntensityTest)
#include "test_output_intensity.moc"
