/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "effect/effecthandler.h"
#include "effect/quickeffect.h"
#include "wayland_server.h"
#include "workspace.h"

#include <QQmlComponent>
#include <QSignalSpy>

namespace KWin
{

static const QString s_socketName = QStringLiteral("wayland_test_effects_quick_screens-0");

/*
 * A QuickSceneEffect that draws on chosen outputs, and one that leaves the keyboard and the pointer to the desktop
 * (a tracked 3D scene shown on one output while the others show the desktop).
 */
class QuickScreensTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void testEveryScreenByDefault();
    void testChosenScreens();
    void testChosenScreenRemoved();
    void testNotExclusive();
};

static const QByteArray s_sceneQml = R"(
    import QtQuick
    Rectangle { color: "green" }
)";

// The effect is driven through its QML properties, as a scene effect's QML sets them, so the test also runs (and fails)
// on a KWin without them.
static bool setScreens(QuickSceneEffect &effect, const QList<LogicalOutput *> &screens)
{
    return effect.setProperty("screens", QVariant::fromValue(screens));
}

static QList<LogicalOutput *> screensOf(const QuickSceneEffect &effect)
{
    return effect.property("screens").value<QList<LogicalOutput *>>();
}

static bool resetScreens(QuickSceneEffect &effect)
{
    const int index = effect.metaObject()->indexOfProperty("screens");
    return index >= 0 && effect.metaObject()->property(index).reset(&effect);
}

static bool setExclusive(QuickSceneEffect &effect, bool exclusive)
{
    return effect.setProperty("exclusive", exclusive);
}

static bool isExclusive(const QuickSceneEffect &effect)
{
    const QVariant exclusive = effect.property("exclusive");
    return !exclusive.isValid() || exclusive.toBool(); // a KWin without the property: every scene effect is exclusive
}

void QuickScreensTest::initTestCase()
{
    if (!Test::renderNodeAvailable()) {
        QSKIP("A DRM render node is required for Qt Quick EGL buffers");
    }
    qputenv("KWIN_COMPOSE", QByteArrayLiteral("O2"));
    QVERIFY(waylandServer()->init(s_socketName));
    kwinApp()->start();
}

void QuickScreensTest::init()
{
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QCOMPARE(workspace()->outputs().count(), 2);
}

void QuickScreensTest::cleanup()
{
    QVERIFY(!effects->activeFullScreenEffect());
}

void QuickScreensTest::testEveryScreenByDefault()
{
    QQmlComponent component(effects->qmlEngine());
    component.setData(s_sceneQml, QUrl());
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QuickSceneEffect effect;
    QVERIFY(isExclusive(effect));
    QVERIFY(screensOf(effect).isEmpty());
    effect.setDelegate(&component);
    effect.setRunning(true);
    QVERIFY(effect.isRunning());
    const auto outputs = workspace()->outputs();
    QTRY_VERIFY(effect.viewForScreen(outputs[0]));
    QTRY_VERIFY(effect.viewForScreen(outputs[1]));
    QCOMPARE(effects->activeFullScreenEffect(), &effect);
    QVERIFY(effects->hasKeyboardGrab());
    effect.setRunning(false);
    QVERIFY(!effects->hasKeyboardGrab());
}

void QuickScreensTest::testChosenScreens()
{
    QQmlComponent component(effects->qmlEngine());
    component.setData(s_sceneQml, QUrl());
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const auto outputs = workspace()->outputs();
    QuickSceneEffect effect;
    QSignalSpy changed(&effect, SIGNAL(screensChanged()));
    QVERIFY(changed.isValid());
    QVERIFY(setScreens(effect, {outputs[1]}));
    QCOMPARE(changed.count(), 1);
    effect.setDelegate(&component);
    effect.setRunning(true);
    QTRY_VERIFY(effect.viewForScreen(outputs[1]));
    QVERIFY(!effect.viewForScreen(outputs[0]));
    QCOMPARE(effect.viewAt(QPoint(100, 100)), nullptr);
    QCOMPARE(effect.viewAt(QPoint(1380, 100)), effect.viewForScreen(outputs[1]));

    // while it runs, the views follow the list
    QVERIFY(setScreens(effect, {outputs[0]}));
    QCOMPARE(changed.count(), 2);
    QTRY_VERIFY(effect.viewForScreen(outputs[0]));
    QVERIFY(!effect.viewForScreen(outputs[1]));

    // an empty list that was set draws nowhere; a reset draws everywhere again
    QVERIFY(setScreens(effect, {}));
    QVERIFY(!effect.viewForScreen(outputs[0]));
    QVERIFY(!effect.viewForScreen(outputs[1]));
    QVERIFY(!effect.isActive());
    QVERIFY(resetScreens(effect));
    QTRY_VERIFY(effect.viewForScreen(outputs[0]));
    QTRY_VERIFY(effect.viewForScreen(outputs[1]));
    effect.setRunning(false);
}

void QuickScreensTest::testChosenScreenRemoved()
{
    QQmlComponent component(effects->qmlEngine());
    component.setData(s_sceneQml, QUrl());
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const auto outputs = workspace()->outputs();
    QuickSceneEffect effect;
    QVERIFY(setScreens(effect, {outputs[1]}));
    effect.setDelegate(&component);
    effect.setRunning(true);
    QTRY_VERIFY(effect.viewForScreen(outputs[1]));

    // the chosen output goes: its view goes, and the effect never spreads to the output that stays
    QSignalSpy changed(&effect, SIGNAL(screensChanged()));
    Test::setOutputConfig({Rect(0, 0, 1280, 1024)});
    QCOMPARE(workspace()->outputs().count(), 1);
    QCOMPARE(changed.count(), 1);
    QVERIFY(screensOf(effect).isEmpty());
    QVERIFY(!effect.viewForScreen(workspace()->outputs().front()));
    effect.setRunning(false);
}

void QuickScreensTest::testNotExclusive()
{
    QQmlComponent component(effects->qmlEngine());
    component.setData(s_sceneQml, QUrl());
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    const auto outputs = workspace()->outputs();
    QuickSceneEffect effect;
    QSignalSpy changed(&effect, SIGNAL(exclusiveChanged()));
    QVERIFY(changed.isValid());
    QVERIFY(setExclusive(effect, false));
    QCOMPARE(changed.count(), 1);
    QVERIFY(setScreens(effect, {outputs[1]}));
    effect.setDelegate(&component);
    effect.setRunning(true);
    QVERIFY(effect.isRunning());
    QTRY_VERIFY(effect.viewForScreen(outputs[1]));

    // the keyboard and the pointer stay the desktop's, and the effect is not the full-screen one
    QCOMPARE(effects->activeFullScreenEffect(), nullptr);
    QVERIFY(!effects->hasKeyboardGrab());
    QVERIFY(!effects->isMouseInterception());

    // so a second, full-screen effect can still start beside it
    QuickSceneEffect fullScreen;
    fullScreen.setDelegate(&component);
    fullScreen.setRunning(true);
    QVERIFY(fullScreen.isRunning());
    QCOMPARE(effects->activeFullScreenEffect(), &fullScreen);
    fullScreen.setRunning(false);
    QCOMPARE(effects->activeFullScreenEffect(), nullptr);

    // it cannot be changed while the effect runs
    setExclusive(effect, true);
    QVERIFY(!isExclusive(effect));
    effect.setRunning(false);
}

} // namespace KWin

WAYLANDTEST_MAIN(KWin::QuickScreensTest)
#include "quick_screens_test.moc"
