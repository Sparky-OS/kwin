/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "core/output.h"
#include "core/outputconfiguration.h"
#include "effect/effectloader.h"
#include "options.h"
#include "plugins/screenshot/screenshot.h"
#include "scene/stereodepth.h"
#include "scene/workspacescene.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KConfigGroup>
#include <KSharedConfig>
#include <KWayland/Client/output.h>
#include <KWayland/Client/surface.h>

#include <QPainter>

#include <cmath>

namespace KWin
{

/**
 * A caption or a subtitle shown over the desktop is one picture drawn the same in both eyes, with no depth of its own and no shift
 * (Daniel, 2026-11-22: "captions are subtitles, and thus, rendered the same on both eyes"). Kaption shows its captions in a layer
 * surface of the overlay layer, anchored to the bottom edge, that takes no keyboard, whose namespace is "kaption-overlay": a box of
 * part of the output's width, or the whole width when its two boxes are shown apart. The namespaces of such surfaces are the
 * person's [StereoDepth] CaptionScopes. Such a surface is at the screen and asleep, and it is no window of the pile: the active window
 * under it stays at the screen and the windows beneath step back as they do without it. A surface of the same shape with another
 * namespace keeps the role it had. The depth is read from a capture: the parallax of a colour is its horizontal distance from the left
 * eye's half to the right eye's half.
 */
class StereoDepthCaptionsTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testCaptionAtTheScreen_data();
    void testCaptionAtTheScreen();
    void testOtherScopeKeepsItsRole();
    void testScopesAreConfiguration();
};

static const QSize s_outputSize(320, 240);
// limits in pixels at 1920 wide, scaled to the 320 wide output: sunk 16 and popped 10 pixels
static constexpr qreal s_sunkLimit = 96;
static constexpr qreal s_poppedLimit = 60;
static constexpr int s_sunk = 16;

static const QColor s_inactiveColor(200, 40, 40);
static const QColor s_activeColor(40, 40, 200);
static const QColor s_captionColor(250, 250, 250);
static const QColor s_markColor(220, 0, 220);

static OutputModeline plainMode()
{
    return OutputModeline(s_outputSize, 60000, OutputModeline::Flag::Preferred);
}

static OutputModeline stereoMode()
{
    return OutputModeline(s_outputSize, 60000, OutputModeline::Flag::Stereo3DSideBySideFull);
}

static bool stereoOutput(bool enabled)
{
    OutputConfiguration configuration;
    configuration.changeSet(workspace()->outputs().front()->backendOutput())->currentMode = enabled ? stereoMode() : plainMode();
    workspace()->applyOutputConfiguration(configuration);
    return Test::waylandSync() && workspace()->outputs().front()->hasStereoEyes() == enabled;
}

struct TestWindow
{
    std::unique_ptr<KWayland::Client::Surface> surface;
    std::unique_ptr<Test::XdgToplevel> toplevel;
    Window *window = nullptr;
};

static std::unique_ptr<TestWindow> createWindow(const QColor &color, const QPoint &position, const QSize &size)
{
    auto result = std::make_unique<TestWindow>();
    result->surface = Test::createSurface();
    result->toplevel = Test::createXdgToplevelSurface(result->surface.get());
    result->window = Test::renderAndWaitForShown(result->surface.get(), size, color);
    if (result->window) {
        result->window->move(QPointF(position));
    }
    return result;
}

struct Caption
{
    std::unique_ptr<KWayland::Client::Surface> surface;
    std::unique_ptr<Test::LayerSurfaceV1> shellSurface;
    Window *window = nullptr;
};

// the box with a mark at a known place in it, so that a box cut by an output's edge still shows where it was moved
static QImage captionImage(const QSize &size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(s_captionColor);
    QPainter painter(&image);
    painter.fillRect(QRect(90, 0, 20, size.height()), s_markColor);
    return image;
}

