/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2017 Martin Flöser <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "virtualkeyboard_dbus.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusReply>

namespace KWin
{

VirtualKeyboardDBus::VirtualKeyboardDBus(InputMethod *parent)
    : QObject(parent)
    , m_inputMethod(parent)
{
    QDBusConnection::sessionBus().registerObject(QStringLiteral("/VirtualKeyboard"), this,
                                                 QDBusConnection::ExportAllProperties | QDBusConnection::ExportScriptableContents | // qdbuscpp2xml doesn't support yet properties with NOTIFY
                                                     QDBusConnection::ExportAllSlots);
    connect(parent, &InputMethod::activeChanged, this, &VirtualKeyboardDBus::activeChanged);
    connect(parent, &InputMethod::modeChanged, this, &VirtualKeyboardDBus::modeChanged);
    connect(parent, &InputMethod::visibleChanged, this, &VirtualKeyboardDBus::visibleChanged);
    connect(parent, &InputMethod::availableChanged, this, &VirtualKeyboardDBus::availableChanged);
    connect(parent, &InputMethod::activeClientSupportsTextInputChanged, this, &VirtualKeyboardDBus::activeClientSupportsTextInputChanged);
    connect(parent, &InputMethod::showRequested, this, &VirtualKeyboardDBus::showRequested);
}

VirtualKeyboardDBus::~VirtualKeyboardDBus() = default;

bool VirtualKeyboardDBus::isActive() const
{
    return m_inputMethod->isActive();
}

void VirtualKeyboardDBus::setMode(int mode)
{
    m_inputMethod->setMode(static_cast<InputMethod::VirtualKeyboardVisibility>(mode));
}

void VirtualKeyboardDBus::setActive(bool active)
{
    m_inputMethod->setActive(active);
}

bool VirtualKeyboardDBus::isEnabled() const
{
    return m_inputMethod->isEnabled();
}

int VirtualKeyboardDBus::mode() const
{
    return static_cast<int>(m_inputMethod->mode());
}

bool VirtualKeyboardDBus::isVisible() const
{
    return m_inputMethod->isVisible();
}

bool VirtualKeyboardDBus::isAvailable() const
{
    return m_inputMethod->isAvailable();
}

bool VirtualKeyboardDBus::activeClientSupportsTextInput() const
{
    return m_inputMethod->activeClientSupportsTextInput();
}

bool VirtualKeyboardDBus::willShowOnActive() const
{
    return isAvailable() && isEnabled() && m_inputMethod->shouldShowOnActive();
}

void VirtualKeyboardDBus::forceActivate()
{
    m_inputMethod->forceActivate();
}

void VirtualKeyboardDBus::setOnScreenKeyboardShown(bool shown)
{
    if (!calledFromDBus()) {
        return;
    }
    // the keyboard's window is found by the process that says it is shown: no coordinates are taken from the caller
    const QString caller = message().service();
    const QDBusReply<uint> pid = connection().interface()->servicePid(caller);
    if (!pid.isValid() || pid.value() == 0) {
        sendErrorReply(QDBusError::AccessDenied, QStringLiteral("The process of %1 is not known: its on-screen keyboard cannot be kept clear of").arg(caller));
        return;
    }
    m_inputMethod->setOnScreenKeyboardShown(pid.value(), shown, caller);
}

}

#include "moc_virtualkeyboard_dbus.cpp"
