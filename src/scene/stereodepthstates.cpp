/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "scene/stereodepthstates.h"

#include "core/backendoutput.h"
#include "core/output.h"
#include "options.h"
#include "scene/stereodepth.h"
#include "wayland/surface.h"
#include "window.h"
#include "workspace.h"
#include "x11window.h"

namespace KWin
{

StereoDepthStates::StereoDepthStates(QObject *parent)
    : QObject(parent)
{
    Workspace *ws = workspace();
    connect(ws, &Workspace::windowAdded, this, [this](Window *window) {
        watch(window);
        scheduleUpdate();
    });
    connect(ws, &Workspace::windowRemoved, this, &StereoDepthStates::scheduleUpdate);
    connect(ws, &Workspace::windowActivated, this, &StereoDepthStates::scheduleUpdate);
    connect(ws, &Workspace::stackingOrderChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(ws, &Workspace::currentDesktopChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(ws, &Workspace::currentActivityChanged, this, &StereoDepthStates::scheduleUpdate);
    // an output switched into or out of a 3D mode
    auto watchOutput = [this](LogicalOutput *output) {
        connect(output->backendOutput(), &BackendOutput::changed, this, &StereoDepthStates::scheduleUpdate);
    };
    connect(ws, &Workspace::outputAdded, this, watchOutput);
    connect(ws, &Workspace::outputsChanged, this, &StereoDepthStates::scheduleUpdate);
    // the person changes the limits
    connect(options, &Options::stereoDepthChanged, this, &StereoDepthStates::scheduleUpdate);
    const auto outputs = ws->outputs();
    for (LogicalOutput *output : outputs) {
        watchOutput(output);
    }
    const auto windows = ws->windows();
    for (Window *window : windows) {
        watch(window);
    }
    scheduleUpdate();
}

void StereoDepthStates::watch(Window *window)
{
    connect(window, &Window::frameGeometryChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::outputChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::fullScreenChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::keepAboveChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::keepBelowChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::minimizedChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::hiddenChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::desktopsChanged, this, &StereoDepthStates::scheduleUpdate);
    connect(window, &Window::stereoContentChanged, this, &StereoDepthStates::scheduleUpdate);
    if (auto *x11Window = qobject_cast<X11Window *>(window)) {
        // a child window declared, or its declaration gone: its depth limits follow
        connect(x11Window, &X11Window::stereoChildrenChanged, this, &StereoDepthStates::scheduleUpdate);
    }
    if (SurfaceInterface *surface = window->surface()) {
        // a surface may be followed before its window is shown, or again later
        connect(surface, &SurfaceInterface::stereoDepthFollowed, this, &StereoDepthStates::scheduleUpdate);
    }
}

void StereoDepthStates::scheduleUpdate()
{
    if (m_scheduled) {
        return;
    }
    m_scheduled = true;
    QMetaObject::invokeMethod(this, &StereoDepthStates::update, Qt::QueuedConnection);
}

void StereoDepthStates::update()
{
    m_scheduled = false;
    const auto windows = workspace()->windows();
    for (Window *window : windows) {
        if (auto *x11Window = qobject_cast<X11Window *>(window)) {
            // an X11 window cannot make a kde_stereo_depth_v1 object: the limits of its output
            // reach it as a property, whether or not its surface exists yet
            x11Window->updateStereoDepthLimits(StereoDepth::sunkLimit(window->output()), StereoDepth::poppedLimit(window->output()));
        }
        SurfaceInterface *surface = window->surface();
        if (!surface || window->isDeleted()) {
            continue;
        }
        bool followed = false;
        surface->traverseTree([&followed](SurfaceInterface *child) {
            followed = followed || child->followsStereoDepth();
        });
        if (!followed) {
            continue;
        }
        const bool awake = StereoDepth::isAwake(window);
        const Qt::Edges edges = StereoDepth::outputEdges(window);
        // the limits of the output the window mainly sits on: the person's, built on that display
        const LogicalOutput *output = window->output();
        const qreal sunk = StereoDepth::sunkLimit(output);
        const qreal popped = StereoDepth::poppedLimit(output);
        const auto element = StereoDepth::elementLimit(output);
        const uint32_t outputWidth = output ? output->pixelSize().width() : 0;
        const QUuid outputId = output ? QUuid(output->backendOutput()->uuid()) : QUuid();
        surface->traverseTree([awake, edges, sunk, popped, outputWidth, outputId, element](SurfaceInterface *child) {
            if (child->followsStereoDepth()) {
                child->setStereoDepthState(awake, edges, sunk, popped, outputWidth, outputId, element);
            }
        });
    }
}

}

#include "moc_stereodepthstates.cpp"
