/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "core/output.h"
#include "core/outputconfiguration.h"
#include "effect/effecthandler.h"
#include "effect/effectloader.h"
#include "options.h"
#include "plugins/screenshot/screenshot.h"
#include "scene/workspacescene.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KConfigGroup>
#include <KSharedConfig>
#include <KWayland/Client/surface.h>

#include <cmath>

namespace KWin
{

/**
 * Zoom and the Magnifier on a stereo output (Daniel, 2026-10-11: "Zoom: a magnifier mode ("Lupa", "Bring up") whose area comes
 * toward the viewer; plain zoom keeps constant parallax").
 *
 * Plain Zoom enlarges the picture and keeps every level as far apart between the eyes as at 1x: a window a layer behind the screen,
 * the active window at the screen and a menu at the popped limit have the same parallax at 1x, 2x and 4x, while their pictures grow
 * equally in both eyes. The Magnifier's area, its frame and its picture, stands at the person's popped limit (or the part of it the
 * effect's Depth option says), and the windows seen in it keep their parallax on the glass's plane. On an output that does not show
 * 3D both are as they were.
 *
 * Each element is a window of one flat colour; its place in an eye is the centroid of that colour weighted by how much of it a pixel
 * holds (exact over the blends of a filtered enlargement), and its parallax is the left eye's centroid minus the right eye's.
 */
class ZoomMagnifierStereoTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testZoomKeepsTheParallax_data();
    void testZoomKeepsTheParallax();
    void testZoomPansBothEyesTogether_data();
    void testZoomPansBothEyesTogether();
    void testZoomOnTwoDimensionalOutput_data();
    void testZoomOnTwoDimensionalOutput();
    void testZoomTwoDimensionalOutputBesideStereo_data();
    void testZoomTwoDimensionalOutputBesideStereo();
    void testZoomStereoOutputBesideTwoDimensional_data();
    void testZoomStereoOutputBesideTwoDimensional();
    void testMagnifierStandsTowardTheViewer_data();
    void testMagnifierStandsTowardTheViewer();
    void testMagnifierOnTwoDimensionalOutput();
};

static const QSize s_outputSize(320, 240);
// the person's limits in pixels at 1920 wide; on the 320 wide output: sunk 16, a layer of the pile 3 (a fifth), popped 10
static constexpr qreal s_sunkLimit = 96;
static constexpr qreal s_poppedLimit = 60;
static constexpr int s_layer = -3;
static constexpr int s_popped = 10;
static const QPointF s_pointer(160, 120);
// the magnifier's area, a size of the effect's own settings that fits the small output
static const QSize s_glass(100, 80);

static OutputModeline plainMode()
{
    return OutputModeline(s_outputSize, 60000, OutputModeline::Flag::Preferred);
}

static OutputModeline stereoMode()
{
    return OutputModeline(s_outputSize, 60000, OutputModeline::Flag::Stereo3DSideBySideFull);
}

struct TestBox
{
    std::unique_ptr<KWayland::Client::Surface> surface;
    std::unique_ptr<Test::XdgToplevel> toplevel;
    std::unique_ptr<Test::XdgPopup> popup;
    Window *window = nullptr;
};

static std::unique_ptr<TestBox> createWindow(const QColor &color, const QPoint &position, const QSize &size)
{
    auto result = std::make_unique<TestBox>();
    result->surface = Test::createSurface();
    result->toplevel = Test::createXdgToplevelSurface(result->surface.get());
    result->window = Test::renderAndWaitForShown(result->surface.get(), size, color);
    if (result->window) {
        result->window->move(QPointF(position));
    }
    return result;
}