// A surface as Kaption makes its overlay: the overlay layer, the bottom edge with a margin, no keyboard, no exclusive zone; a box of
// 200 pixels or the whole width
static Caption createCaption(const QString &scope, bool fullWidth)
{
    Caption result;
    result.surface = Test::createSurface();
    result.shellSurface = Test::createLayerSurfaceV1(result.surface.get(), scope, Test::waylandOutputs().value(0), Test::LayerShellV1::layer_overlay);
    result.shellSurface->set_size(fullWidth ? 0 : 200, 30);
    uint32_t anchor = Test::LayerSurfaceV1::anchor_bottom;
    if (fullWidth) {
        anchor |= Test::LayerSurfaceV1::anchor_left | Test::LayerSurfaceV1::anchor_right;
    }
    result.shellSurface->set_anchor(anchor);
    result.shellSurface->set_margin(0, 0, 10, 0);
    result.shellSurface->set_keyboard_interactivity(0);
    result.shellSurface->set_exclusive_zone(0);
    QSignalSpy configured(result.shellSurface.get(), &Test::LayerSurfaceV1::configureRequested);
    result.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    if (!configured.wait()) {
        return result;
    }
    result.shellSurface->ack_configure(configured.last().at(0).value<quint32>());
    result.window = Test::renderAndWaitForShown(result.surface.get(), captionImage(configured.last().at(1).toSize()));
    return result;
}

static std::optional<QImage> capture()
{
    QSignalSpy rendered(kwinApp()->scene(), &WorkspaceScene::frameRendered);
    kwinApp()->scene()->addRepaintFull();
    if (!rendered.wait()) {
        return std::nullopt;
    }
    QTest::qWait(100);
    ScreenShotManager manager;
    return manager.takeScreenShot(workspace()->outputs().front(), ScreenShotFlags(), std::nullopt);
}

static int firstX(const QImage &image, int xOffset, int y, const QColor &color)
{
    for (int x = 0; x < s_outputSize.width(); ++x) {
        const QColor pixel = image.pixelColor(xOffset + x, y);
        if (std::abs(pixel.red() - color.red()) <= 3 && std::abs(pixel.green() - color.green()) <= 3 && std::abs(pixel.blue() - color.blue()) <= 3) {
            return x;
        }
    }
    return -1;
}

// the parallax of @a color on row @a y, left eye minus right eye, or the lowest int when it is missing from an eye
static int parallaxOf(const QImage &image, const QColor &color, int y)
{
    const int left = firstX(image, 0, y, color);
    const int right = firstX(image, s_outputSize.width(), y, color);
    if (left < 0 || right < 0) {
        return std::numeric_limits<int>::min();
    }
    return left - right;
}

// the parallax of the first layer behind the screen: a fifth of the sunk limit
static int firstSunkLayer()
{
    return -std::lround(qreal(s_sunk) / 5);
}

void StereoDepthCaptionsTest::initTestCase()
{
    if (!Test::renderNodeAvailable()) {
        QSKIP("A DRM render node is required for the virtual EGL screenshot backend");
    }
    qputenv("KWIN_COMPOSE", QByteArrayLiteral("O2"));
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
    // no motion between the levels: every capture is at the levels themselves
    KConfigGroup(config, QStringLiteral("KDE")).writeEntry("AnimationDurationFactor", 0);
    config->sync();
    kwinApp()->setConfig(config);

    kwinApp()->start();
}

void StereoDepthCaptionsTest::init()
{
    Test::setOutputConfig({Test::OutputInfo{
        .geometry = Rect(QPoint(), s_outputSize),
        .modes = {plainMode(), stereoMode()},
    }});
    QVERIFY(Test::setupWaylandConnection(Test::AdditionalWaylandInterface::LayerShellV1));
    QTRY_COMPARE(Test::waylandOutputs().count(), 1);
    QVERIFY(stereoOutput(true));
}

void StereoDepthCaptionsTest::cleanup()
{
    KConfigGroup(kwinApp()->config(), QStringLiteral("StereoDepth")).revertToDefault("CaptionScopes");
    options->updateSettings();
    Test::destroyWaylandConnection();
    QTRY_VERIFY(workspace()->windows().isEmpty());
}

