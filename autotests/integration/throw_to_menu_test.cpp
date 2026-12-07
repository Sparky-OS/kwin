/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "kwin_wayland_test.h"

#include "core/backendoutput.h"
#include "core/output.h"
#include "core/outputbackend.h"
#include "pointer_input.h"
#include "useractions.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KWayland/Client/surface.h>

#include <QApplication>
#include <QMenu>

#include <linux/input.h>

using namespace KWin;

// The window menu keeps "Move to Screen" for the computer's own screens; a network screen (an output made for a
// device on the network, flagged as networked) is listed under "Throw to" instead, by the device's name.
class ThrowToMenuTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();
    void testNetworkScreensUnderThrowTo();

private:
    QMenu *submenu(const QString &title) const;
};

void ThrowToMenuTest::initTestCase()
{
    qRegisterMetaType<KWin::Window *>();
    QVERIFY(waylandServer()->init(qAppName()));
    kwinApp()->start();
    Test::setOutputConfig({
        Rect(0, 0, 1280, 1024),
        Rect(1280, 0, 1280, 1024),
    });
    QCOMPARE(workspace()->outputs().count(), 2);
}

void ThrowToMenuTest::init()
{
    QVERIFY(Test::setupWaylandConnection());
    workspace()->setActiveOutput(QPoint(640, 512));
    KWin::input()->pointer()->warp(QPoint(640, 512));
}

void ThrowToMenuTest::cleanup()
{
    Test::destroyWaylandConnection();
}

QMenu *ThrowToMenuTest::submenu(const QString &title) const
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        auto menu = qobject_cast<QMenu *>(widget);
        if (!menu || !menu->isVisible()) {
            continue;
        }
        for (QAction *action : menu->actions()) {
            if (action->menu() && action->text() == title) {
                // the entries are made when the submenu is about to show
                QMetaObject::invokeMethod(action->menu(), "aboutToShow");
                return action->menu();
            }
        }
    }
    return nullptr;
}

void ThrowToMenuTest::testNetworkScreensUnderThrowTo()
{
    const auto outputCount = workspace()->outputs().size();
    // a network screen as a Throw makes it: the screencast request marks the output it creates as networked
    BackendOutput *device = kwinApp()->outputBackend()->createVirtualOutput(VirtualOutputProperties{
        .name = QStringLiteral("cast-menu-device"),
        .description = QStringLiteral("Living room TV"),
        .pixelSize = QSize(1280, 720),
        .refreshRate = 30000,
        .scale = 1,
        .networked = true,
    });
    QVERIFY(device);
    QTRY_COMPARE(workspace()->outputs().size(), outputCount + 1);
    QVERIFY(device->isNetworked());
    LogicalOutput *deviceOutput = workspace()->findOutput(device);
    QVERIFY(deviceOutput);

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    auto window = Test::renderAndWaitForShown(surface.get(), QSize(100, 50), Qt::blue);
    QVERIFY(window);
    QVERIFY(window->output() != deviceOutput);

    workspace()->showWindowMenu(Rect(), window);
    auto userActionsMenu = workspace()->userActionsMenu();
    QTRY_VERIFY(userActionsMenu->isShown());

    // the computer's own screens, and only those
    QMenu *moveTo = submenu(QStringLiteral("Move to &Screen"));
    QVERIFY(moveTo);
    QStringList moveEntries;
    for (QAction *action : moveTo->actions()) {
        moveEntries << action->text();
    }
    QCOMPARE(moveEntries.size(), 2);
    for (const QString &entry : moveEntries) {
        QVERIFY2(!entry.contains(QStringLiteral("cast-menu-device")) && !entry.contains(QStringLiteral("Living room TV")), qPrintable(entry));
    }

    // the network screen, by the device's name
    QMenu *throwTo = submenu(QStringLiteral("Throw &to"));
    QVERIFY(throwTo);
    QCOMPARE(throwTo->actions().size(), 1);
    QAction *throwAction = throwTo->actions().first();
    QVERIFY2(throwAction->text().contains(QStringLiteral("Living room TV")), qPrintable(throwAction->text()));
    throwAction->trigger();
    QTRY_COMPARE(window->output(), deviceOutput);

    Test::keyboardKeyPressed(KEY_ESC, 0);
    Test::keyboardKeyReleased(KEY_ESC, 1);
    QTRY_VERIFY(!userActionsMenu->isShown());

    // a window on the network screen can be brought back with "Move to Screen"
    workspace()->showWindowMenu(Rect(), window);
    QTRY_VERIFY(userActionsMenu->isShown());
    moveTo = submenu(QStringLiteral("Move to &Screen"));
    QVERIFY(moveTo);
    QCOMPARE(moveTo->actions().size(), 2);
    moveTo->actions().first()->trigger();
    QTRY_VERIFY(window->output() != deviceOutput);
    Test::keyboardKeyPressed(KEY_ESC, 0);
    Test::keyboardKeyReleased(KEY_ESC, 1);
    QTRY_VERIFY(!userActionsMenu->isShown());

    kwinApp()->outputBackend()->removeVirtualOutput(device);
    QTRY_COMPARE(workspace()->outputs().size(), outputCount);
}

WAYLANDTEST_MAIN(ThrowToMenuTest)
#include "throw_to_menu_test.moc"