// a menu of @a parent, its top left corner at @a position in the parent
static std::unique_ptr<TestBox> createMenu(const TestBox &parent, const QColor &color, const QPoint &position, const QSize &size)
{
    auto result = std::make_unique<TestBox>();
    result->surface = Test::createSurface();
    std::unique_ptr<Test::XdgPositioner> positioner(Test::createXdgPositioner());
    positioner->set_size(size.width(), size.height());
    positioner->set_anchor_rect(position.x(), position.y(), 1, 1);
    positioner->set_anchor(Test::XdgPositioner::anchor_top_left);
    positioner->set_gravity(Test::XdgPositioner::gravity_bottom_right);
    result->popup = Test::createXdgPopupSurface(result->surface.get(), parent.toplevel->xdgSurface(), positioner.get());
    result->window = Test::renderAndWaitForShown(result->surface.get(), size, color);
    return result;
}

static Effect *s_effect = nullptr;
static quint32 s_time = 0;

static void pointerTo(const QPointF &position)
{
    Test::pointerMotion(position, ++s_time);
    QVERIFY(Test::waylandSync());
}

static LogicalOutput *firstOutput()
{
    return workspace()->outputs().constFirst();
}

static bool stereoOutput(bool enabled)
{
    LogicalOutput *output = firstOutput();
    OutputConfiguration configuration;
    configuration.changeSet(output->backendOutput())->currentMode = enabled ? stereoMode() : plainMode();
    workspace()->applyOutputConfiguration(configuration);
    return Test::waylandSync() && output->hasStereoEyes() == enabled;
}

// a few frames, so that the zoom's animation and the levels have reached where they go
static void settle()
{
    for (int i = 0; i < 4; ++i) {
        QSignalSpy rendered(kwinApp()->scene(), &WorkspaceScene::frameRendered);
        kwinApp()->scene()->addRepaintFull();
        rendered.wait(200);
    }
    QTest::qWait(100);
}

static std::optional<QImage> capture(LogicalOutput *output = firstOutput())
{
    settle();
    ScreenShotManager manager;
    auto image = manager.takeScreenShot(output, ScreenShotFlags(), std::nullopt);
    if (image) {
        *image = image->convertToFormat(QImage::Format_RGB32);
    }
    return image;
}

enum class Colour {
    Red,
    Green,
    Blue,
    Black,
};

// how much of @a colour the pixel holds, from 0 to 1: a blend of a flat colour with black or with the grey backdrop is linear in it
static qreal weight(QRgb pixel, Colour colour)
{
    const int r = qRed(pixel);
    const int g = qGreen(pixel);
    const int b = qBlue(pixel);
    switch (colour) {
    case Colour::Red:
        return std::clamp((r - std::max(g, b)) / 255.0, 0.0, 1.0);
    case Colour::Green:
        return std::clamp((g - std::max(r, b)) / 200.0, 0.0, 1.0);
    case Colour::Blue:
        return std::clamp((b - std::max(r, g)) / 255.0, 0.0, 1.0);
    case Colour::Black:
        // the magnifier's frame over the grey backdrop: grey 128 is none of it, black all of it
        return (r == g && g == b) ? std::clamp((128 - r) / 128.0, 0.0, 1.0) : 0.0;
    }
    return 0;
}

struct Place
{
    qreal amount = 0;
    qreal x = 0;
    qreal y = 0;
    qreal width = 0;
};

// the weighted centroid of @a colour in the eye of @a image that starts at @a xOffset, in @a area of that eye
static Place placeOf(const QImage &image, int xOffset, Colour colour, const QRect &area = QRect(QPoint(), s_outputSize))
{
    Place place;
    qreal left = s_outputSize.width();
    qreal right = 0;
    for (int y = std::max(0, area.top()); y <= std::min(image.height() - 1, area.bottom()); ++y) {
        for (int x = std::max(0, area.left()); x <= std::min(s_outputSize.width() - 1, area.right()); ++x) {
            const qreal w = weight(image.pixel(xOffset + x, y), colour);
            if (w > 0) {
                place.amount += w;
                place.x += w * x;
                place.y += w * y;
                if (w > 0.5) {
                    left = std::min<qreal>(left, x);
                    right = std::max<qreal>(right, x);
                }
            }
        }
    }
    if (place.amount > 0) {
        place.x /= place.amount;
        place.y /= place.amount;
        place.width = right >= left ? right - left + 1 : 0;
    }
    return place;
}

