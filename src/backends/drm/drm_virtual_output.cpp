/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2018 Roman Gilg <subdiff@gmail.com>
    SPDX-FileCopyrightText: 2021 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_virtual_output.h"

#include "core/outputconfiguration.h"
#include "core/renderbackend.h"
#include "drm_backend.h"
#include "drm_gpu.h"
#include "drm_layer.h"
#include "drm_render_backend.h"
#include "utils/softwarevsyncmonitor.h"

namespace KWin
{

DrmVirtualOutput::DrmVirtualOutput(DrmBackend *backend, const QString &name, const QString &description, const QSize &size, qreal scale)
    : m_backend(backend)
    , m_vsyncMonitor(SoftwareVsyncMonitor::create())
{
    connect(m_vsyncMonitor.get(), &VsyncMonitor::vblankOccurred, this, &DrmVirtualOutput::vblank);

    auto mode = std::make_shared<OutputMode>(OutputModeline(size, 60000, OutputModeline::Flag::Preferred));
    m_renderLoop->setRefreshRate(mode->refreshRate());

    setInformation(Information{
        .name = QStringLiteral("Virtual-") + name,
        .model = description,
        .physicalSize = size,
        .capabilities = Capability::CustomModes,
    });

    setState(State{
        .scale = scale,
        .modes = {mode},
        .currentMode = mode,
    });

    recreateSurface();
}

DrmVirtualOutput::DrmVirtualOutput(DrmBackend *backend, const VirtualOutputProperties &properties)
    : DrmVirtualOutput(backend, properties.name, properties.description, properties.pixelSize, properties.scale)
{
    initializeVirtualOutput(properties);
    m_renderLoop->setRefreshRate(properties.refreshRate);
    m_vsyncMonitor->setRefreshRate(properties.refreshRate);
}

bool DrmVirtualOutput::hasStereoEyes() const
{
    return isStereoPair() || currentMode()->flags() & OutputModeline::AllStereo3D;
}

DrmVirtualOutput::~DrmVirtualOutput()
{
}

bool DrmVirtualOutput::testPresentation(const std::shared_ptr<OutputFrame> &frame)
{
    return true;
}

bool DrmVirtualOutput::present(const QList<OutputLayer *> &layersToUpdate, const std::shared_ptr<OutputFrame> &frame)
{
    m_frame = frame;
    m_vsyncMonitor->arm();
    return true;
}

void DrmVirtualOutput::vblank(std::chrono::nanoseconds timestamp)
{
    if (m_frame) {
        m_frame->presented(timestamp, PresentationMode::VSync);
        m_frame.reset();
    }
}

DrmOutputLayer *DrmVirtualOutput::primaryLayer() const
{
    return m_layer.get();
}

void DrmVirtualOutput::recreateSurface()
{
    m_layer = m_backend->renderBackend()->createLayer(this);
}

void DrmVirtualOutput::applyChanges(const OutputConfiguration &config)
{
    auto props = config.constChangeSet(this);
    if (!props) {
        return;
    }
    Q_EMIT aboutToChange(props.get());

    State next = m_state;
    next.enabled = props->enabled.value_or(m_state.enabled);
    next.anaglyph = props->anaglyph.value_or(m_state.anaglyph);
    next.otherStereoFormats = props->otherStereoFormats.value_or(m_state.otherStereoFormats);
    next.stereoGlasses = props->stereoGlasses.value_or(m_state.stereoGlasses);
    next.transmissionSize = props->transmissionSize.value_or(m_state.transmissionSize);
    next.automaticMode = props->automaticMode.value_or(m_state.automaticMode);
    next.transform = props->transform.value_or(m_state.transform);
    next.position = props->pos.value_or(m_state.position);
    next.scale = props->scale.value_or(m_state.scale);
    next.scaleSetting = props->scaleSetting.value_or(m_state.scaleSetting);
    next.uuid = props->uuid.value_or(m_state.uuid);
    next.replicationSource = props->replicationSource.value_or(m_state.replicationSource);
    next.stereoPartner = props->stereoPartner.value_or(m_state.stereoPartner);
    next.stereoPairMode = props->stereoPairMode.value_or(m_state.stereoPairMode);
    next.stereoPairRole = props->stereoPairRole.value_or(m_state.stereoPairRole);
    next.stereoPairReflection = props->stereoPairReflection.value_or(m_state.stereoPairReflection);
    next.stereoSwapEyes = props->stereoSwapEyes.value_or(m_state.stereoSwapEyes);
    next.ized3dMode = props->ized3dMode.value_or(m_state.ized3dMode);
    next.ized3dTransfer = props->ized3dTransfer.value_or(m_state.ized3dTransfer);
    next.sideBySideFullTiming = props->sideBySideFullTiming.value_or(m_state.sideBySideFullTiming);
    next.stereoDepthSource = props->stereoDepthSource.value_or(m_state.stereoDepthSource);
    next.stereoViewingDistance = props->stereoViewingDistance.value_or(m_state.stereoViewingDistance);
    next.priority = props->priority.value_or(m_state.priority);
    next.deviceOffset = props->deviceOffset.value_or(m_state.deviceOffset);
    if (props->customModes.has_value()) {
        next.customModes = *props->customModes;

        QList<std::shared_ptr<OutputMode>> newModes;
        for (const auto &mode : next.modes) {
            if (mode->flags() & OutputModeline::Flag::Custom) {
                continue;
            }
            newModes.push_back(mode);
        }
        for (const auto &custom : next.customModes) {
            const OutputModeline modeline = OutputModeline::custom(custom);
            if (auto mode = modeline.match(next.modes)) {
                newModes.push_back(mode);
            } else {
                newModes.push_back(std::make_shared<OutputMode>(modeline));
            }
        }
        next.modes = newModes;
    }

    if (offersNetworkFormats()) {
        // a network screen makes the format twins of its 2D mode from the person's switches, as a monitor does;
        // a twin the switches no longer offer goes, and the screen is back in 2D
        next.modes = withNetworkFormatModes(next.modes, next.anaglyph, next.otherStereoFormats);
        if (next.currentMode && !next.modes.contains(next.currentMode)) {
            next.currentMode = nullptr;
        }
    }

    next.desiredMode = props->desiredMode.value_or(m_state.desiredMode);
    if (props->currentMode) {
        next.currentMode = props->currentMode->match(next.modes);
    }

    if (!next.currentMode) {
        next.currentMode = next.modes.front();
    } else if (!next.modes.contains(next.currentMode)) {
        next.modes.push_front(next.currentMode);
        next.currentMode->setRemoved();
    }

    // Row 1034: automatic mode chooses a split-eye panel's mode from what it shows, its own desktop or a replica
    if (next.automaticMode) {
        if (const auto mode = automaticVirtualMode(next.modes, m_backend->outputs(), next.replicationSource, next.headsetView)) {
            next.currentMode = mode;
            next.desiredMode = mode->modeline();
        }
    }

    setState(next);
    m_information.initialVirtualMode.reset();
    m_renderLoop->setRefreshRate(next.currentMode->refreshRate());
    m_vsyncMonitor->setRefreshRate(next.currentMode->refreshRate());

    Q_EMIT changed();
}

}

#include "moc_drm_virtual_output.cpp"
