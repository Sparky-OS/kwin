/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/stereodepthcoding.h"
#include "drm_abstract_output.h"
#include "drm_object.h"
#include "drm_plane.h"
#include "drm_stereo.h"
#include "utils/filedescriptor.h"

#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QSize>
#include <QTimer>
#include <chrono>
#include <xf86drmMode.h>

namespace KWin
{

class DrmConnector;
class DrmGpu;
class DrmFramebuffer;
class DrmPipeline;
class DumbSwapchain;
class DrmLease;
class OutputChangeSet;

class KWIN_EXPORT DrmOutput : public DrmAbstractOutput
{
    Q_OBJECT

public:
    explicit DrmOutput(const std::shared_ptr<DrmConnector> &connector, DrmPipeline *pipeline);

    DrmConnector *connector() const;
    DrmPipeline *pipeline() const;

    bool testPresentation(const std::shared_ptr<OutputFrame> &frame) override;
    bool present(const QList<OutputLayer *> &layersToUpdate, const std::shared_ptr<OutputFrame> &frame) override;
    void repairPresentation() override;
    bool recommendsOverlayUse() const override;

    bool queueChanges(const std::shared_ptr<OutputChangeSet> &properties);
    void applyQueuedChanges(const std::shared_ptr<OutputChangeSet> &properties);
    void revertQueuedChanges();

    bool shouldDisableNonPrimaryPlanes() const;
    bool presentAsync(OutputLayer *layer, std::optional<std::chrono::nanoseconds> allowedVrrDelay) override;
    void setAutoRotateAvailable(bool isAvailable) override;
    void setAutoBrightnessAvailable(bool isAvailable) override;

    DrmLease *lease() const;
    bool addLeaseObjects(QList<uint32_t> &objectList);
    void leased(DrmLease *lease);
    void leaseEnded();

    void setChannelFactors(const QVector3D &rgb) override;
    void updateConnectorProperties();
    /**
     * The capabilities again, for a change of renderer: the colour intensity is drawn by the OpenGL output
     * pass only (row 687).
     */
    void updateCapabilities();

    /**
     * @returns whether or not the renderer should apply channel factors
     */
    bool needsShadowBuffer() const;
    /**
     * The 3D structure the output is being sent in (the current mode's), or anaglyph on
     * any output; StereoLayout::None for 2D. The desktop is drawn into both eyes
     * (EglGbmLayerSurface).
     */
    /**
     * How the depth of the current picture and depth mode is coded, none for other modes.
     */
    std::optional<StereoDepthCoding> stereoDepthCoding() const;
    StereoLayout activeStereoLayout() const;
    bool hasStereoEyes() const override;
    bool frameSequentialNeedsNewFrame() const override;
    /**
     * How many frames the render loop may have pending in @p layout: two with atomic modesetting
     * (triple buffering), one in KWin's own frame sequential layouts, where every frame is for
     * the refresh right after the last one.
     */
    uint32_t maxPendingFrames(StereoLayout layout) const;
    StereoEye stereoPairEye() const;
    OutputTransform stereoPairTransform() const;
    void setSharedPrimaryBuffer(const std::shared_ptr<DrmFramebuffer> &buffer);

    void removePipeline();
    void maybeUpdateDpmsState();

    const State &nextState() const;
    Colorimetry wireColor(const State &next) const;
    TransferFunction::Type wireTransfer(const State &next) const;

private:
    void tryKmsColorOffloading(State &next);
    double calculateMaxArtificialHdrHeadroom(const State &next) const;
    std::shared_ptr<ColorDescription> createColorDescription(const State &next) const;
    Capabilities computeCapabilities() const;
    void updateInformation();
    void unsetBrightnessDevice() override;
    void updateBrightness(double newBrightness, double newArtificialHdrHeadroom, double newDimming);
    std::optional<StereoDepthCoding> stereoDepthCoding(const State &state) const;
    void maybeScheduleRepaints(const State &next);
    std::optional<uint32_t> decideAutomaticBpcLimit() const;
    void refreshModes(State *nextState) const;
    void maybeFixCurrentMode(State *nextState) const;

    DrmGpu *const m_gpu;
    DrmPipeline *m_pipeline;
    const std::shared_ptr<DrmConnector> m_connector;

    DrmLease *m_lease = nullptr;

    QVector3D m_sRgbChannelFactors = {1, 1, 1};
    bool m_needsShadowBuffer = false;
    // a layout on the 2D mode (no 3D signal): side by side, top and bottom or anaglyph
    PresentationMode m_desiredPresentationMode = PresentationMode::VSync;
    bool m_autoRotateAvailable = false;
    bool m_autoBrightnessAvailable = false;

    std::optional<State> m_nextState;
};

}

Q_DECLARE_METATYPE(KWin::DrmOutput *)