struct Pair
{
    Place left;
    Place right;
    qreal parallax() const
    {
        return left.x - right.x;
    }
};

static std::optional<Pair> pairOf(const QImage &image, Colour colour, const QRect &area = QRect(QPoint(), s_outputSize))
{
    if (image.width() != 2 * s_outputSize.width()) {
        return std::nullopt;
    }
    Pair pair{placeOf(image, 0, colour, area), placeOf(image, s_outputSize.width(), colour, area)};
    if (pair.left.amount < 4 || pair.right.amount < 4) {
        return std::nullopt;
    }
    return pair;
}

void ZoomMagnifierStereoTest::initTestCase()
{
    if (!Test::renderNodeAvailable()) {
        QSKIP("A DRM render node is required for the virtual EGL screenshot backend");
    }
    qputenv("KWIN_COMPOSE", QByteArrayLiteral("O2"));
    qputenv("KWIN_EFFECTS_FORCE_ANIMATIONS", QByteArrayLiteral("1"));
    QVERIFY(waylandServer()->init(qAppName()));

    auto config = KSharedConfig::openConfig(QString(), KConfig::SimpleConfig);
    KConfigGroup plugins(config, QStringLiteral("Plugins"));
    const auto builtinNames = EffectLoader().listOfKnownEffects();
    for (const QString &name : builtinNames) {
        plugins.writeEntry(name + QStringLiteral("Enabled"), false);
    }
    KConfigGroup depth(config, QStringLiteral("StereoDepth"));
    depth.writeEntry("SunkLimit", s_sunkLimit);
    depth.writeEntry("PoppedLimit", s_poppedLimit);
    // the levels are reached at once, and so is a zoom
    KConfigGroup(config, QStringLiteral("KDE")).writeEntry("AnimationDurationFactor", 0);
    // each step of the zoom doubles it; the magnifier's area fits the output
    KConfigGroup(config, QStringLiteral("Effect-zoom")).writeEntry("ZoomFactor", 2.0);
    KConfigGroup magnifier(config, QStringLiteral("Effect-magnifier"));
    magnifier.writeEntry("Width", s_glass.width());
    magnifier.writeEntry("Height", s_glass.height());
    config->sync();
    kwinApp()->setConfig(config);

    kwinApp()->start();
}

void ZoomMagnifierStereoTest::init()
{
    Test::setOutputConfig({
        Test::OutputInfo{.geometry = Rect(QPoint(), s_outputSize), .modes = {plainMode(), stereoMode()}},
    });
    QVERIFY(Test::setupWaylandConnection(Test::AdditionalWaylandInterface::Seat));
    QVERIFY(stereoOutput(true));
    options->setStereoSunkLimit(s_sunkLimit);
    options->setStereoPoppedLimit(s_poppedLimit);
    KConfigGroup magnifier(kwinApp()->config(), QStringLiteral("Effect-magnifier"));
    magnifier.deleteEntry("Depth");
    // both effects start from the zoom the last one saved when it was unloaded
    KConfigGroup(kwinApp()->config(), QStringLiteral("Effect-zoom")).deleteEntry("InitialZoom");
    kwinApp()->config()->sync();
    pointerTo(s_pointer);
}

void ZoomMagnifierStereoTest::cleanup()
{
    effects->unloadAllEffects();
    s_effect = nullptr;
    Test::destroyWaylandConnection();
    QTRY_VERIFY(workspace()->windows().isEmpty());
}

static void loadEffect(const QString &name)
{
    QVERIFY(effects->loadEffect(name));
    s_effect = effects->findEffect(name);
    QVERIFY(s_effect);
}

