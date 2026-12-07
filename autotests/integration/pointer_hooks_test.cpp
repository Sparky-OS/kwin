/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "input.h"
#include "pointer_input.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KWayland/Client/surface.h>

namespace KWin
{

static const QString s_socketName = QStringLiteral("wayland_test_pointer_hooks-0");

/*
 * The hovered-window finder and the pointer position limiter of merge request 8671: a plugin decides which window is
 * under the pointer and where a motion puts the pointer (a tracked 3D scene, where the ray and not the pointer's place
 * on the desktop picks the window), and an empty function gives KWin's own behaviour back.
 */
class PointerHooksTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void testHoveredWindowFinder();
    void testPositionLimiter();
};

void PointerHooksTest::initTestCase()
{
    QVERIFY(waylandServer()->init(s_socketName));
    kwinApp()->start();
    Test::setOutputConfig({Rect(0, 0, 1280, 1024)});
}

void PointerHooksTest::init()
{
    QVERIFY(Test::setupWaylandConnection(Test::AdditionalWaylandInterface::Seat));
    QVERIFY(Test::waitForWaylandPointer());
    workspace()->setActiveOutput(QPoint(640, 512));
    input()->pointer()->warp(QPointF(640, 900));
}

void PointerHooksTest::cleanup()
{
    input()->pointer()->setHoveredWindowFinder({});
    input()->pointer()->setPositionLimiter({});
    Test::destroyWaylandConnection();
}

void PointerHooksTest::testHoveredWindowFinder()
{
    std::unique_ptr<KWayland::Client::Surface> surfaceA(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> toplevelA(Test::createXdgToplevelSurface(surfaceA.get()));
    Window *a = Test::renderAndWaitForShown(surfaceA.get(), QSize(400, 300), Qt::blue);
    QVERIFY(a);
    a->move(QPoint(0, 0));
    std::unique_ptr<KWayland::Client::Surface> surfaceB(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> toplevelB(Test::createXdgToplevelSurface(surfaceB.get()));
    Window *b = Test::renderAndWaitForShown(surfaceB.get(), QSize(400, 300), Qt::red);
    QVERIFY(b);
    b->move(QPoint(600, 0));

    quint32 timestamp = 1;
    Test::pointerMotion(QPointF(200, 150), timestamp++);
    QCOMPARE(input()->pointer()->hover(), a);

    // the finder names the window, wherever the pointer is
    input()->pointer()->setHoveredWindowFinder([b]() {
        return b;
    });
    Test::pointerMotion(QPointF(210, 150), timestamp++);
    QCOMPARE(input()->pointer()->pos(), QPointF(210, 150));
    QCOMPARE(input()->pointer()->hover(), b);
    QCOMPARE(input()->pointer()->focus(), b);

    // or no window at all
    input()->pointer()->setHoveredWindowFinder([]() {
        return static_cast<Window *>(nullptr);
    });
    Test::pointerMotion(QPointF(220, 150), timestamp++);
    QCOMPARE(input()->pointer()->hover(), nullptr);

    // an empty function gives KWin's own finder back: the window at the pointer's place
    input()->pointer()->setHoveredWindowFinder({});
    Test::pointerMotion(QPointF(230, 150), timestamp++);
    QCOMPARE(input()->pointer()->hover(), a);
    Test::pointerMotion(QPointF(800, 150), timestamp++);
    QCOMPARE(input()->pointer()->hover(), b);
}

void PointerHooksTest::testPositionLimiter()
{
    QList<QPointF> asked;
    QList<QPointF> motions;
    input()->pointer()->setPositionLimiter([&asked, &motions](const QPointF &pos, const QPointF &relativeMotion, std::chrono::microseconds) {
        asked << pos;
        motions << relativeMotion;
        return QPointF(100, 200);
    });

    // an absolute motion: the limiter is asked with the new place and puts the pointer where it says
    quint32 timestamp = 1;
    Test::pointerMotion(QPointF(500, 500), timestamp++);
    QCOMPARE(asked.last(), QPointF(500, 500));
    QCOMPARE(input()->pointer()->pos(), QPointF(100, 200));

    // a relative motion reaches it with the motion itself, from the pointer's place
    Test::pointerMotionRelative(QPointF(10, -5), timestamp++);
    QCOMPARE(motions.last(), QPointF(10, -5));
    QCOMPARE(asked.last(), QPointF(110, 195));
    QCOMPARE(input()->pointer()->pos(), QPointF(100, 200));

    // an empty function gives KWin's own limits back
    input()->pointer()->setPositionLimiter({});
    Test::pointerMotion(QPointF(700, 600), timestamp++);
    QCOMPARE(input()->pointer()->pos(), QPointF(700, 600));
    const int before = asked.size();
    Test::pointerMotionRelative(QPointF(10, -5), timestamp++);
    QCOMPARE(input()->pointer()->pos(), QPointF(710, 595));
    QCOMPARE(asked.size(), before);
}

} // namespace KWin

WAYLANDTEST_MAIN(KWin::PointerHooksTest)
#include "pointer_hooks_test.moc"
