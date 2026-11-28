/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2017 Martin Flöser <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "inputmethod.h"
#include <QDBusContext>
#include <QObject>

namespace KWin
{

class KWIN_EXPORT VirtualKeyboardDBus : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.kwin.VirtualKeyboard")
    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged)
    Q_PROPERTY(int mode READ mode WRITE setMode NOTIFY modeChanged)
    Q_PROPERTY(bool active READ isActive WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(bool visible READ isVisible NOTIFY visibleChanged)
    Q_PROPERTY(bool activeClientSupportsTextInput READ activeClientSupportsTextInput NOTIFY activeClientSupportsTextInputChanged)

public:
    explicit VirtualKeyboardDBus(InputMethod *inputMethod);
    ~VirtualKeyboardDBus() override;
    bool isEnabled() const;
    int mode() const;

    bool activeClientSupportsTextInput() const;
    bool isVisible() const;
    bool isActive() const;
    bool isAvailable() const;
    void setMode(int mode);
    void setActive(bool active);

    Q_SCRIPTABLE bool willShowOnActive() const;
    Q_SCRIPTABLE void forceActivate();
    /**
     * For an on-screen keyboard that is not the input method (the keyboard of Fcitx 5 is one): the calling program's
     * layer-shell window is its keyboard, now @p shown or hidden. While it is shown, KWin keeps the focused window clear of
     * it as it does for its own input panel.
     */
    Q_SCRIPTABLE void setOnScreenKeyboardShown(bool shown);

Q_SIGNALS:
    Q_SCRIPTABLE void modeChanged();
    Q_SCRIPTABLE void activeChanged();
    Q_SCRIPTABLE void visibleChanged();
    Q_SCRIPTABLE void availableChanged();
    Q_SCRIPTABLE void activeClientSupportsTextInputChanged();
    /**
     * A text field asked for the on-screen keyboard, also one that already has the focus (a second touch on it).
     */
    Q_SCRIPTABLE void showRequested();

private:
    InputMethod *const m_inputMethod;
};

}