// the zoom's scene: a grey backdrop at the bottom of the pile, a green window a layer behind the screen left of the pointer, the
// active window, blue, right of it, and a red menu of the active window below it
struct ZoomScene
{
    std::unique_ptr<TestBox> backdrop;
    std::unique_ptr<TestBox> beneath;
    std::unique_ptr<TestBox> active;
    std::unique_ptr<TestBox> menu;
};

static void createZoomScene(ZoomScene &scene)
{
    scene.backdrop = createWindow(QColor(128, 128, 128), QPoint(0, 0), s_outputSize);
    scene.beneath = createWindow(QColor(0, 200, 0), QPoint(128, 100), QSize(24, 40));
    scene.active = createWindow(QColor(0, 0, 255), QPoint(166, 100), QSize(24, 40));
    QVERIFY(scene.backdrop->window && scene.beneath->window && scene.active->window);
    workspace()->activateWindow(scene.active->window);
    scene.menu = createMenu(*scene.active, QColor(255, 0, 0), QPoint(0, 40), QSize(12, 8));
    QVERIFY(scene.menu->window);
    QVERIFY(Test::waylandSync());
}

static void zoomTo(qreal zoom)
{
    QVERIFY(QMetaObject::invokeMethod(s_effect, "zoomTo", Q_ARG(double, zoom)));
    QCOMPARE(s_effect->property("targetZoom").toReal(), zoom);
}

void ZoomMagnifierStereoTest::testZoomKeepsTheParallax_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::newRow("1x") << 1.0;
    QTest::newRow("2x") << 2.0;
    QTest::newRow("4x") << 4.0;
}

void ZoomMagnifierStereoTest::testZoomKeepsTheParallax()
{
    QFETCH(qreal, zoom);
    ZoomScene scene;
    createZoomScene(scene);
    loadEffect(QStringLiteral("zoom"));
    zoomTo(zoom);
    const auto image = capture();
    QVERIFY(image);

    const auto beneath = pairOf(*image, Colour::Green);
    const auto active = pairOf(*image, Colour::Blue);
    const auto menu = pairOf(*image, Colour::Red);
    QVERIFY(beneath && active && menu);
    // every level as far apart as at 1x, but for the rounding of each eye's shift to a whole pixel of the picture the zoom
    // enlarges: at most half the zoom in each eye (no longer the zoom times the level)
    const qreal rounding = zoom / 2 + 0.5;
    QVERIFY2(std::abs(beneath->parallax() - s_layer) <= rounding, qPrintable(QStringLiteral("window beneath %1, expected %2").arg(beneath->parallax()).arg(s_layer)));
    QVERIFY2(std::abs(active->parallax()) <= rounding, qPrintable(QStringLiteral("active window %1, expected 0").arg(active->parallax())));
    QVERIFY2(std::abs(menu->parallax() - s_popped) <= rounding, qPrintable(QStringLiteral("menu %1, expected %2").arg(menu->parallax()).arg(s_popped)));
    // exactly as at 1x: the eye would have to be drawn at the zoomed resolution, which the zoom's pattern upscaler and pixel grid
    // (they read the picture at the output's resolution) cannot take; row 824 leaves it open
    if (zoom > 1) {
        QEXPECT_FAIL("", "a level's shift is rounded to a whole pixel of the picture the zoom enlarges (row 824, open)", Continue);
    }
    QVERIFY2(std::abs(beneath->parallax() - s_layer) < 0.5, qPrintable(QStringLiteral("window beneath %1, expected exactly %2").arg(beneath->parallax()).arg(s_layer)));
    // the same enlargement in both eyes, on the same rows
    QVERIFY2(std::abs(beneath->left.width - 24 * zoom) <= 1 && std::abs(beneath->right.width - 24 * zoom) <= 1,
             qPrintable(QStringLiteral("widths %1 and %2, expected %3").arg(beneath->left.width).arg(beneath->right.width).arg(24 * zoom)));
    QVERIFY2(std::abs(beneath->left.y - beneath->right.y) < 0.5 && std::abs(menu->left.y - menu->right.y) < 0.5, "the eyes differ in height");
    // the zoom about the pointer: the window beneath's centre (140) is 20 left of the pointer, so 20 times the zoom at the output;
    // the centroid of its pixels is half a pixel left of its centre, and its eyes' copies are moved -2 and +1 (half a pixel left
    // on the average), each rounded as the levels are
    const qreal middle = (beneath->left.x + beneath->right.x) / 2;
    QVERIFY2(std::abs(middle - (s_pointer.x() - 20 * zoom - 1)) <= zoom / 2 + 0.5, qPrintable(QStringLiteral("window beneath at %1").arg(middle)));
}