void StereoDepthCaptionsTest::testCaptionAtTheScreen_data()
{
    QTest::addColumn<bool>("fullWidth");
    QTest::newRow("a box of part of the width") << false;
    QTest::newRow("the whole width") << true;
}

void StereoDepthCaptionsTest::testCaptionAtTheScreen()
{
    QFETCH(bool, fullWidth);
    auto inactive = createWindow(s_inactiveColor, QPoint(20, 20), QSize(200, 150));
    QVERIFY(inactive->window);
    auto active = createWindow(s_activeColor, QPoint(60, 60), QSize(220, 170));
    QVERIFY(active->window);
    workspace()->activateWindow(active->window);
    Caption caption = createCaption(QStringLiteral("kaption-overlay"), fullWidth);
    QVERIFY(caption.window);
    // the caption lies over the active window and takes no focus
    QCOMPARE(workspace()->activeWindow(), active->window);
    QVERIFY(caption.window->frameGeometry().intersects(active->window->frameGeometry()));

    QCOMPARE(StereoDepth::level(caption.window), 0.0);
    QVERIFY(!StereoDepth::isAwake(caption.window));
    QCOMPARE(StereoDepth::level(active->window), 0.0);

    const auto image = capture();
    QVERIFY(image);
    QCOMPARE(image->width(), 2 * s_outputSize.width());
    const int captionRow = caption.window->frameGeometry().top() + 5;
    QCOMPARE(parallaxOf(*image, s_markColor, captionRow), 0);
    QCOMPARE(parallaxOf(*image, s_activeColor, active->window->frameGeometry().top() + 1), 0);
    QCOMPARE(parallaxOf(*image, s_inactiveColor, inactive->window->frameGeometry().top() + 1), firstSunkLayer());
}

void StereoDepthCaptionsTest::testOtherScopeKeepsItsRole()
{
    // the control: a surface of the same shape whose namespace is not a caption's stays a window of the pile, behind the screen and
    // asleep, as before
    auto active = createWindow(s_activeColor, QPoint(60, 60), QSize(220, 170));
    QVERIFY(active->window);
    workspace()->activateWindow(active->window);
    Caption other = createCaption(QStringLiteral("krdp-headset"), false);
    QVERIFY(other.window);
    QCOMPARE(workspace()->activeWindow(), active->window);
    QVERIFY(StereoDepth::level(other.window) < 0);
    QVERIFY(!StereoDepth::isAwake(other.window));
    const auto image = capture();
    QVERIFY(image);
    QCOMPARE(parallaxOf(*image, s_markColor, other.window->frameGeometry().top() + 5), firstSunkLayer());
}

void StereoDepthCaptionsTest::testScopesAreConfiguration()
{
    // the namespaces are the person's setting, not a list in the code: with another list Kaption's surface keeps the role of any
    // other, and the namespace named there is at the screen
    KConfigGroup(kwinApp()->config(), QStringLiteral("StereoDepth")).writeEntry("CaptionScopes", QStringList{QStringLiteral("test-captions")});
    options->updateSettings();
    auto active = createWindow(s_activeColor, QPoint(60, 60), QSize(220, 170));
    QVERIFY(active->window);
    workspace()->activateWindow(active->window);
    Caption kaption = createCaption(QStringLiteral("kaption-overlay"), false);
    QVERIFY(kaption.window);
    Caption named = createCaption(QStringLiteral("test-captions"), true);
    QVERIFY(named.window);
    QVERIFY(StereoDepth::level(kaption.window) < 0);
    QCOMPARE(StereoDepth::level(named.window), 0.0);
    QVERIFY(!StereoDepth::isAwake(named.window));
}

}

WAYLANDTEST_MAIN(KWin::StereoDepthCaptionsTest)
#include "stereo_depth_captions_test.moc"
