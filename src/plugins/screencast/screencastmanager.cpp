/*
    SPDX-FileCopyrightText: 2018-2020 Red Hat Inc
    SPDX-FileCopyrightText: 2020 Aleix Pol Gonzalez <aleixpol@kde.org>
    SPDX-FileContributor: Jan Grulich <jgrulich@redhat.com>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "screencastmanager.h"
#include "compositor.h"
#include "core/backendoutput.h"
#include "core/output.h"
#include "core/outputbackend.h"
#include "core/renderbackend.h"
#include "outputscreencastsource.h"
#include "pipewirecore.h"
#include "regionscreencastsource.h"
#include "screencaststream.h"
#include "wayland/clientconnection.h"
#include "wayland/display.h"
#include "wayland/output.h"
#include "wayland_server.h"
#include "window.h"
#include "windowscreencastsource.h"
#include "workspace.h"

#include <KLocalizedString>

#include <algorithm>

namespace KWin
{

ScreencastManager::ScreencastManager()
    : m_screencast(new ScreencastV1Interface(waylandServer()->display(), this))
{
    getPipewireConnection();

    connect(m_screencast, &ScreencastV1Interface::windowScreencastRequested, this, &ScreencastManager::streamWindow);
    connect(m_screencast, &ScreencastV1Interface::outputScreencastRequested, this, &ScreencastManager::streamWaylandOutput);
    connect(m_screencast, &ScreencastV1Interface::virtualOutputScreencastRequested, this, &ScreencastManager::streamVirtualOutput);
    connect(m_screencast, &ScreencastV1Interface::virtualPanelScreencastRequested, this, &ScreencastManager::streamVirtualPanel);
    connect(m_screencast, &ScreencastV1Interface::regionScreencastRequested, this, &ScreencastManager::streamRegion);
}

static bool isSupportedCompositingType()
{
    if (auto backend = Compositor::self()->backend()) {
        return backend->compositingType() == OpenGLCompositing;
    }
    return false;
}

void ScreencastManager::streamWindow(ScreencastStreamV1Interface *waylandStream,
                                     const QString &winid,
                                     ScreencastV1Interface::CursorMode mode)
{
    if (!isSupportedCompositingType()) {
        waylandStream->sendFailed(i18n("Unsupported compositing type"));
        return;
    }

    auto window = Workspace::self()->findWindow(QUuid(winid));
    if (!window) {
        waylandStream->sendFailed(i18n("Could not find window id %1", winid));
        return;
    }

    const bool stereo = !waylandStream->forceMono() && window->output()->hasStereoEyes();
    auto stream = new ScreenCastStream(new WindowScreenCastSource(window, stereo), getPipewireConnection(), this);
    stream->setObjectName(window->desktopFileName());
    stream->setCursorMode(mode);

    integrateStreams(waylandStream, stream);
}

void ScreencastManager::streamVirtualOutput(ScreencastStreamV1Interface *stream,
                                            const QString &name,
                                            const QString &description,
                                            const QSize &size,
                                            double scale,
                                            ScreencastV1Interface::CursorMode mode)
{
    if (!isSupportedCompositingType()) {
        stream->sendFailed(i18n("Unsupported compositing type"));
        return;
    }

    auto output = kwinApp()->outputBackend()->createVirtualOutput(name, description, size, scale);
    streamOutput(stream, workspace()->findOutput(output), mode);
    connect(stream, &ScreencastStreamV1Interface::finished, output, [output] {
        kwinApp()->outputBackend()->removeVirtualOutput(output);
    });
}

static std::optional<pid_t> getPid(ScreencastStreamV1Interface *waylandStream)
{
    if (waylandStream->connection()->executablePath().contains("xdg-desktop-portal-kde")) {
        // HACK to avoid the portal's windows being hidden
        return std::nullopt;
    }
    return waylandStream->connection()->processId();
}

void ScreencastManager::streamVirtualPanel(ScreencastStreamV1Interface *stream, const VirtualOutputProperties &properties, ScreencastV1Interface::CursorMode mode)
{
    if (!isSupportedCompositingType()) {
        stream->sendFailed(i18n("Unsupported compositing type"));
        return;
    }
    auto backend = kwinApp()->outputBackend();
    auto panelProperties = properties;
    panelProperties.networked = true;
    // Row 1034: a split-eye panel offers the desktop sizes of the computer's own screens among its modes
    for (BackendOutput *screen : backend->outputs()) {
        if (screen->isEnabled() && !screen->isNetworked() && !screen->isPlaceholder() && !screen->isNonDesktop() && !screen->viewSize().isEmpty()
            && !panelProperties.screenSizes.contains(screen->viewSize())) {
            panelProperties.screenSizes.push_back(screen->viewSize());
        }
    }
    auto output = backend->createVirtualOutput(panelProperties);
    if (!output) {
        stream->sendFailed(i18n("Virtual panel properties are not supported"));
        return;
    }
    auto logical = workspace()->findOutput(output);
    // a split-eye panel (a headset) has its eyes from the start; a network screen without split eyes may come back in
    // the 3D format the person chose for that device, and then it has eyes too
    if (!logical || output->modeSize() != properties.pixelSize || output->refreshRate() != int(properties.refreshRate)
        || output->isSplitEyeDisplay() != properties.splitEye || (properties.splitEye && !output->hasStereoEyes())) {
        backend->removeVirtualOutput(output);
        stream->sendFailed(i18n("Virtual panel configuration could not be applied"));
        return;
    }
    connect(stream, &ScreencastStreamV1Interface::finished, output, [backend, output] {
        backend->removeVirtualOutput(output);
    });

    // the cast follows the panel, so it keeps streaming when the panel replicates another output
    auto castStream = new ScreenCastStream(new OutputScreenCastSource(output, getPid(stream)), getPipewireConnection(), this);
    castStream->setObjectName(output->name());
    castStream->setCursorMode(mode);

    integrateStreams(stream, castStream);
}

void ScreencastManager::streamWaylandOutput(ScreencastStreamV1Interface *waylandStream,
                                            OutputInterface *output,
                                            ScreencastV1Interface::CursorMode mode)
{
    if (!isSupportedCompositingType()) {
        waylandStream->sendFailed(i18n("Unsupported compositing type"));
        return;
    }

    streamOutput(waylandStream, output->handle(), mode);
}

void ScreencastManager::streamOutput(ScreencastStreamV1Interface *waylandStream,
                                     LogicalOutput *streamOutput,
                                     ScreencastV1Interface::CursorMode mode)
{
    if (!streamOutput) {
        waylandStream->sendFailed(i18n("Could not find output"));
        return;
    }

    const bool stereo = !waylandStream->forceMono() && streamOutput->hasStereoEyes();
    auto stream = new ScreenCastStream(new OutputScreenCastSource(streamOutput, getPid(waylandStream), stereo), getPipewireConnection(), this);
    stream->setObjectName(streamOutput->name());
    stream->setCursorMode(mode);

    integrateStreams(waylandStream, stream);
}

static QString rectToString(const Rect &rect)
{
    return QStringLiteral("%1,%2 %3x%4").arg(rect.x()).arg(rect.y()).arg(rect.width()).arg(rect.height());
}

static qreal devicePixelRatioForRegion(const Rect &region)
{
    qreal devicePixelRatio = 1.0;

    const auto outputs = workspace()->outputs();
    for (const LogicalOutput *output : outputs) {
        if (output->geometry().intersects(region)) {
            devicePixelRatio = std::max(devicePixelRatio, output->scale());
        }
    }

    return devicePixelRatio;
}

void ScreencastManager::streamRegion(ScreencastStreamV1Interface *waylandStream, const Rect &geometry, qreal scale, ScreencastV1Interface::CursorMode mode)
{
    if (!isSupportedCompositingType()) {
        waylandStream->sendFailed(i18n("Unsupported compositing type"));
        return;
    }

    if (!geometry.isValid()) {
        waylandStream->sendFailed(i18n("Invalid region"));
        return;
    }

    if (scale == 0) {
        scale = devicePixelRatioForRegion(geometry);
    }

    const bool stereo = !waylandStream->forceMono() && std::ranges::any_of(workspace()->outputs(), [&geometry](LogicalOutput *output) {
        return output->hasStereoEyes() && output->geometry().intersects(geometry);
    });
    auto source = new RegionScreenCastSource(geometry, scale, getPid(waylandStream), stereo);
    auto stream = new ScreenCastStream(source, getPipewireConnection(), this);
    stream->setObjectName(rectToString(geometry));
    stream->setCursorMode(mode);

    integrateStreams(waylandStream, stream);
}

void ScreencastManager::integrateStreams(ScreencastStreamV1Interface *waylandStream, ScreenCastStream *stream)
{
    connect(waylandStream, &ScreencastStreamV1Interface::finished, stream, &ScreenCastStream::close);
    connect(stream, &ScreenCastStream::closed, waylandStream, [stream, waylandStream] {
        waylandStream->sendClosed();
        stream->deleteLater();
    });
    connect(stream, &ScreenCastStream::ready, waylandStream, [waylandStream](uint nodeid, quint64 objectSerial) {
        waylandStream->sendObjectSerial(objectSerial);
        waylandStream->sendCreated(nodeid);
    });
    if (!stream->init()) {
        waylandStream->sendFailed(stream->error());
        delete stream;
    }
}

std::shared_ptr<PipeWireCore> ScreencastManager::getPipewireConnection()
{
    if (m_pipewireConnectionCache && m_pipewireConnectionCache->isValid()) {
        return m_pipewireConnectionCache;
    } else {
        std::shared_ptr<PipeWireCore> pipeWireCore = std::make_shared<PipeWireCore>();
        if (pipeWireCore->init()) {
            m_pipewireConnectionCache = pipeWireCore;
        }
        // return a valid object even if init fails
        return pipeWireCore;
    }
}

} // namespace KWin

#include "moc_screencastmanager.cpp"