void ZoomMagnifierStereoTest::testZoomPansBothEyesTogether_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::newRow("2x") << 2.0;
    QTest::newRow("4x") << 4.0;
}

void ZoomMagnifierStereoTest::testZoomPansBothEyesTogether()
{
    QFETCH(qreal, zoom);
    ZoomScene scene;
    createZoomScene(scene);
    loadEffect(QStringLiteral("zoom"));
    zoomTo(zoom);
    const auto before = capture();
    QVERIFY(before);
    pointerTo(s_pointer + QPointF(8, 0));
    const auto after = capture();
    QVERIFY(after);
    const auto a = pairOf(*before, Colour::Green);
    const auto b = pairOf(*after, Colour::Green);
    QVERIFY(a && b);
    // the point under the pointer stays under it: what is 8 to the right of the old place moves (1 - zoom) * 8, in both eyes alike
    const qreal expected = (1 - zoom) * 8;
    QVERIFY2(std::abs(b->left.x - a->left.x - expected) < 1 && std::abs(b->right.x - a->right.x - expected) < 1,
             qPrintable(QStringLiteral("moved %1 and %2, expected %3").arg(b->left.x - a->left.x).arg(b->right.x - a->right.x).arg(expected)));
    QVERIFY2(std::abs(b->parallax() - s_layer) <= zoom / 2 + 0.5, qPrintable(QStringLiteral("window beneath %1 after the pan").arg(b->parallax())));
    QVERIFY2(std::abs(b->parallax() - a->parallax()) < 0.5, qPrintable(QStringLiteral("window beneath %1 before the pan and %2 after").arg(a->parallax()).arg(b->parallax())));
}

void ZoomMagnifierStereoTest::testZoomOnTwoDimensionalOutput_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::newRow("2x") << 2.0;
    QTest::newRow("4x") << 4.0;
}

void ZoomMagnifierStereoTest::testZoomOnTwoDimensionalOutput()
{
    // a control: on an output that does not show 3D the zoom is KDE's own, one picture with no shift
    QFETCH(qreal, zoom);
    QVERIFY(stereoOutput(false));
    ZoomScene scene;
    createZoomScene(scene);
    loadEffect(QStringLiteral("zoom"));
    zoomTo(zoom);
    const auto image = capture();
    QVERIFY(image);
    QCOMPARE(image->width(), s_outputSize.width());
    const Place beneath = placeOf(*image, 0, Colour::Green);
    QVERIFY(beneath.amount > 4);
    // the centroid of its pixels, half a pixel left of its centre
    QVERIFY2(std::abs(beneath.x - (s_pointer.x() - 20 * zoom - 0.5)) < 0.6, qPrintable(QStringLiteral("window beneath at %1").arg(beneath.x)));
    QVERIFY2(std::abs(beneath.width - 24 * zoom) <= 1, qPrintable(QStringLiteral("width %1").arg(beneath.width)));
}

