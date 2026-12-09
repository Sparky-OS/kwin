/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>
    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "kwin_export.h"

#include <optional>
#include <utility>
#include <QSize>
#include <QString>
#include <QStringList>

namespace KWin
{
class BackendOutput;

enum class StereoReplicaFailure {
    Renderer,
    EyeBuffer,
};

KWIN_EXPORT void setStereoReplicaProblem(BackendOutput *output, std::optional<StereoReplicaFailure> failure, bool capture = false);
KWIN_EXPORT void setStereoReplicaConfigurationProblem(BackendOutput *output, std::optional<StereoReplicaFailure> failure, const QString &identity);
// Row 1034: the size chosen for sending a split-eye panel's picture, and the size it is sent at instead; nullopt clears
KWIN_EXPORT void setTransmissionSizeProblem(BackendOutput *output, std::optional<std::pair<QSize, QSize>> chosenAndSent);

/**
 * Tells the person, through the edition's problems engine, that Xwayland stopped and the X11 @p programs on it were
 * closed, at @p time (the person's own store, a notice; empty @p programs when none had a window). The notice stays
 * until the person dismisses it; a later stop replaces it.
 */
KWIN_EXPORT void setXwaylandStoppedNotice(const QString &time, const QStringList &programs);

enum class ColourProfileFailure {
    Missing,
    Unreadable,
};
/**
 * Tells the person, through the edition's problems engine, that a colour profile measured for @p output's screen is known
 * and getting it needs them: the notice carries a "Get the profile" button that runs @p command in their session. An
 * empty @p command clears the notice. Only the engine's library is called (no process is started), since this runs while
 * KWin makes its first output configuration.
 */
KWIN_EXPORT void setColourProfileOffer(BackendOutput *output, const QStringList &command);
/**
 * Tells the person that the colour profile @p path saved for @p output's screen could not be used (@p failure), so the
 * screen shows sRGB; std::nullopt clears it. Only the engine's library is called.
 */
KWIN_EXPORT void setColourProfileFailure(BackendOutput *output, const QString &path, std::optional<ColourProfileFailure> failure);
}
