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
}