// two outputs side by side: the first shows 3D, the second, right of it, does not
static void twoOutputs()
{
    Test::setOutputConfig({
        Test::OutputInfo{.geometry = Rect(QPoint(), s_outputSize), .modes = {plainMode(), stereoMode()}},
        Test::OutputInfo{.geometry = Rect(QPoint(s_outputSize.width(), 0), s_outputSize), .modes = {plainMode()}},
    });
    QCOMPARE(workspace()->outputs().size(), 2);
    QVERIFY(stereoOutput(true));
    QCOMPARE(firstOutput()->geometry().x(), 0);
    QVERIFY(!workspace()->outputs().at(1)->hasStereoEyes());
}

// the grey backdrop over both outputs, a green window a layer behind the screen at @a beneath, and the active window, blue, far
// from it on the 3D output
static void createTwoOutputScene(ZoomScene &scene, const QRect &beneath)
{
    scene.backdrop = createWindow(QColor(128, 128, 128), QPoint(0, 0), QSize(2 * s_outputSize.width(), s_outputSize.height()));
    scene.beneath = createWindow(QColor(0, 200, 0), beneath.topLeft(), beneath.size());
    scene.active = createWindow(QColor(0, 0, 255), QPoint(40, 100), QSize(24, 40));
    QVERIFY(scene.backdrop->window && scene.beneath->window && scene.active->window);
    workspace()->activateWindow(scene.active->window);
    QVERIFY(Test::waylandSync());
}

void ZoomMagnifierStereoTest::testZoomTwoDimensionalOutputBesideStereo_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::newRow("2x") << 2.0;
    QTest::newRow("4x") << 4.0;
}

void ZoomMagnifierStereoTest::testZoomTwoDimensionalOutputBesideStereo()
{
    // a 2D output beside a 3D one, the pointer on the 3D one: the zoom shows part of the 3D output's area on the 2D output, and
    // there every window is as a 2D output shows it, with no eye shift at any zoom (row 824, continuation 1)
    QFETCH(qreal, zoom);
    twoOutputs();
    QVERIFY(!QTest::currentTestFailed());
    ZoomScene scene;
    createTwoOutputScene(scene, QRect(290, 100, 16, 40));
    const QPointF pointer(240, 120);
    pointerTo(pointer);
    loadEffect(QStringLiteral("zoom"));
    zoomTo(zoom);
    const auto image = capture(workspace()->outputs().at(1));
    QVERIFY(image);
    QCOMPARE(image->width(), s_outputSize.width());
    const Place beneath = placeOf(*image, 0, Colour::Green);
    QVERIFY(beneath.amount > 4);
    // a logical x shows at -int(pointer * (zoom - 1)) + zoom * x on the whole desktop, and the 2D output starts at 320; the
    // centroid of the window's pixels is half a pixel left of its centre (298)
    const qreal expected = -int(pointer.x() * (zoom - 1)) + zoom * 298 - s_outputSize.width() - 0.5;
    QVERIFY2(std::abs(beneath.x - expected) < 0.6, qPrintable(QStringLiteral("window beneath at %1 on the 2D output, expected %2 with no eye shift").arg(beneath.x).arg(expected)));
    QVERIFY2(std::abs(beneath.width - 16 * zoom) <= 1, qPrintable(QStringLiteral("width %1").arg(beneath.width)));
}

void ZoomMagnifierStereoTest::testZoomStereoOutputBesideTwoDimensional_data()
{
    QTest::addColumn<qreal>("zoom");
    QTest::newRow("2x") << 2.0;
    QTest::newRow("4x") << 4.0;
}

void ZoomMagnifierStereoTest::testZoomStereoOutputBesideTwoDimensional()
{
    // the other way: the pointer on the 2D output, the zoom shows part of the 2D output's area on the 3D one; a window on both
    // outputs is one window at its level there, as on the 3D output at 1x, both its parts moved alike in each eye
    QFETCH(qreal, zoom);
    twoOutputs();
    QVERIFY(!QTest::currentTestFailed());
    ZoomScene scene;
    createTwoOutputScene(scene, QRect(300, 100, 40, 40));
    pointerTo(QPointF(380, 120));
    loadEffect(QStringLiteral("zoom"));
    zoomTo(zoom);
    const auto image = capture(firstOutput());
    QVERIFY(image);
    const auto beneath = pairOf(*image, Colour::Green);
    QVERIFY(beneath);
    const qreal rounding = zoom / 2 + 0.5;
    QVERIFY2(std::abs(beneath->parallax() - s_layer) <= rounding, qPrintable(QStringLiteral("window beneath %1, expected %2").arg(beneath->parallax()).arg(s_layer)));
    // one picture in each eye, as wide as the window enlarged: no part of it left at another level
    QVERIFY2(std::abs(beneath->left.width - 40 * zoom) <= 1 && std::abs(beneath->right.width - 40 * zoom) <= 1,
             qPrintable(QStringLiteral("widths %1 and %2, expected %3").arg(beneath->left.width).arg(beneath->right.width).arg(40 * zoom)));
    QVERIFY2(std::abs(beneath->left.y - beneath->right.y) < 0.5, "the eyes differ in height");
}

// the magnifier's scene: the grey backdrop, a green window a layer behind the screen (or the blue active window) under the pointer,
// small enough to stay inside the glass at 4x, and the other one out of the glass's way
static void createGlassScene(ZoomScene &scene, bool activeUnderPointer)
{
    const QPoint under(152, 112);
    const QPoint aside(10, 10);
    scene.backdrop = createWindow(QColor(128, 128, 128), QPoint(0, 0), s_outputSize);
    scene.beneath = createWindow(QColor(0, 200, 0), activeUnderPointer ? aside : under, QSize(16, 16));
    scene.active = createWindow(QColor(0, 0, 255), activeUnderPointer ? under : aside, QSize(16, 16));
    QVERIFY(scene.backdrop->window && scene.beneath->window && scene.active->window);
    workspace()->activateWindow(scene.active->window);
    QVERIFY(Test::waylandSync());
}

void ZoomMagnifierStereoTest::testMagnifierStandsTowardTheViewer_data()
{
    QTest::addColumn<int>("steps");
    QTest::addColumn<int>("depthOption");
    QTest::addColumn<qreal>("popped");
    QTest::addColumn<qreal>("sunk");
    QTest::addColumn<bool>("activeUnderPointer");
    QTest::addColumn<int>("glass");
    QTest::addColumn<int>("inside");

    // the glass at the popped limit by default: 10; inside it, a window a layer behind the screen 3 behind the glass, the active one on it
    QTest::newRow("2x, default, window beneath") << 1 << -1 << s_poppedLimit << s_sunkLimit << false << s_popped << s_popped + s_layer;
    QTest::newRow("4x, default, window beneath") << 2 << -1 << s_poppedLimit << s_sunkLimit << false << s_popped << s_popped + s_layer;
    QTest::newRow("2x, default, active window") << 1 << -1 << s_poppedLimit << s_sunkLimit << true << s_popped << s_popped;
    // the effect's option: the glass at the screen, and half way
    QTest::newRow("2x, at the screen") << 1 << 0 << s_poppedLimit << s_sunkLimit << false << 0 << s_layer;
    QTest::newRow("2x, half the popped limit") << 1 << 50 << s_poppedLimit << s_sunkLimit << false << 5 << 5 + s_layer;
    // other limits: popped 30 and sunk 60 at 1920 are 5 and 10 on this output, a layer of the pile 2
    QTest::newRow("2x, other limits") << 1 << -1 << 30.0 << 60.0 << false << 5 << 5 - 2;
    QTest::newRow("4x, other limits") << 2 << -1 << 30.0 << 60.0 << false << 5 << 5 - 2;
}

void ZoomMagnifierStereoTest::testMagnifierStandsTowardTheViewer()
{
    QFETCH(int, steps);
    QFETCH(int, depthOption);
    QFETCH(qreal, popped);
    QFETCH(qreal, sunk);
    QFETCH(bool, activeUnderPointer);
    QFETCH(int, glass);
    QFETCH(int, inside);

    options->setStereoPoppedLimit(popped);
    options->setStereoSunkLimit(sunk);
    if (depthOption >= 0) {
        KConfigGroup magnifier(kwinApp()->config(), QStringLiteral("Effect-magnifier"));
        magnifier.writeEntry("Depth", depthOption);
        magnifier.sync();
    }
    ZoomScene scene;
    createGlassScene(scene, activeUnderPointer);
    loadEffect(QStringLiteral("magnifier"));
    QVERIFY(QMetaObject::invokeMethod(s_effect, "toggle"));
    for (int i = 1; i < steps; ++i) {
        QVERIFY(QMetaObject::invokeMethod(s_effect, "zoomIn"));
    }
    QCOMPARE(s_effect->property("targetZoom").toReal(), steps == 1 ? 2.0 : 4.0);
    const auto image = capture();
    QVERIFY(image);

    // the frame: its left side, in rows near the top of the glass where the glass shows only the backdrop
    const QRect frameSide(int(s_pointer.x()) - s_glass.width() / 2 - 25, int(s_pointer.y()) - s_glass.height() / 2 + 1, 40, 6);
    const auto frame = pairOf(*image, Colour::Black, frameSide);
    QVERIFY(frame);
    QVERIFY2(std::abs(frame->parallax() - glass) < 0.5, qPrintable(QStringLiteral("frame %1, expected %2").arg(frame->parallax()).arg(glass)));

    // the picture: the window under the pointer, enlarged in the glass, on the glass's plane plus its own level
    const QRect area(int(s_pointer.x()) - s_glass.width() / 2 - 15, int(s_pointer.y()) - s_glass.height() / 2, s_glass.width() + 30, s_glass.height());
    const auto picture = pairOf(*image, activeUnderPointer ? Colour::Blue : Colour::Green, area);
    QVERIFY(picture);
    QVERIFY2(std::abs(picture->parallax() - inside) < 0.5, qPrintable(QStringLiteral("picture %1, expected %2").arg(picture->parallax()).arg(inside)));
    QVERIFY2(std::abs(picture->left.width - picture->right.width) <= 1 && std::abs(picture->left.y - picture->right.y) < 0.5, "the eyes' pictures differ");
}

void ZoomMagnifierStereoTest::testMagnifierOnTwoDimensionalOutput()
{
    // a control: on an output that does not show 3D the magnifier is KDE's own, its frame around the area centred on the pointer
    QVERIFY(stereoOutput(false));
    ZoomScene scene;
    createGlassScene(scene, false);
    loadEffect(QStringLiteral("magnifier"));
    QVERIFY(QMetaObject::invokeMethod(s_effect, "toggle"));
    const auto image = capture();
    QVERIFY(image);
    QCOMPARE(image->width(), s_outputSize.width());
    const QRect frameSide(int(s_pointer.x()) - s_glass.width() / 2 - 25, int(s_pointer.y()) - s_glass.height() / 2 + 1, 40, 6);
    const Place frame = placeOf(*image, 0, Colour::Black, frameSide);
    QVERIFY(frame.amount > 4);
    // the five pixels of the frame's left side, from 105 to 109
    QVERIFY2(std::abs(frame.x - (s_pointer.x() - s_glass.width() / 2 - 3)) < 0.5, qPrintable(QStringLiteral("frame at %1").arg(frame.x)));
    const Place picture = placeOf(*image, 0, Colour::Green);
    QVERIFY2(std::abs(picture.x - (s_pointer.x() - 0.5)) < 0.6 && std::abs(picture.width - 32) <= 1, qPrintable(QStringLiteral("picture at %1, %2 wide").arg(picture.x).arg(picture.width)));
}

}

WAYLANDTEST_MAIN(KWin::ZoomMagnifierStereoTest)
#include "zoom_magnifier_stereo_test.moc"
