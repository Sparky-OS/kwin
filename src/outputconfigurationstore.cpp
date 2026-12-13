/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "outputconfigurationstore.h"
#include "core/iccprofile.h"
#include "core/inputdevice.h"
#include "core/outputbackend.h"
#include "core/outputconfiguration.h"
#include "input.h"
#include "input_event.h"
#include "kscreenintegration.h"
#include "outputconfiglogging.h"
#include "utils/displayprofilerecords.h"
#include "utils/orientationsensor.h"
#include "utils/stereoreplicaproblems.h"
#include "workspace.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>
#include <ranges>

namespace KWin
{

// HDMI 3D modes are listed with the others but only ever set by the user
static bool isStereo3D(OutputModeline::Flags flags)
{
    return flags & OutputModeline::AllStereo3D || flags.testFlag(OutputModeline::Flag::VirtualStereo);
}

// USB-C 3D glasses that take their 3D picture two eyes wide, by the EDID's manufacturer and product. Each entry is
// the identity of a real EDID read from those glasses; the twin is taken only when the glasses announce a mode two
// eyes wide under that identity, so in a 2D mode an entry only turns the output's glasses option on.
// XREAL One Pro: the EDID read from an owner's glasses on 24 Oct 2026 (PnP ID MRG, product 0x4100, the same
// in the 2D, half, full and Real 3D modes; autotests/integration/data/xreal-one-pro-*.bin). The One and the 1S
// are not identified yet; the USB product identifiers (0x0435 to 0x043e) belong to the IMU, not to the display.
// XREAL Air 2 Pro and VITURE Pro XR: published EDIDs of both modes, the same identity in 2D and in Full SBS, which
// is one 3840x1080 at 60 Hz. The others: published 2D EDIDs, their Full SBS EDID not published yet. Every source
// is in autotests/integration/data/usb-c-glasses-edids.txt.
static const struct
{
    const char *pnpId;
    uint16_t product;
} s_stereoGlasses[] = {
    {"MRG", 0x4100}, // XREAL One Pro
    {"MRG", 0x3135}, // XREAL Air 2 Pro
    {"CVT", 0x3132}, // VITURE Pro XR (the EDID's name is "VITURE")
    {"MRG", 0x3131}, // Nreal Light
    {"MRG", 0x3132}, // XREAL Air (Nreal Air)
    {"VIT", 0x0120}, // VITURE Beast
    {"LBT", 0x4752}, // Rokid Air
    {"LBT", 0x4753}, // Rokid Max
    {"TCL", 0x03d4}, // TCL "SmartGlasses" (RayNeo Air series)
    {"TCL", 0x03d5}, // TCL "SmartGlasses", 120 Hz
};

static bool isStereoGlasses(const Edid &edid)
{
    return std::ranges::any_of(s_stereoGlasses, [&edid](const auto &glasses) {
        return edid.pnpId() == glasses.pnpId && edid.productCode() == glasses.product;
    });
}

// the side by side (full) twin of a plain 2D mode two eyes wide: for glasses, the one 3D mode
// chosen without the user, as a 2D desktop across their 3840x1080 shows a stretched left half to the left eye
static std::optional<OutputModeline> glassesTwin(const OutputModeline &mode)
{
    if (isStereo3D(mode.flags()) || !isTwoEyesWide(mode.size())) {
        return std::nullopt;
    }
    return OutputModeline(mode.size(), mode.refreshRate(), (mode.flags() & ~OutputModeline::Flags(OutputModeline::Flag::Preferred)) | OutputModeline::Flag::VirtualStereo | OutputModeline::Flag::Stereo3DSideBySideFull);
}

// The right eye first twins of rows, columns, checkerboard and frame sequential are no longer listed: the eye order
// of an output is its one swap eyes setting, applied to every 3D mode. A twin saved by an earlier KWin is the left
// eye first mode with the swap flipped, which draws the same picture.
static std::optional<OutputModeline> withLeftEyeFirst(const OutputModeline &mode)
{
    using Flag = OutputModeline::Flag;
    static constexpr std::pair<Flag, Flag> twins[] = {
        {Flag::Stereo3DRowsRightFirst, Flag::Stereo3DRowsLeftFirst},
        {Flag::Stereo3DColumnsRightFirst, Flag::Stereo3DColumnsLeftFirst},
        {Flag::Stereo3DCheckerboardRightFirst, Flag::Stereo3DCheckerboardLeftFirst},
        {Flag::Stereo3DSequentialRightFirst, Flag::Stereo3DSequentialLeftFirst},
    };
    for (const auto &[rightFirst, leftFirst] : twins) {
        if (mode.flags() & rightFirst) {
            return OutputModeline(mode.size(), mode.refreshRate(), (mode.flags() & ~OutputModeline::Flags(rightFirst)) | leftFirst);
        }
    }
    return std::nullopt;
}

static bool canRestoreVirtualMode(BackendOutput *output, const OutputModeline &saved, bool anaglyph, bool otherStereoFormats, const std::optional<QList<CustomModeDefinition>> &customModes)
{
    using Flag = OutputModeline::Flag;
    if (!(saved.flags() & Flag::VirtualStereo)) {
        return false;
    }
    const auto layouts = saved.flags() & ~(Flag::Preferred | Flag::Generated | Flag::Custom | Flag::ReducedBlanking | Flag::VirtualStereo | Flag::Interlaced);
    const bool anaglyphLayout = layouts == Flag::Stereo3DAnaglyphModern || layouts == Flag::Stereo3DAnaglyphCrt;
    // the hand-switched packings, and the side by side (full) twin of a mode two eyes wide
    const bool halfLayout = layouts == Flag::Stereo3DSideBySideHalf || layouts == Flag::Stereo3DTopAndBottom || layouts == Flag::Stereo3DSideBySideFull;
    const bool spatialLayout = layouts == Flag::Stereo3DRowsLeftFirst || layouts == Flag::Stereo3DRowsRightFirst
        || layouts == Flag::Stereo3DColumnsLeftFirst || layouts == Flag::Stereo3DColumnsRightFirst
        || layouts == Flag::Stereo3DCheckerboardLeftFirst || layouts == Flag::Stereo3DCheckerboardRightFirst;
    // frame sequential: KWin's own twins and DisplayPort's
    const bool sequentialLayout = layouts == Flag::Stereo3DSequentialLeftFirst || layouts == Flag::Stereo3DSequentialRightFirst
        || layouts == Flag::Stereo3DSequentialDisplayPort;
    if (!(anaglyph && anaglyphLayout) && !(otherStereoFormats && (halfLayout || spatialLayout || sequentialLayout))) {
        return false;
    }
    if ((anaglyphLayout || spatialLayout) && output->edid().requiresYcbcr420(saved.size(), saved.refreshRate())) {
        return false;
    }
    const auto modes = output->modes();
    bool nativeSize = false;
    bool baseExists = false;
    for (const auto &mode : modes) {
        if (mode->isRemoved() || isStereo3D(mode->flags())) {
            continue;
        }
        if (mode->size() == saved.size()) {
            nativeSize |= bool(mode->flags() & Flag::Preferred);
            baseExists |= mode->refreshRate() == saved.refreshRate()
                && (mode->flags() & ~OutputModeline::Flags(Flag::Preferred)) == (saved.flags() & ~(Flag::Preferred | Flag::VirtualStereo | layouts));
        }
    }
    if ((saved.flags() & Flag::Custom) && customModes) {
        const OutputModeline base(saved.size(), saved.refreshRate(), saved.flags() & ~(Flag::VirtualStereo | layouts));
        baseExists |= base.match(*customModes).has_value();
    }
    return baseExists && (!spatialLayout || nativeSize);
}

// Older configurations did not carry scan type. Prefer an exact match, then recover
// an interlaced mode only when its progressive counterpart cannot be restored.
static std::optional<OutputModeline> restoreScanType(BackendOutput *output, const std::optional<OutputModeline> &saved, bool scanTypeKnown, bool anaglyph, bool otherStereoFormats, const std::optional<QList<CustomModeDefinition>> &customModes)
{
    if (!saved || scanTypeKnown || (saved->flags() & OutputModeline::Flag::Custom)) {
        return saved;
    }
    const auto exists = [&](const OutputModeline &mode) {
        return mode.match(output->modes()) || canRestoreVirtualMode(output, mode, anaglyph, otherStereoFormats, customModes);
    };
    if (exists(*saved)) {
        return saved;
    }
    const OutputModeline interlaced(saved->size(), saved->refreshRate(), saved->flags() | OutputModeline::Flag::Interlaced);
    return exists(interlaced) ? std::make_optional(interlaced) : saved;
}

OutputConfigurationStore::OutputConfigurationStore()
{
    load();
}

OutputConfigurationStore::~OutputConfigurationStore()
{
    save();
}

void OutputConfigurationStore::clear()
{
    m_setups.clear();
    m_outputs.clear();
}

std::optional<std::pair<OutputConfiguration, OutputConfigurationStore::ConfigType>> OutputConfigurationStore::queryConfig(const QList<BackendOutput *> &outputs, bool isLidClosed, AccelerometerOrientation orientation, bool isTabletMode)
{
    QList<BackendOutput *> relevantOutputs;
    std::copy_if(outputs.begin(), outputs.end(), std::back_inserter(relevantOutputs), [](BackendOutput *output) {
        return !output->isNonDesktop() && !output->isPlaceholder();
    });
    if (relevantOutputs.isEmpty()) {
        return std::nullopt;
    }
    // assigns uuids, if the outputs don't have one yet
    registerOutputs(outputs);
    if (const auto opt = isLidClosed ? std::nullopt : findSetup(relevantOutputs, false)) {
        const auto &[setup, outputStates] = *opt;
        auto config = setupToConfig(setup, outputStates);
        applyOrientationReading(config, relevantOutputs, orientation, isTabletMode);
        applyMirroring(config, relevantOutputs);
        return std::make_tuple(config, ConfigType::Preexisting);
    }
    auto config = generateConfig(relevantOutputs, isLidClosed);
    applyOrientationReading(config, relevantOutputs, orientation, isTabletMode);
    applyMirroring(config, relevantOutputs);
    return std::make_tuple(config, ConfigType::Generated);
}

void OutputConfigurationStore::applyOrientationReading(OutputConfiguration &config, const QList<BackendOutput *> &outputs, AccelerometerOrientation orientation, bool isTabletMode)
{
    const auto output = std::find_if(outputs.begin(), outputs.end(), [&config](BackendOutput *output) {
        return output->isInternal() && config.changeSet(output)->enabled.value_or(output->isEnabled());
    });
    if (output == outputs.end()) {
        return;
    }
    // TODO move other outputs to matching positions
    const auto changeset = config.changeSet(*output);
    if (!isAutoRotateActive(outputs, isTabletMode)) {
        changeset->transform = changeset->manualTransform;
        return;
    }
    // NOTE that udev "corrects" orientation sensors to match the panel orientation,
    // the sensor values we get are already relative to the display, not the device.
    switch (orientation) {
    case AccelerometerOrientation::TopUp:
        changeset->transform = OutputTransform::Kind::Normal;
        return;
    case AccelerometerOrientation::TopDown:
        changeset->transform = OutputTransform::Kind::Rotate180;
        return;
    case AccelerometerOrientation::LeftUp:
        changeset->transform = OutputTransform::Kind::Rotate90;
        return;
    case AccelerometerOrientation::RightUp:
        changeset->transform = OutputTransform::Kind::Rotate270;
        return;
    case AccelerometerOrientation::FaceUp:
    case AccelerometerOrientation::FaceDown:
        return;
    case AccelerometerOrientation::Undefined:
        changeset->transform = changeset->manualTransform;
        return;
    }
}

static QSize calculatePixelSize(OutputChangeSet *change, BackendOutput *output)
{
    const QSize modeSize = change->currentMode.transform([output](const auto &modeline) {
        return output->viewSizeForMode(modeline);
    }).value_or(output->viewSize());
    const auto transform = change->transform.value_or(output->transform());
    return transform.map(modeSize);
}

static double mirrorScale(QSize srcPixelSize, double srcScale, QSize dstPixelSize)
{
    const double wScale = dstPixelSize.width() / double(srcPixelSize.width());
    const double hScale = dstPixelSize.height() / double(srcPixelSize.height());
    return std::min(wScale, hScale) * srcScale;
}

static QPoint calculateRenderOffset(QSize srcPixelSize, double srcScale, QSize dstResolution, double dstScale)
{
    // the output is mirroring another screen -> center and scale the viewport
    const QSize usedArea = (QSizeF(srcPixelSize) / srcScale * dstScale).toSize();
    const QSize offset = (dstResolution - usedArea) / 2;
    return QPoint(offset.width(), offset.height());
}

void OutputConfigurationStore::applyMirroring(OutputConfiguration &config, const QList<BackendOutput *> &outputs)
{
    const auto enabledOutputs = outputs | std::views::filter([&config](BackendOutput *output) {
        return config.changeSet(output)->enabled.value_or(output->isEnabled());
    }) | std::ranges::to<QList>();
    for (BackendOutput *output : enabledOutputs) {
        auto cfg = config.changeSet(output);
        const auto srcIt = std::ranges::find_if(enabledOutputs, [&cfg, &config, output](BackendOutput *other) {
            if (output == other) {
                return false;
            }
            const QString source = cfg->replicationSource.value_or(output->replicationSource());
            if (source.isEmpty()) {
                return false;
            }
            const QString uuid = config.changeSet(other)->uuid.value_or(other->uuid());
            return source == uuid;
        });
        if (srcIt == enabledOutputs.end()) {
            // not mirroring anything
            cfg->scale = cfg->scaleSetting.value_or(output->scaleSetting());
            cfg->deviceOffset = QPoint();
            continue;
        }
        // mirroring -> adjust scale and offset
        BackendOutput *source = *srcIt;
        const auto srcConfig = config.changeSet(source);
        const QSize srcPixelSize = calculatePixelSize(srcConfig.get(), source);
        const double srcScale = config.changeSet(source)->scaleSetting.value_or(source->scaleSetting());
        const QSize dstPixelSize = calculatePixelSize(cfg.get(), output);
        cfg->scale = mirrorScale(srcPixelSize, srcScale, dstPixelSize);
        cfg->deviceOffset = calculateRenderOffset(srcPixelSize, srcScale, dstPixelSize, *cfg->scale);
    }
}

std::optional<OutputConfigurationStore::SetupWithOutputs> OutputConfigurationStore::findSetup(const QList<BackendOutput *> &outputs, bool lidClosed)
{
    std::unordered_map<BackendOutput *, size_t> outputStates;
    for (BackendOutput *output : outputs) {
        if (auto opt = findOutputIndex(output, outputs)) {
            outputStates[output] = *opt;
        } else {
            return std::nullopt;
        }
    }
    const auto setup = std::find_if(m_setups.begin(), m_setups.end(), [lidClosed, &outputStates](const auto &setup) {
        if (setup.lidClosed != lidClosed || size_t(setup.outputs.size()) != outputStates.size()) {
            return false;
        }
        return std::all_of(outputStates.begin(), outputStates.end(), [&setup](const auto &outputIt) {
            return std::any_of(setup.outputs.begin(), setup.outputs.end(), [&outputIt](const auto &outputInfo) {
                return outputInfo.outputIndex == outputIt.second;
            });
        });
    });
    if (setup == m_setups.end()) {
        return std::nullopt;
    } else {
        return SetupWithOutputs{
            .setup = &*setup,
            .globalOutputIndices = outputStates,
        };
    }
}

std::optional<size_t> OutputConfigurationStore::findOutputIndex(BackendOutput *output, const QList<BackendOutput *> &allOutputs) const
{
    struct Properties
    {
        std::optional<QString> edidIdentifier;
        std::optional<QString> edidHash;
        std::optional<QString> mstPath;
        std::optional<QString> connectorName;
    };
    const auto filterBy = [this](const Properties &props) {
        std::vector<size_t> ret;
        for (ssize_t i = 0; i < m_outputs.size(); i++) {
            const auto &state = m_outputs[i];
            if (props.edidIdentifier.has_value() && state.edidIdentifier != *props.edidIdentifier) {
                continue;
            }
            if (props.edidHash.has_value() && state.edidHash != *props.edidHash) {
                continue;
            }
            if (props.mstPath.has_value() && state.mstPath != *props.mstPath) {
                continue;
            }
            if (props.connectorName.has_value() && state.connectorName != *props.connectorName) {
                continue;
            }
            ret.push_back(i);
        }
        return ret;
    };

    const bool edidIdUniqueAmongOutputs = !output->edid().identifier().isEmpty() && std::ranges::count_if(allOutputs, [output](BackendOutput *otherOutput) {
        return output->edid().identifier() == otherOutput->edid().identifier();
    }) == 1;
    const bool edidHashUniqueAmongOutputs = std::ranges::count_if(allOutputs, [output](BackendOutput *otherOutput) {
        return output->edid().hash() == otherOutput->edid().hash();
    }) == 1;
    const bool mstPathUniqueAmongOutputs = !output->mstPath().isEmpty() && std::ranges::count_if(allOutputs, [output](BackendOutput *other) {
        return output->edid().hash() == other->edid().hash()
            && output->mstPath() == other->mstPath();
    }) == 1;

    QString edidId = output->edid().identifier();
    auto matches = filterBy(Properties{
        .edidIdentifier = edidId,
        .edidHash = std::nullopt,
        .mstPath = std::nullopt,
        .connectorName = std::nullopt,
    });
    if (matches.size() == 1 && edidIdUniqueAmongOutputs) {
        // if have an EDID ID that's unique in both outputs and config,
        // that's enough information to match the output on its own
        return matches.front();
    } else if (matches.empty()) {
        // special case: if we failed to parse the EDID in the past,
        // we would have no EDID ID but a matching hash
        edidId = QString();
    }
    // either the EDID ID is not unique, or it's missing entirely
    if (edidHashUniqueAmongOutputs) {
        // -> narrow down the search with the EDID ID
        matches = filterBy(Properties{
            .edidIdentifier = edidId,
            .edidHash = output->edid().hash(),
            .mstPath = std::nullopt,
            .connectorName = std::nullopt,
        });
        if (matches.size() == 1) {
            return matches.front();
        } else if (matches.empty()) {
            return std::nullopt;
        }
    }
    if (mstPathUniqueAmongOutputs) {
        // -> narrow down the search with the MST PATH
        matches = filterBy(Properties{
            .edidIdentifier = edidId,
            .edidHash = output->edid().hash(),
            .mstPath = output->mstPath(),
            .connectorName = std::nullopt,
        });
        if (matches.size() == 1) {
            return matches.front();
        }
    }
    // narrow down the search with the connector name as well
    matches = filterBy(Properties{
        .edidIdentifier = edidId,
        .edidHash = output->edid().hash(),
        .mstPath = output->mstPath(),
        .connectorName = output->name(),
    });
    if (!matches.empty()) {
        // there should never multiple entries where all properties are the same
        // so it's safe to just return the first one
        return matches.front();
    } else {
        return std::nullopt;
    }
}

// The second step of an output's first colour profile, for a screen that declares no colours of its own: the profile
// the edition saved for that screen, a record of the hardware layer (utils/displayprofilerecords.h). With no record the
// changeset keeps KDE's own default, sRGB. A saved file that cannot be used, and a profile that needs the person to get
// it, are told through the problems engine; the screen keeps working on sRGB meanwhile.
static void applySavedDisplayProfile(BackendOutput *output, OutputChangeSet &changeset)
{
    const auto record = findDisplayProfileRecord(output);
    if (!record) {
        return;
    }
    qCDebug(KWIN_OUTPUT_CONFIG) << "Display profile record" << record->recordFile << record->id << "matches" << output->name();
    if (!record->iccPath || !QFile::exists(*record->iccPath)) {
        if (!record->offerCommand.isEmpty()) {
            setColourProfileOffer(output, record->offerCommand);
        } else {
            setColourProfileFailure(output, record->iccPath.value_or(QString()), ColourProfileFailure::Missing);
        }
        return;
    }
    auto profile = IccProfile::load(*record->iccPath);
    if (!profile) {
        qCWarning(KWIN_OUTPUT_CONFIG) << "The colour profile" << *record->iccPath << "saved for" << output->name() << "could not be read:" << profile.error();
        setColourProfileFailure(output, *record->iccPath, ColourProfileFailure::Unreadable);
        return;
    }
    changeset.colorProfileSource = BackendOutput::ColorProfileSource::ICC;
    changeset.iccProfilePath = *record->iccPath;
    changeset.iccProfile = std::shared_ptr<IccProfile>(std::move(*profile));
    setColourProfileFailure(output, *record->iccPath, std::nullopt);
    setColourProfileOffer(output, {});
}

void OutputConfigurationStore::storeConfig(const QList<BackendOutput *> &allOutputs, bool isLidClosed)
{
    // a colour profile the person now has (through an offer's command or by their own hand) ends the notices about it
    for (BackendOutput *output : allOutputs) {
        if (output->colorProfileSource() == BackendOutput::ColorProfileSource::ICC && output->iccProfile()) {
            setColourProfileOffer(output, {});
            setColourProfileFailure(output, QString(), std::nullopt);
        }
    }
    QList<BackendOutput *> relevantOutputs;
    std::copy_if(allOutputs.begin(), allOutputs.end(), std::back_inserter(relevantOutputs), [](BackendOutput *output) {
        return !output->isNonDesktop() && !output->isPlaceholder();
    });
    if (relevantOutputs.isEmpty()) {
        return;
    }
    registerOutputs(allOutputs);
    const auto opt = findSetup(relevantOutputs, isLidClosed);
    Setup *setup = nullptr;
    if (opt) {
        setup = opt->setup;
    } else {
        m_setups.push_back(Setup{});
        setup = &m_setups.back();
        setup->lidClosed = isLidClosed;
    }
    for (BackendOutput *output : relevantOutputs) {
        auto outputIndex = findOutputIndex(output, allOutputs);
        Q_ASSERT(outputIndex.has_value());
        auto outputIt = std::find_if(setup->outputs.begin(), setup->outputs.end(), [outputIndex](const auto &output) {
            return output.outputIndex == outputIndex;
        });
        if (outputIt == setup->outputs.end()) {
            setup->outputs.push_back(SetupState{});
            outputIt = setup->outputs.end() - 1;
        }
        const std::optional<QString> existingUuid = m_outputs[*outputIndex].uuid;

        OutputModeline modeline = output->desiredMode();
        if (modeline.isEmpty()) {
            modeline = output->currentMode()->modeline();
        }

        m_outputs[*outputIndex] = OutputState{
            .edidIdentifier = output->edid().identifier(),
            .connectorName = output->name(),
            .edidHash = output->edid().hash(),
            .mstPath = output->mstPath(),
            .mode = modeline,
            .scaleSetting = output->scaleSetting(),
            .transform = output->transform(),
            .manualTransform = output->manualTransform(),
            .overscan = output->overscan(),
            .rgbRange = output->rgbRange(),
            .vrrPolicy = output->vrrPolicy(),
            .highDynamicRange = output->highDynamicRange(),
            .referenceLuminance = output->referenceLuminance(),
            .wideColorGamut = output->wideColorGamut(),
            .autoRotation = output->autoRotationPolicy(),
            .iccProfilePath = output->iccProfilePath(),
            .hdrIccProfilePath = output->hdrIccProfilePath(),
            .colorProfileSource = output->colorProfileSource(),
            .hdrColorProfileSource = output->hdrColorProfileSource(),
            .maxPeakBrightnessOverride = output->maxPeakBrightnessOverride(),
            .maxAverageBrightnessOverride = output->maxAverageBrightnessOverride(),
            .minBrightnessOverride = output->minBrightnessOverride(),
            .sdrGamutWideness = output->sdrGamutWideness(),
            .brightness = output->brightnessSetting(),
            .allowSdrSoftwareBrightness = output->allowSdrSoftwareBrightness(),
            .colorPowerTradeoff = output->colorPowerTradeoff(),
            .uuid = existingUuid,
            .stereoPartner = output->stereoPartner(),
            .stereoPairMode = output->stereoPairMode(),
            .stereoPairRole = output->stereoPairRole(),
            .stereoPairReflection = output->stereoPairReflection(),
            .stereoSwapEyes = output->stereoSwapEyes(),
            .ized3dMode = output->ized3dMode(),
            .ized3dTransfer = output->ized3dTransfer(),
            .sideBySideFullTiming = output->sideBySideFullTiming(),
            .stereoDepthSource = output->stereoDepthSource(),
            .stereoViewingDistance = output->stereoViewingDistance(),
            .detectedDdcCi = output->detectedDdcCi(),
            .allowDdcCi = output->allowDdcCi(),
            .maxBitsPerColor = output->maxBitsPerColor(),
            .edrPolicy = output->edrPolicy(),
            .sharpness = output->sharpnessSetting(),
            .customModes = output->customModes(),
            .automaticBrightness = output->automaticBrightness(),
            .autoBrightnessCurve = output->autoBrightnessCurve(),
            .abmLevel = output->abmLevel(),
            .anaglyph = output->anaglyph(),
            .otherStereoFormats = output->otherStereoFormats(),
            .stereoGlasses = output->stereoGlasses(),
            .headsetView = output->isSplitEyeDisplay() ? std::make_optional(output->headsetView()) : std::nullopt,
            .automaticMode = output->capabilities().testFlag(BackendOutput::Capability::AutomaticMode) ? std::make_optional(output->automaticMode()) : std::nullopt,
            .transmissionSize = output->capabilities().testFlag(BackendOutput::Capability::TransmissionSize) ? std::make_optional(output->transmissionSize()) : std::nullopt,
            .colorIntensity = output->colorIntensity(),
        };
        *outputIt = SetupState{
            .outputIndex = *outputIndex,
            .position = output->position(),
            .enabled = output->isEnabled(),
            .priority = int(output->priority()),
            .replicationSource = output->replicationSource(),
        };
    }
    save();
}

// Row 1034: what a split-eye panel's saved state gives back: automatic mode (on unless the person chose a mode, which
// is restored when the panel still has it) and the transmission size the person chose
static void restoreSplitEyePanel(BackendOutput *output, std::optional<OutputModeline> &mode, std::optional<bool> savedAutomatic, const std::optional<OutputModeline> &savedMode,
                                 std::optional<QSize> savedTransmission, OutputChangeSet &changes)
{
    if (output->capabilities().testFlag(BackendOutput::Capability::AutomaticMode)) {
        // the saved mode by its size, refresh and kind (split-eye or plain); whether it was marked preferred is not kept
        std::shared_ptr<OutputMode> chosen;
        if (savedMode) {
            const auto kind = savedMode->flags() & ~OutputModeline::Flags(OutputModeline::Flag::Preferred);
            const auto modes = output->modes();
            const auto it = std::ranges::find_if(modes, [&](const std::shared_ptr<OutputMode> &candidate) {
                return !candidate->isRemoved() && candidate->size() == savedMode->size() && candidate->refreshRate() == savedMode->refreshRate()
                    && (candidate->flags() & ~OutputModeline::Flags(OutputModeline::Flag::Preferred)) == kind;
            });
            if (it != modes.end()) {
                chosen = *it;
            }
        }
        const bool automatic = savedAutomatic.value_or(true) || !chosen;
        if (!automatic) {
            mode = chosen->modeline();
            changes.currentMode = chosen->modeline();
            changes.desiredMode = chosen->modeline();
        }
        changes.automaticMode = automatic;
    }
    if (output->capabilities().testFlag(BackendOutput::Capability::TransmissionSize)) {
        QSize size = savedTransmission.value_or(QSize());
        if (size.width() < 0 || size.height() < 0 || (size.width() == 0) != (size.height() == 0) || size.width() % 2) {
            size = QSize();
        }
        changes.transmissionSize = size.isEmpty() ? QSize() : size;
    }
}

OutputConfiguration OutputConfigurationStore::setupToConfig(Setup *setup, const std::unordered_map<BackendOutput *, size_t> &outputMap) const
{
    OutputConfiguration ret;
    QList<std::pair<BackendOutput *, size_t>> priorities;
    for (const auto &[output, outputIndex] : outputMap) {
        OutputState state = m_outputs[outputIndex];
        state.mode = restoreScanType(output, state.mode, state.modeScanTypeKnown, state.anaglyph.value_or(false), state.otherStereoFormats.value_or(false), state.customModes);
        const auto &setupState = *std::find_if(setup->outputs.begin(), setup->outputs.end(), [outputIndex = outputIndex](const auto &state) {
            return state.outputIndex == outputIndex;
        });

        std::optional<OutputModeline> effectiveMode = output->initialVirtualMode();
        // a network screen arrives in 2D at the device's mode; the 3D format the person chose for that device
        // comes back when it is a twin of that mode
        if (output->offersNetworkFormats() && state.mode && canRestoreVirtualMode(output, *state.mode, state.anaglyph.value_or(false), state.otherStereoFormats.value_or(false), state.customModes)) {
            effectiveMode = state.mode;
        } else if (!effectiveMode && state.mode && canRestoreVirtualMode(output, *state.mode, state.anaglyph.value_or(false), state.otherStereoFormats.value_or(false), state.customModes)) {
            effectiveMode = state.mode;
        } else if (!effectiveMode && state.mode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the state.customModes list.
            if (state.mode->flags() & OutputModeline::Flag::Custom) {
                if (state.customModes) {
                    if (state.mode->match(*state.customModes)) {
                        effectiveMode = state.mode;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (!(state.mode->flags() & OutputModeline::Flag::VirtualStereo) && state.mode->match(availableModes)) {
                    effectiveMode = state.mode;
                }

                // This is fallback for output configs prior to 6.6.5, which didn't have flags.
                if (!effectiveMode) {
                    for (const auto &mode : availableModes) {
                        if (mode->isRemoved() || isStereo3D(mode->flags())
                            || mode->flags().testFlag(OutputModeline::Flag::Interlaced) != state.mode->flags().testFlag(OutputModeline::Flag::Interlaced)) {
                            continue;
                        }
                        if (state.mode->size() == mode->size() && state.mode->refreshRate() == mode->refreshRate()) {
                            effectiveMode = mode->modeline();
                            break;
                        }
                    }
                }
            }
        }
        const bool stereoGlasses = state.stereoGlasses.value_or(isStereoGlasses(output->edid()));
        bool glassesTwinChosen = false;
        if (!effectiveMode) {
            effectiveMode = chooseMode(output)->modeline();
            if (const auto twin = stereoGlasses ? glassesTwin(*effectiveMode) : std::nullopt) {
                effectiveMode = twin;
                glassesTwinChosen = true;
            }
            qCDebug(KWIN_OUTPUT_CONFIG, "Chose new mode for output %s: %s%s",
                    qPrintable(state.edidIdentifier), qPrintable(effectiveMode->name()),
                    glassesTwinChosen ? " side by side (full), for glasses" : "");
        }

        *ret.changeSet(output) = OutputChangeSet{
            .currentMode = effectiveMode,
            .desiredMode = output->offersNetworkFormats() ? effectiveMode : (output->initialVirtualMode().has_value() ? output->initialVirtualMode() : state.mode),
            .enabled = output->initialVirtualMode() ? true : setupState.enabled,
            .pos = setupState.position,
            .scale = state.scaleSetting,
            .scaleSetting = state.scaleSetting,
            .transform = state.transform,
            .manualTransform = state.manualTransform,
            .overscan = state.overscan,
            .rgbRange = state.rgbRange,
            .vrrPolicy = state.vrrPolicy,
            .highDynamicRange = state.highDynamicRange,
            .referenceLuminance = state.referenceLuminance,
            .wideColorGamut = state.wideColorGamut,
            .autoRotationPolicy = state.autoRotation,
            .iccProfilePath = state.iccProfilePath,
            .iccProfile = state.iccProfilePath ? IccProfile::load(*state.iccProfilePath).value_or(nullptr) : nullptr,
            .hdrIccProfilePath = state.hdrIccProfilePath,
            .hdrIccProfile = state.hdrIccProfilePath ? IccProfile::load(*state.hdrIccProfilePath).value_or(nullptr) : nullptr,
            .maxPeakBrightnessOverride = state.maxPeakBrightnessOverride,
            .maxAverageBrightnessOverride = state.maxAverageBrightnessOverride,
            .minBrightnessOverride = state.minBrightnessOverride,
            .sdrGamutWideness = state.sdrGamutWideness,
            .colorProfileSource = state.colorProfileSource,
            .hdrColorProfileSource = state.hdrColorProfileSource,
            .brightness = state.brightness,
            .allowSdrSoftwareBrightness = state.allowSdrSoftwareBrightness,
            .colorPowerTradeoff = state.colorPowerTradeoff,
            .uuid = state.uuid,
            .replicationSource = setupState.replicationSource,
            .stereoPartner = state.stereoPartner,
            .stereoPairMode = state.stereoPairMode,
            .stereoPairRole = state.stereoPairRole,
            .stereoPairReflection = state.stereoPairReflection,
            .stereoSwapEyes = state.stereoSwapEyes,
            .ized3dMode = state.ized3dMode,
            .ized3dTransfer = state.ized3dTransfer,
            .sideBySideFullTiming = state.sideBySideFullTiming,
            .stereoDepthSource = state.stereoDepthSource,
            .stereoViewingDistance = state.stereoViewingDistance,
            .detectedDdcCi = state.detectedDdcCi,
            .allowDdcCi = state.allowDdcCi,
            .maxBitsPerColor = state.maxBitsPerColor,
            .edrPolicy = state.edrPolicy,
            .sharpness = state.sharpness,
            .priority = setupState.priority,
            .customModes = state.customModes,
            .automaticBrightness = state.automaticBrightness,
            .autoBrightnessCurve = state.autoBrightnessCurve,
            .abmLevel = state.abmLevel,
            .anaglyph = state.anaglyph,
            .otherStereoFormats = output->initialVirtualMode() && !output->offersNetworkFormats() ? output->isSplitEyeDisplay() : (glassesTwinChosen ? std::optional<bool>(true) : state.otherStereoFormats),
            .stereoGlasses = stereoGlasses,
            .headsetView = state.headsetView,
            .colorIntensity = state.colorIntensity.value_or(1.0),
        };
        restoreSplitEyePanel(output, effectiveMode, state.automaticMode, state.mode, state.transmissionSize, *ret.changeSet(output));
    }
    return ret;
}

std::optional<OutputConfiguration> OutputConfigurationStore::generateLidClosedConfig(const QList<BackendOutput *> &outputs)
{
    const auto internalIt = std::find_if(outputs.begin(), outputs.end(), [](BackendOutput *output) {
        return output->isInternal();
    });
    if (internalIt == outputs.end()) {
        return std::nullopt;
    }
    const auto setup = findSetup(outputs, false);
    auto config = setup ? setupToConfig(setup->setup, setup->globalOutputIndices) : generateConfig(outputs, false);
    config.changeSet(*internalIt)->dpmsMode = BackendOutput::DpmsMode::Off;
    return config;
}

std::optional<OutputConfigurationStore::SetupWithOutputs> OutputConfigurationStore::findPartialSetup(const QList<BackendOutput *> &outputs, bool lidClosed)
{
    std::unordered_map<BackendOutput *, size_t> outputStates;
    for (BackendOutput *output : outputs) {
        if (auto index = findOutputIndex(output, outputs)) {
            outputStates[output] = *index;
        }
    }
    const auto matchCount = [lidClosed, &outputStates](const Setup &setup) -> size_t {
        if (setup.lidClosed != lidClosed) {
            return 0;
        }
        // Skip the setup if it contains outputs that aren't currently connected
        const bool otherOutputs = std::ranges::any_of(setup.outputs, [&](const SetupState &state) {
            return std::ranges::none_of(outputStates, [&state](const auto &outputIt) {
                return outputIt.second == state.outputIndex;
            });
        });
        if (otherOutputs) {
            return 0;
        }
        // now just count how many outputs are relevant
        return std::ranges::count_if(outputStates, [&setup](const auto &outputIt) {
            return std::ranges::any_of(setup.outputs, [&outputIt](const auto &outputInfo) {
                return outputInfo.outputIndex == outputIt.second;
            });
        });
    };
    const auto bestSetup = std::ranges::max_element(m_setups, [&](const auto &left, const auto &right) {
        return matchCount(left) < matchCount(right);
    });
    if (bestSetup == m_setups.end() || matchCount(*bestSetup) == 0) {
        return std::nullopt;
    } else {
        return SetupWithOutputs{
            .setup = &*bestSetup,
            .globalOutputIndices = outputStates,
        };
    }
}

OutputConfiguration OutputConfigurationStore::generateConfig(const QList<BackendOutput *> &outputs, bool isLidClosed)
{
    qCDebug(KWIN_OUTPUT_CONFIG, "Generating new config for %lld outputs", outputs.size());
    if (isLidClosed) {
        if (const auto closedConfig = generateLidClosedConfig(outputs)) {
            return *closedConfig;
        }
    }
    const auto closestSetup = findPartialSetup(outputs, isLidClosed);
    const auto kscreenConfig = KScreenIntegration::readOutputConfig(outputs, isLidClosed);
    OutputConfiguration ret;
    QPoint rightMostPosition(0, 0);
    int priority = 0;

    QList<BackendOutput *> sortedOutputs = outputs;
    if (closestSetup.has_value()) {
        // place outputs we already have settings for first
        std::ranges::partition(sortedOutputs, [&closestSetup](BackendOutput *output) {
            return closestSetup->globalOutputIndices.contains(output);
        });
    }
    for (BackendOutput *output : sortedOutputs) {
        const auto kscreenChangeSetPtr = kscreenConfig ? kscreenConfig->constChangeSet(output) : nullptr;
        const auto kscreenChangeSet = kscreenChangeSetPtr ? *kscreenChangeSetPtr : OutputChangeSet{};

        std::optional<SetupState> setupState;
        if (closestSetup.has_value()) {
            const auto indexIt = closestSetup->globalOutputIndices.find(output);
            if (indexIt != closestSetup->globalOutputIndices.end()) {
                const auto &[output, index] = *indexIt;
                for (const SetupState &state : closestSetup->setup->outputs) {
                    if (state.outputIndex == index) {
                        setupState = state;
                        break;
                    }
                }
            }
        }

        const auto outputIndex = findOutputIndex(output, outputs);
        const bool enable = kscreenChangeSet.enabled.value_or(!isLidClosed || !output->isInternal() || outputs.size() == 1);
        OutputState existingData = outputIndex ? m_outputs[*outputIndex] : OutputState{};
        existingData.mode = restoreScanType(output, existingData.mode, existingData.modeScanTypeKnown, existingData.anaglyph.value_or(false), existingData.otherStereoFormats.value_or(false), existingData.customModes);

        std::optional<OutputModeline> modeline = output->initialVirtualMode();
        if (output->offersNetworkFormats() && existingData.mode && canRestoreVirtualMode(output, *existingData.mode, existingData.anaglyph.value_or(false), existingData.otherStereoFormats.value_or(false), existingData.customModes)) {
            modeline = existingData.mode;
        } else if (!modeline && existingData.mode && canRestoreVirtualMode(output, *existingData.mode, existingData.anaglyph.value_or(false), existingData.otherStereoFormats.value_or(false), existingData.customModes)) {
            modeline = existingData.mode;
        } else if (!modeline && existingData.mode) {
            // Note that a custom mode can potentially have a matching object in the output->modes()
            // list but no matching entry in the state.customModes list.
            if (existingData.mode->flags() & OutputModeline::Flag::Custom) {
                if (existingData.customModes) {
                    if (existingData.mode->match(*existingData.customModes)) {
                        modeline = existingData.mode;
                    }
                }
            } else {
                const auto availableModes = output->modes();
                if (!(existingData.mode->flags() & OutputModeline::Flag::VirtualStereo) && existingData.mode->match(availableModes)) {
                    modeline = existingData.mode;
                }

                // This is fallback for output configs prior to 6.6.5, which didn't have flags.
                if (!modeline) {
                    for (const auto &mode : availableModes) {
                        if (mode->isRemoved() || isStereo3D(mode->flags())
                            || mode->flags().testFlag(OutputModeline::Flag::Interlaced) != existingData.mode->flags().testFlag(OutputModeline::Flag::Interlaced)) {
                            continue;
                        }
                        if (existingData.mode->size() == mode->size() && existingData.mode->refreshRate() == mode->refreshRate()) {
                            modeline = mode->modeline();
                            break;
                        }
                    }
                }
            }
        }
        if (!modeline) {
            if (kscreenChangeSet.currentMode) {
                if (kscreenChangeSet.currentMode->match(output->modes())) {
                    modeline = kscreenChangeSet.currentMode;
                }
            }
        }
        const bool stereoGlasses = existingData.stereoGlasses.value_or(isStereoGlasses(output->edid()));
        bool glassesTwinChosen = false;
        if (!modeline) {
            modeline = chooseMode(output)->modeline();
            if (const auto twin = stereoGlasses ? glassesTwin(*modeline) : std::nullopt) {
                modeline = twin;
                glassesTwinChosen = true;
            }
        }

        const auto changeset = ret.changeSet(output);
        *changeset = {
            .currentMode = modeline,
            .desiredMode = modeline,
            .enabled = output->initialVirtualMode() ? true : (setupState ? setupState->enabled : enable),
            .pos = setupState ? setupState->position : rightMostPosition,
            // kscreen scale is unreliable because it gets overwritten with the value 1 on Xorg,
            // and we don't know if it's from Xorg or the 5.27 Wayland session... so just ignore it
            .scaleSetting = existingData.scaleSetting.value_or(output->initialVirtualMode() ? output->scale() : chooseScale(output, modeline->size())),
            .transform = existingData.transform.value_or(kscreenChangeSet.transform.value_or(output->panelOrientation())),
            .manualTransform = existingData.manualTransform.value_or(kscreenChangeSet.transform.value_or(output->panelOrientation())),
            .overscan = existingData.overscan.value_or(kscreenChangeSet.overscan.value_or(0)),
            .rgbRange = existingData.rgbRange.value_or(kscreenChangeSet.rgbRange.value_or(BackendOutput::RgbRange::Automatic)),
            .vrrPolicy = existingData.vrrPolicy.value_or(kscreenChangeSet.vrrPolicy.value_or(VrrPolicy::Never)),
            .highDynamicRange = existingData.highDynamicRange.value_or(false),
            .referenceLuminance = existingData.referenceLuminance.value_or(std::clamp(output->maxAverageBrightnessOverride().value_or(output->advertisedMaxAverageBrightness().value_or(200)), 200.0, 500.0)),
            .wideColorGamut = existingData.wideColorGamut.value_or(false),
            .autoRotationPolicy = existingData.autoRotation.value_or(BackendOutput::AutoRotationPolicy::InTabletMode),
            .colorProfileSource = existingData.colorProfileSource.value_or(BackendOutput::ColorProfileSource::sRGB),
            .hdrColorProfileSource = existingData.hdrColorProfileSource.value_or(BackendOutput::ColorProfileSource::EDID),
            .brightness = existingData.brightness.value_or(1.0),
            .allowSdrSoftwareBrightness = existingData.allowSdrSoftwareBrightness.value_or(output->brightnessDevice() == nullptr),
            .colorPowerTradeoff = existingData.colorPowerTradeoff.value_or(BackendOutput::ColorPowerTradeoff::PreferAccuracy),
            .uuid = existingData.uuid,
            .stereoSwapEyes = existingData.stereoSwapEyes.value_or(false),
            .ized3dMode = existingData.ized3dMode.value_or(Ized3dMode::CF),
            .ized3dTransfer = existingData.ized3dTransfer.value_or(Ized3dTransfer::Linear),
            .sideBySideFullTiming = existingData.sideBySideFullTiming.value_or(SideBySideFullTiming::WholeLineDoubled),
            .stereoDepthSource = existingData.stereoDepthSource.value_or(StereoDepthSource::DesktopAndContent),
            .stereoViewingDistance = existingData.stereoViewingDistance.value_or(0),
            .detectedDdcCi = existingData.detectedDdcCi.value_or(false),
            .allowDdcCi = existingData.allowDdcCi.value_or(!output->isDdcCiKnownBroken()),
            .maxBitsPerColor = existingData.maxBitsPerColor,
            .edrPolicy = existingData.edrPolicy.value_or(BackendOutput::EdrPolicy::Always),
            .sharpness = existingData.sharpness.value_or(0),
            .priority = setupState ? setupState->priority : priority,
            .customModes = existingData.customModes,
            .automaticBrightness = existingData.automaticBrightness.value_or(false),
            // TODO generate a more fitting brightness map per screen?
            .autoBrightnessCurve = existingData.autoBrightnessCurve,
            .abmLevel = existingData.abmLevel.value_or(0),
            .anaglyph = existingData.anaglyph.value_or(false),
            .otherStereoFormats = output->initialVirtualMode() && !output->offersNetworkFormats() ? output->isSplitEyeDisplay() : (glassesTwinChosen || existingData.otherStereoFormats.value_or(output->otherStereoFormats())),
            .stereoGlasses = stereoGlasses,
            .colorIntensity = existingData.colorIntensity.value_or(1.0),
        };
        restoreSplitEyePanel(output, modeline, existingData.automaticMode, existingData.mode, existingData.transmissionSize, *changeset);
        // An output that has no colour profile source of its own yet starts on the colours its EDID declares, when they
        // are real colours (the base block's chromaticity, not the default colorimetry KWin puts in their place); a
        // source the person or an earlier generation saved is kept.
        if (!existingData.colorProfileSource && (output->capabilities() & BackendOutput::Capability::BuiltInColorProfile) && output->edid().hasDeclaredColorimetry()) {
            changeset->colorProfileSource = BackendOutput::ColorProfileSource::EDID;
        } else if (!existingData.colorProfileSource) {
            applySavedDisplayProfile(output, *changeset);
        }
        if (setupState) {
            priority = std::max(setupState->priority + 1, priority);
        } else {
            priority++;
        }
        if (*changeset->enabled) {
            const auto modeSize = changeset->transform->map(output->viewSizeForMode(*modeline));
            const QPoint topRight = QPoint(std::ceil(changeset->pos->x() + modeSize.width() / *changeset->scaleSetting), changeset->pos->y());
            if (topRight.x() > rightMostPosition.x() || (topRight.x() == rightMostPosition.x() && topRight.y() < rightMostPosition.y())) {
                rightMostPosition = topRight;
            }
        }
    }
    return ret;
}

std::shared_ptr<OutputMode> OutputConfigurationStore::chooseMode(BackendOutput *output) const
{
    if (const auto requested = output->initialVirtualMode()) {
        if (const auto mode = requested->match(output->modes())) {
            return mode;
        }
    }
    const auto findBiggestFastest = [](const auto &left, const auto &right) {
        const uint64_t leftPixels = left->size().width() * left->size().height();
        const uint64_t rightPixels = right->size().width() * right->size().height();
        if (leftPixels == rightPixels) {
            return left->refreshRate() < right->refreshRate();
        } else {
            return leftPixels < rightPixels;
        }
    };

    const auto modes = output->modes();
    auto notPotentiallyBroken = modes | std::ranges::views::filter([](const auto &mode) {
        // generated modes aren't guaranteed to work, so don't choose one as the default;
        // a 3D mode is only ever the user's choice
        return !mode->isRemoved() && !(mode->flags() & OutputModeline::Flag::Generated) && !isStereo3D(mode->flags());
    });
    if (notPotentiallyBroken.empty()) {
        // there's nothing more we can do
        return *std::ranges::max_element(modes, findBiggestFastest);
    }

    // try to figure out the native resolution; the biggest preferred mode usually has that
    auto preferredOnly = notPotentiallyBroken | std::ranges::views::filter([](const auto &mode) {
        return (mode->flags() & OutputModeline::Flag::Preferred);
    });
    const auto nativeSize = std::ranges::max_element(preferredOnly, findBiggestFastest);

    auto is32by9 = [](const auto &mode) {
        const double aspectRatio = mode->size().width() / double(mode->size().height());
        return aspectRatio > 31 / 9.0 && aspectRatio < 33 / 9.0;
    };

    if (nativeSize == preferredOnly.end() || is32by9(*nativeSize)) {
        // 32:9 displays often advertise a lower resolution mode as preferred, special case them
        auto only32by9 = notPotentiallyBroken | std::ranges::views::filter(is32by9);
        const auto best32By9 = std::ranges::max_element(only32by9, findBiggestFastest);
        if (best32By9 != only32by9.end()) {
            return *best32By9;
        }
    }

    // Non-default modes have a decent chance of not working on VGA,
    // so avoid doing anything out of the ordinary there
    const bool isVGA = output->name().contains("VGA");
    if (!isVGA && (nativeSize != preferredOnly.end() || output->edid().likelyNativeResolution())) {
        const auto size = nativeSize != preferredOnly.end() ? (*nativeSize)->size() : *output->edid().likelyNativeResolution();
        auto correctSize = notPotentiallyBroken | std::ranges::views::filter([size](const auto &mode) {
            return mode->size() == size;
        });
        // some high refresh rate displays advertise a 60Hz mode as preferred for compatibility reasons
        // ignore that and choose the highest possible refresh rate by default instead
        const auto highestRefresh = std::ranges::max_element(correctSize, [](const auto &n, const auto &nPlus1) {
            return n->refreshRate() < nPlus1->refreshRate();
        });
        // if the preferred mode size has a refresh rate that's too low for PCs,
        // allow falling back to a mode with lower resolution and a more usable refresh rate
        if (highestRefresh != correctSize.end() && (*highestRefresh)->refreshRate() >= 50000) {
            return *highestRefresh;
        }
    }

    // even if a higher resolution mode is available, try to pick a more usable refresh rate
    auto usableRefreshRates = notPotentiallyBroken | std::ranges::views::filter([](const auto &mode) {
        return mode->refreshRate() >= 50000;
    });
    const auto usable = std::ranges::max_element(usableRefreshRates, findBiggestFastest);
    if (usable != usableRefreshRates.end()) {
        return *usable;
    } else {
        return *std::ranges::max_element(notPotentiallyBroken, findBiggestFastest);
    }
}

double OutputConfigurationStore::chooseScale(BackendOutput *output, const QSize &modeSize) const
{
    if (output->physicalSize().height() < 3 || output->physicalSize().width() < 3) {
        // A screen less than 3mm wide or tall doesn't make any sense; these are
        // all caused by the screen mis-reporting its size.
        return 1.0;
    }

    // The eye's ability to perceive detail diminishes with distance, so objects
    // that are closer can be smaller and their details remain equally
    // distinguishable. As a result, each device type has its own ideal physical
    // size of items on its screen based on how close the user's eyes are
    // expected to be from it on average, and its target DPI value needs to be
    // changed accordingly.
    //
    // The minSize specifies the minimum amount of logical pixels that must be available
    // after applying the chosen scale factor.
    double targetDpi;
    double minSize;
    if (output->isInternal()) {
        const bool hasLaptopLid = std::ranges::any_of(input()->devices(), [](const auto &device) {
            return device->isLidSwitch();
        });
        if (hasLaptopLid) {
            // laptop screens: usually closer to the face than desktop monitors
            targetDpi = 125;
            minSize = 800;
        } else if (std::min(output->physicalSize().width(), output->physicalSize().height()) > 90) {
            // tablets and handhelds: closer than laptops, but need a larger minimum size than phones
            targetDpi = 130;
            minSize = 720;
        } else {
            // phone screens: even closer than laptops
            targetDpi = 150;
            minSize = 360;
        }
    } else {
        // NOTE that height is checked instead of diagonal size to avoid
        // applying the TV heuristic to ultrawide monitors
        if (output->physicalSize().height() > 500) {
            // This is a pretty big screen, most likely a TV.
            // As you generally sit much further away from TVs than desktop monitors,
            // user elements on it should also be much larger as well.
            // The specific value results in a scale of 200% for 77" 4k TVs.
            targetDpi = 30.5;
        } else {
            // "normal" 1x scale desktop monitor dpi
            targetDpi = 96;
        }
        minSize = 800;
    }

    const double dpiX = modeSize.width() / (output->physicalSize().width() / 25.4);
    const double maxScaleX = std::clamp(modeSize.width() / minSize, 1.0, 3.0);
    const double scaleX = std::clamp(dpiX / targetDpi, 1.0, maxScaleX);

    const double dpiY = modeSize.height() / (output->physicalSize().height() / 25.4);
    const double maxScaleY = std::clamp(modeSize.height() / minSize, 1.0, 3.0);
    const double scaleY = std::clamp(dpiY / targetDpi, 1.0, maxScaleY);

    double scale = std::min(scaleX, scaleY);
    const double steps = 5;
    scale = std::round(100.0 * scale / steps) * steps / 100.0;

    // Low-but-not-1 scale factors look like a blurry mess; 1x is better here
    if (scale < 1.20) {
        scale = 1.0;
    } else {
        // Integer scaling has several advantages,
        // prefer using 2x over ever so slightly fractional 1.95 or 2.05.
        const int integerScale = std::round(scale);
        if (std::abs(integerScale - scale) < 0.06) {
            scale = integerScale;
        }
    }

    // A built-in panel of full HD or more that is at least as dense as a 14 inch full HD
    // one (150 dpi is full HD at 14.7 inches) is hard to read at 100 %, and a person who
    // cannot read the screen cannot reach the setting that changes it: never below 125 %.
    const bool fullHdOrMore = std::max(modeSize.width(), modeSize.height()) >= 1920 && std::min(modeSize.width(), modeSize.height()) >= 1080;
    if (output->isInternal() && fullHdOrMore && std::min(dpiX, dpiY) >= 150) {
        scale = std::max(scale, 1.25);
    }

    return scale;
}

void OutputConfigurationStore::registerOutputs(const QList<BackendOutput *> &outputs)
{
    for (BackendOutput *output : outputs) {
        if (output->isNonDesktop() || output->isPlaceholder()) {
            continue;
        }
        auto index = findOutputIndex(output, outputs);
        if (!index) {
            index = m_outputs.size();
            m_outputs.push_back(OutputState{});
        }
        auto &state = m_outputs[*index];
        state.edidIdentifier = output->edid().identifier();
        state.connectorName = output->name();
        state.edidHash = output->edid().hash();
        state.mstPath = output->mstPath();
        if (!state.uuid.has_value()) {
            state.uuid = QUuid::createUuid().toString(QUuid::StringFormat::WithoutBraces);
        }
    }
}

static std::optional<BackendOutput::ColorProfileSource> stringToProfileSource(const QString &str)
{
    if (str == "sRGB") {
        return BackendOutput::ColorProfileSource::sRGB;
    } else if (str == "ICC") {
        return BackendOutput::ColorProfileSource::ICC;
    } else if (str == "EDID") {
        return BackendOutput::ColorProfileSource::EDID;
    } else {
        return std::nullopt;
    }
}

static QString profileSourceToString(BackendOutput::ColorProfileSource source)
{
    switch (source) {
    case BackendOutput::ColorProfileSource::sRGB:
        return QStringLiteral("sRGB");
    case BackendOutput::ColorProfileSource::ICC:
        return QStringLiteral("ICC");
    case BackendOutput::ColorProfileSource::EDID:
        return QStringLiteral("EDID");
    }
    Q_UNREACHABLE();
}

static std::optional<StereoPairMode> stereoPairModeFromString(const QString &str)
{
    if (str == "DualProjection") {
        return StereoPairMode::DualProjection;
    } else if (str == "MirrorRig") {
        return StereoPairMode::MirrorRig;
    } else if (str == "Ized3d") {
        return StereoPairMode::Ized3d;
    }
    return std::nullopt;
}

static QString stereoPairModeToString(StereoPairMode mode)
{
    switch (mode) {
    case StereoPairMode::None:
        return {};
    case StereoPairMode::DualProjection:
        return QStringLiteral("DualProjection");
    case StereoPairMode::MirrorRig:
        return QStringLiteral("MirrorRig");
    case StereoPairMode::Ized3d:
        return QStringLiteral("Ized3d");
    }
    Q_UNREACHABLE();
}

static std::optional<StereoPairRole> stereoPairRoleFromString(const QString &str)
{
    if (str == "Left") {
        return StereoPairRole::Left;
    } else if (str == "Right") {
        return StereoPairRole::Right;
    } else if (str == "Back") {
        return StereoPairRole::Back;
    } else if (str == "Front") {
        return StereoPairRole::Front;
    }
    return std::nullopt;
}

static QString stereoPairRoleToString(StereoPairRole role)
{
    switch (role) {
    case StereoPairRole::Left:
        return QStringLiteral("Left");
    case StereoPairRole::Right:
        return QStringLiteral("Right");
    case StereoPairRole::Back:
        return QStringLiteral("Back");
    case StereoPairRole::Front:
        return QStringLiteral("Front");
    }
    Q_UNREACHABLE();
}

static std::optional<StereoPairReflection> stereoPairReflectionFromString(const QString &str)
{
    if (str == "None") {
        return StereoPairReflection::None;
    } else if (str == "Horizontal") {
        return StereoPairReflection::Horizontal;
    } else if (str == "Vertical") {
        return StereoPairReflection::Vertical;
    }
    return std::nullopt;
}

static QString stereoPairReflectionToString(StereoPairReflection reflection)
{
    switch (reflection) {
    case StereoPairReflection::None:
        return QStringLiteral("None");
    case StereoPairReflection::Horizontal:
        return QStringLiteral("Horizontal");
    case StereoPairReflection::Vertical:
        return QStringLiteral("Vertical");
    }
    Q_UNREACHABLE();
}

void OutputConfigurationStore::load()
{
    const QString jsonPath = QStandardPaths::locate(QStandardPaths::ConfigLocation, QStringLiteral("kwinoutputconfig.json"));
    if (jsonPath.isEmpty()) {
        return;
    }

    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        qCWarning(KWIN_OUTPUT_CONFIG) << "Could not open file" << jsonPath;
        return;
    }
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &error);
    if (error.error != QJsonParseError::NoError) {
        qCWarning(KWIN_OUTPUT_CONFIG) << "Failed to parse" << jsonPath << error.errorString();
        return;
    }
    const auto array = doc.array();
    std::vector<QJsonObject> objects;
    std::transform(array.begin(), array.end(), std::back_inserter(objects), [](const auto &json) {
        return json.toObject();
    });
    const auto outputsIt = std::find_if(objects.begin(), objects.end(), [](const auto &obj) {
        return obj["name"].toString() == "outputs" && obj["data"].isArray();
    });
    const auto setupsIt = std::find_if(objects.begin(), objects.end(), [](const auto &obj) {
        return obj["name"].toString() == "setups" && obj["data"].isArray();
    });
    if (outputsIt == objects.end() || setupsIt == objects.end()) {
        return;
    }
    const auto outputs = (*outputsIt)["data"].toArray();

    std::vector<std::optional<OutputState>> outputDatas;
    for (const auto &output : outputs) {
        const auto data = output.toObject();
        OutputState state;
        bool hasIdentifier = false;
        if (const auto it = data.find("edidIdentifier"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.edidIdentifier = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("edidHash"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.edidHash = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("connectorName"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.connectorName = str;
                hasIdentifier = true;
            }
        }
        if (const auto it = data.find("mstPath"); it != data.end()) {
            if (const auto str = it->toString(); !str.isEmpty()) {
                state.mstPath = str;
                hasIdentifier = true;
            }
        }
        if (!hasIdentifier) {
            // without an identifier the settings are useless
            // we still have to push something into the list so that the indices stay correct
            outputDatas.push_back(std::nullopt);
            qCWarning(KWIN_OUTPUT_CONFIG, "BackendOutput in config is missing identifiers");
            continue;
        }
        const bool hasDuplicate = std::any_of(outputDatas.begin(), outputDatas.end(), [&state](const auto &data) {
            return data
                && data->edidIdentifier == state.edidIdentifier
                && data->edidHash == state.edidHash
                && data->mstPath == state.mstPath
                && data->connectorName == state.connectorName;
        });
        if (hasDuplicate) {
            qCWarning(KWIN_OUTPUT_CONFIG) << "Duplicate output found in config for edidIdentifier:" << state.edidIdentifier << "; connectorName:" << state.connectorName << "; mstPath:" << state.mstPath;
            outputDatas.push_back(std::nullopt);
            continue;
        }
        if (const auto it = data.find("mode"); it != data.end()) {
            const auto obj = it->toObject();
            const int width = obj["width"].toInt(0);
            const int height = obj["height"].toInt(0);
            const int refreshRate = obj["refreshRate"].toInt(0);
            const auto flags = OutputModeline::Flags(obj["flags"].toInt(0));
            if (width > 0 && height > 0 && refreshRate > 0) {
                state.mode = OutputModeline(QSize(width, height), refreshRate, flags);
                state.modeScanTypeKnown = obj["interlaced"].isBool() || flags.testFlag(OutputModeline::Flag::Interlaced);
                qCDebug(KWIN_OUTPUT_CONFIG, "Read mode %s for output %s", qPrintable(state.mode->name()), qPrintable(state.edidIdentifier));
            }
        }
        if (const auto it = data.find("scale"); it != data.end()) {
            const double scale = it->toDouble(0);
            if (scale > 0 && scale <= 5) {
                state.scaleSetting = scale;
            }
        }
        if (const auto it = data.find("transform"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Normal") {
                state.transform = state.manualTransform = OutputTransform::Kind::Normal;
            } else if (str == "Rotated90") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate90;
            } else if (str == "Rotated180") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate180;
            } else if (str == "Rotated270") {
                state.transform = state.manualTransform = OutputTransform::Kind::Rotate270;
            } else if (str == "Flipped") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX;
            } else if (str == "Flipped90") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX90;
            } else if (str == "Flipped180") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX180;
            } else if (str == "Flipped270") {
                state.transform = state.manualTransform = OutputTransform::Kind::FlipX270;
            }
        }
        if (const auto it = data.find("overscan"); it != data.end()) {
            const int overscan = it->toInt(-1);
            if (overscan >= 0 && overscan <= 100) {
                state.overscan = overscan;
            }
        }
        if (const auto it = data.find("rgbRange"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Automatic") {
                state.rgbRange = BackendOutput::RgbRange::Automatic;
            } else if (str == "Limited") {
                state.rgbRange = BackendOutput::RgbRange::Limited;
            } else if (str == "Full") {
                state.rgbRange = BackendOutput::RgbRange::Full;
            }
        }
        if (const auto it = data.find("vrrPolicy"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Never") {
                state.vrrPolicy = VrrPolicy::Never;
            } else if (str == "Automatic") {
                state.vrrPolicy = VrrPolicy::Automatic;
            } else if (str == "Always") {
                state.vrrPolicy = VrrPolicy::Always;
            }
        }
        if (const auto it = data.find("highDynamicRange"); it != data.end() && it->isBool()) {
            state.highDynamicRange = it->toBool();
        }
        if (const auto it = data.find("sdrBrightness"); it != data.end() && it->isDouble()) {
            state.referenceLuminance = it->toInt(200);
        }
        if (const auto it = data.find("wideColorGamut"); it != data.end() && it->isBool()) {
            state.wideColorGamut = it->toBool();
        }
        if (const auto it = data.find("autoRotation"); it != data.end()) {
            const auto str = it->toString();
            if (str == "Never") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::Never;
            } else if (str == "InTabletMode") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::InTabletMode;
            } else if (str == "Always") {
                state.autoRotation = BackendOutput::AutoRotationPolicy::Always;
            }
        }
        if (const auto it = data.find("iccProfilePath"); it != data.end()) {
            state.iccProfilePath = it->toString();
        }
        if (const auto it = data.find("hdrIccProfilePath"); it != data.end()) {
            state.hdrIccProfilePath = it->toString();
        }
        if (const auto it = data.find("maxPeakBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.maxPeakBrightnessOverride = it->toDouble();
            if (*state.maxPeakBrightnessOverride < 50) {
                // clearly nonsense
                state.maxPeakBrightnessOverride.reset();
            }
        }
        if (const auto it = data.find("maxAverageBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.maxAverageBrightnessOverride = it->toDouble();
            if (*state.maxAverageBrightnessOverride < 50) {
                // clearly nonsense
                state.maxAverageBrightnessOverride.reset();
            }
        }
        if (const auto it = data.find("minBrightnessOverride"); it != data.end() && it->isDouble()) {
            state.minBrightnessOverride = it->toDouble();
        }
        if (const auto it = data.find("sdrGamutWideness"); it != data.end() && it->isDouble()) {
            state.sdrGamutWideness = it->toDouble();
        }
        if (const auto it = data.find("colorProfileSource"); it != data.end()) {
            if (const auto source = stringToProfileSource(it->toString())) {
                state.colorProfileSource = *source;
            }
        } else {
            const bool icc = state.iccProfilePath && !state.iccProfilePath->isEmpty() && !state.highDynamicRange.value_or(false) && !state.wideColorGamut.value_or(false);
            if (icc) {
                state.colorProfileSource = BackendOutput::ColorProfileSource::ICC;
            } else {
                state.colorProfileSource = BackendOutput::ColorProfileSource::sRGB;
            }
        }
        if (const auto it = data.find("hdrColorProfileSource"); it != data.end()) {
            if (const auto source = stringToProfileSource(it->toString())) {
                state.hdrColorProfileSource = *source;
            }
        }
        if (const auto it = data.find("brightness"); it != data.end() && it->isDouble()) {
            state.brightness = std::clamp(it->toDouble(), 0.0, 1.0);
        }
        if (const auto it = data.find("allowSdrSoftwareBrightness"); it != data.end() && it->isBool()) {
            state.allowSdrSoftwareBrightness = it->toBool();
        }
        if (const auto it = data.find("colorPowerTradeoff"); it != data.end()) {
            const auto str = it->toString();
            if (str == "PreferEfficiency") {
                state.colorPowerTradeoff = BackendOutput::ColorPowerTradeoff::PreferEfficiency;
            } else if (str == "PreferAccuracy") {
                state.colorPowerTradeoff = BackendOutput::ColorPowerTradeoff::PreferAccuracy;
            }
        }
        if (const auto it = data.find("uuid"); it != data.end() && !it->toString().isEmpty()) {
            state.uuid = it->toString();
        }
        if (const auto it = data.find("headsetView"); it != data.end() && it->isObject()) {
            const auto value = it->toObject();
            HeadsetView view;
            view.mode = HeadsetView::Mode(value["mode"].toInt());
            view.zoom = value["zoom"].toDouble(1.0);
            view.center = QPointF(value["centerX"].toDouble(0.5), value["centerY"].toDouble(0.5));
            view.followPointer = value["followPointer"].toBool(true);
            view.centerActiveWindow = value["centerActiveWindow"].toBool(false);
            if (view.isValid()) {
                state.headsetView = view;
            }
        }
        if (const auto it = data.find("stereoPartner"); it != data.end() && !it->toString().isEmpty()) {
            state.stereoPartner = it->toString();
        }
        if (const auto it = data.find("ized3dMode"); it != data.end()) {
            const int value = it->toInt(-1);
            if (value >= 0 && value <= int(Ized3dMode::Checkerboard)) {
                state.ized3dMode = Ized3dMode(value);
            }
        }
        if (const auto it = data.find("ized3dTransfer"); it != data.end()) {
            const int value = it->toInt(-1);
            if (value >= 0 && value <= int(Ized3dTransfer::Encoded)) {
                state.ized3dTransfer = Ized3dTransfer(value);
            }
        }
        if (const auto it = data.find("sideBySideFullTiming"); it != data.end()) {
            const int value = it->toInt(-1);
            if (value >= 0 && value <= int(SideBySideFullTiming::BlankingKept)) {
                state.sideBySideFullTiming = SideBySideFullTiming(value);
            }
        }
        if (const auto it = data.find("stereoDepthSource"); it != data.end()) {
            const int value = it->toInt(-1);
            if (value >= 0 && value <= int(StereoDepthSource::DesktopAndContent)) {
                state.stereoDepthSource = StereoDepthSource(value);
            }
        }
        if (const auto it = data.find("stereoViewingDistance"); it != data.end()) {
            const int value = it->toInt(-1);
            if (value >= 0 && value <= std::numeric_limits<uint16_t>::max()) {
                state.stereoViewingDistance = value;
            }
        }
        if (const auto it = data.find("stereoSwapEyes"); it != data.end() && it->isBool()) {
            state.stereoSwapEyes = it->toBool();
        }
        if (const auto it = data.find("stereoPairMode"); it != data.end()) {
            state.stereoPairMode = stereoPairModeFromString(it->toString());
        }
        if (const auto it = data.find("stereoPairRole"); it != data.end()) {
            state.stereoPairRole = stereoPairRoleFromString(it->toString());
        }
        if (const auto it = data.find("stereoPairReflection"); it != data.end()) {
            state.stereoPairReflection = stereoPairReflectionFromString(it->toString());
        }
        if (const auto it = data.find("detectedDdcCi"); it != data.end() && it->isBool()) {
            state.detectedDdcCi = it->toBool();
        }
        if (const auto it = data.find("allowDdcCi"); it != data.end() && it->isBool()) {
            state.allowDdcCi = it->toBool();
        }
        if (const auto it = data.find("maxBitsPerColor"); it != data.end()) {
            uint64_t bpc = it->toInteger(0);
            if (bpc >= 6 && bpc <= 16) {
                state.maxBitsPerColor = bpc;
            }
        }
        if (const auto it = data.find("edrPolicy"); it != data.end()) {
            const auto str = it->toString();
            if (str == "never") {
                state.edrPolicy = BackendOutput::EdrPolicy::Never;
            } else if (str == "always") {
                state.edrPolicy = BackendOutput::EdrPolicy::Always;
            }
        }
        if (const auto it = data.find("sharpness"); it != data.end() && it->isDouble()) {
            state.sharpness = std::clamp(it->toDouble(), 0.0, 1.0);
        }
        if (const auto it = data.find("customModes"); it != data.end() && it->isArray()) {
            const auto arr = it->toArray();
            QList<CustomModeDefinition> modes;
            for (const auto &value : arr) {
                const auto obj = value.toObject();
                const int width = obj["width"].toInt(0);
                const int height = obj["height"].toInt(0);
                const int refreshRate = obj["refreshRate"].toInt(0);
                const int flags = obj["flags"].toInt(0);
                if (width > 0 && height > 0 && refreshRate > 0) {
                    modes.push_back(CustomModeDefinition{
                        .size = QSize(width, height),
                        .refreshRate = uint32_t(refreshRate),
                        .flags = OutputModeline::Flags(flags),
                    });
                }
            }
            state.customModes = modes;
        }
        if (const auto it = data.find("automaticBrightness"); it != data.end() && it->isBool()) {
            state.automaticBrightness = it->toBool();
        }
        if (const auto it = data.find("autoBrightnessCurve"); it != data.end() && it->isArray()) {
            state.autoBrightnessCurve = AutoBrightnessCurve::fromArray(it->toArray());
        }
        if (data.value("anaglyph").isBool()) {
            state.anaglyph = data.value("anaglyph").toBool();
        }
        if (data.value("otherStereoFormats").isBool()) {
            state.otherStereoFormats = data.value("otherStereoFormats").toBool();
        }
        if (data.value("stereoGlasses").isBool()) {
            state.stereoGlasses = data.value("stereoGlasses").toBool();
        }
        if (data.value("automaticMode").isBool()) {
            state.automaticMode = data.value("automaticMode").toBool();
        }
        // row 687: kept only inside the range the setting has
        if (const auto it = data.find("colorIntensity"); it != data.end() && it->isDouble() && it->toDouble() >= 0 && it->toDouble() <= 2) {
            state.colorIntensity = it->toDouble();
        }
        if (const QJsonObject size = data.value("transmissionSize").toObject(); size.value("width").isDouble() && size.value("height").isDouble()) {
            state.transmissionSize = QSize(size.value("width").toInt(), size.value("height").toInt());
        }
        if (const auto it = data.find("abmLevel"); it != data.end()) {
            const int level = it->toInt(-1);
            if (level >= 0 && level <= 4) {
                state.abmLevel = level;
            }
        }
        if (state.mode) {
            if (const auto leftFirst = withLeftEyeFirst(*state.mode)) {
                state.mode = *leftFirst;
                state.stereoSwapEyes = !state.stereoSwapEyes.value_or(false);
            }
        }
        outputDatas.push_back(state);
    }

    const auto setups = (*setupsIt)["data"].toArray();
    for (const auto &s : setups) {
        const auto data = s.toObject();
        const auto outputs = data["outputs"].toArray();
        Setup setup;
        bool fail = false;
        for (const auto &output : outputs) {
            const auto outputData = output.toObject();
            SetupState state;
            if (const auto it = outputData.find("enabled"); it != outputData.end() && it->isBool()) {
                state.enabled = it->toBool();
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("outputIndex"); it != outputData.end()) {
                const int index = it->toInt(-1);
                if (index <= -1 || size_t(index) >= outputDatas.size() || !outputDatas[index].has_value()) {
                    fail = true;
                    break;
                }
                // the outputs must be unique
                const bool unique = std::none_of(setup.outputs.begin(), setup.outputs.end(), [&index](const auto &output) {
                    return output.outputIndex == size_t(index);
                });
                if (!unique) {
                    fail = true;
                    break;
                }
                state.outputIndex = index;
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("position"); it != outputData.end()) {
                const auto obj = it->toObject();
                const auto x = obj.find("x");
                const auto y = obj.find("y");
                if (x == obj.end() || !x->isDouble() || y == obj.end() || !y->isDouble()) {
                    fail = true;
                    break;
                }
                state.position = QPoint(x->toInt(0), y->toInt(0));
            } else {
                fail = true;
                break;
            }
            if (const auto it = outputData.find("priority"); it != outputData.end()) {
                state.priority = it->toInt(-1);
                if (state.priority < 0 && state.enabled) {
                    fail = true;
                    break;
                }
            } else {
                state.priority = INT_MAX;
            }
            if (const auto it = outputData.find("replicationSource"); it != outputData.end()) {
                const QString replicationSource = it->toString();
                const OutputState &sharedState = outputDatas[state.outputIndex].value();
                if (sharedState.uuid != replicationSource) {
                    state.replicationSource = replicationSource;
                }
            }
            setup.outputs.push_back(state);
        }
        if (fail || setup.outputs.empty()) {
            continue;
        }
        // one of the outputs must be enabled
        const bool noneEnabled = std::none_of(setup.outputs.begin(), setup.outputs.end(), [](const auto &output) {
            return output.enabled;
        });
        if (noneEnabled) {
            continue;
        }
        setup.lidClosed = data["lidClosed"].toBool(false);
        // there must be only one setup that refers to a given set of outputs
        const bool alreadyExists = std::any_of(m_setups.begin(), m_setups.end(), [&setup](const auto &other) {
            if (setup.lidClosed != other.lidClosed || setup.outputs.size() != other.outputs.size()) {
                return false;
            }
            return std::all_of(setup.outputs.begin(), setup.outputs.end(), [&other](const auto &output) {
                return std::any_of(other.outputs.begin(), other.outputs.end(), [&output](const auto &otherOutput) {
                    return output.outputIndex == otherOutput.outputIndex;
                });
            });
        });
        if (alreadyExists) {
            continue;
        }
        m_setups.push_back(setup);
    }

    // repair the outputs list in case it's broken
    for (size_t i = 0; i < outputDatas.size();) {
        if (!outputDatas[i]) {
            outputDatas.erase(outputDatas.begin() + i);
            for (auto setupIt = m_setups.begin(); setupIt != m_setups.end();) {
                const bool broken = std::any_of(setupIt->outputs.begin(), setupIt->outputs.end(), [i](const auto &output) {
                    return output.outputIndex == i;
                });
                if (broken) {
                    setupIt = m_setups.erase(setupIt);
                    continue;
                }
                for (auto &output : setupIt->outputs) {
                    if (output.outputIndex > i) {
                        output.outputIndex--;
                    }
                }
                setupIt++;
            }
        } else {
            // ensure that uuids are actually unique in the config
            const int count = std::ranges::count_if(outputDatas, [i, &outputDatas](const auto &data) {
                return data.has_value() && data->uuid == outputDatas[i]->uuid;
            });
            if (count > 1) {
                // a new uuid will be generated when the data gets used
                outputDatas[i]->uuid.reset();
            }
            i++;
        }
    }

    for (const auto &o : outputDatas) {
        Q_ASSERT(o);
        m_outputs.push_back(*o);
    }
}

void OutputConfigurationStore::save()
{
    QJsonDocument document;
    QJsonArray array;
    QJsonObject outputs;
    outputs["name"] = "outputs";
    QJsonArray outputsData;
    for (const auto &output : m_outputs) {
        QJsonObject o;
        if (!output.edidIdentifier.isEmpty()) {
            o["edidIdentifier"] = output.edidIdentifier;
        }
        if (!output.edidHash.isEmpty()) {
            o["edidHash"] = output.edidHash;
        }
        if (!output.connectorName.isEmpty()) {
            o["connectorName"] = output.connectorName;
        }
        if (!output.mstPath.isEmpty()) {
            o["mstPath"] = output.mstPath;
        }
        if (output.mode) {
            QJsonObject mode;
            mode["width"] = output.mode->size().width();
            mode["height"] = output.mode->size().height();
            mode["refreshRate"] = int(output.mode->refreshRate());
            mode["flags"] = int(output.mode->flags());
            if (output.modeScanTypeKnown) {
                mode["interlaced"] = output.mode->flags().testFlag(OutputModeline::Flag::Interlaced);
            }
            o["mode"] = mode;
        }
        if (output.scaleSetting) {
            o["scale"] = *output.scaleSetting;
        }
        if (output.manualTransform == OutputTransform::Kind::Normal) {
            o["transform"] = "Normal";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate90) {
            o["transform"] = "Rotated90";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate180) {
            o["transform"] = "Rotated180";
        } else if (output.manualTransform == OutputTransform::Kind::Rotate270) {
            o["transform"] = "Rotated270";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX) {
            o["transform"] = "Flipped";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX90) {
            o["transform"] = "Flipped90";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX180) {
            o["transform"] = "Flipped180";
        } else if (output.manualTransform == OutputTransform::Kind::FlipX270) {
            o["transform"] = "Flipped270";
        }
        if (output.overscan) {
            o["overscan"] = int(*output.overscan);
        }
        if (output.rgbRange == BackendOutput::RgbRange::Automatic) {
            o["rgbRange"] = "Automatic";
        } else if (output.rgbRange == BackendOutput::RgbRange::Limited) {
            o["rgbRange"] = "Limited";
        } else if (output.rgbRange == BackendOutput::RgbRange::Full) {
            o["rgbRange"] = "Full";
        }
        if (output.vrrPolicy == VrrPolicy::Never) {
            o["vrrPolicy"] = "Never";
        } else if (output.vrrPolicy == VrrPolicy::Automatic) {
            o["vrrPolicy"] = "Automatic";
        } else if (output.vrrPolicy == VrrPolicy::Always) {
            o["vrrPolicy"] = "Always";
        }
        if (output.highDynamicRange) {
            o["highDynamicRange"] = *output.highDynamicRange;
        }
        if (output.referenceLuminance) {
            o["sdrBrightness"] = int(*output.referenceLuminance);
        }
        if (output.wideColorGamut) {
            o["wideColorGamut"] = *output.wideColorGamut;
        }
        if (output.autoRotation) {
            switch (*output.autoRotation) {
            case BackendOutput::AutoRotationPolicy::Never:
                o["autoRotation"] = "Never";
                break;
            case BackendOutput::AutoRotationPolicy::InTabletMode:
                o["autoRotation"] = "InTabletMode";
                break;
            case BackendOutput::AutoRotationPolicy::Always:
                o["autoRotation"] = "Always";
                break;
            }
        }
        if (output.iccProfilePath) {
            o["iccProfilePath"] = *output.iccProfilePath;
        }
        if (output.hdrIccProfilePath) {
            o["hdrIccProfilePath"] = *output.hdrIccProfilePath;
        }
        if (output.maxPeakBrightnessOverride) {
            o["maxPeakBrightnessOverride"] = *output.maxPeakBrightnessOverride;
        }
        if (output.maxAverageBrightnessOverride) {
            o["maxAverageBrightnessOverride"] = *output.maxAverageBrightnessOverride;
        }
        if (output.minBrightnessOverride) {
            o["minBrightnessOverride"] = *output.minBrightnessOverride;
        }
        if (output.sdrGamutWideness) {
            o["sdrGamutWideness"] = *output.sdrGamutWideness;
        }
        if (output.colorProfileSource) {
            o["colorProfileSource"] = profileSourceToString(*output.colorProfileSource);
        }
        if (output.hdrColorProfileSource) {
            o["hdrColorProfileSource"] = profileSourceToString(*output.hdrColorProfileSource);
        }
        if (output.brightness) {
            o["brightness"] = *output.brightness;
        }
        if (output.allowSdrSoftwareBrightness) {
            o["allowSdrSoftwareBrightness"] = *output.allowSdrSoftwareBrightness;
        }
        if (output.colorPowerTradeoff) {
            switch (*output.colorPowerTradeoff) {
            case BackendOutput::ColorPowerTradeoff::PreferEfficiency:
                o["colorPowerTradeoff"] = "PreferEfficiency";
                break;
            case BackendOutput::ColorPowerTradeoff::PreferAccuracy:
                o["colorPowerTradeoff"] = "PreferAccuracy";
                break;
            }
        }
        if (output.uuid.has_value()) {
            o["uuid"] = *output.uuid;
        }
        if (output.headsetView) {
            const auto &view = *output.headsetView;
            o["headsetView"] = QJsonObject{
                {"mode", int(view.mode)}, {"zoom", view.zoom},
                {"centerX", view.center.x()}, {"centerY", view.center.y()},
                {"followPointer", view.followPointer}, {"centerActiveWindow", view.centerActiveWindow},
            };
        }
        if (output.stereoPartner && !output.stereoPartner->isEmpty()) {
            o["stereoPartner"] = *output.stereoPartner;
        }
        if (output.ized3dMode) {
            o["ized3dMode"] = int(*output.ized3dMode);
        }
        if (output.ized3dTransfer) {
            o["ized3dTransfer"] = int(*output.ized3dTransfer);
        }
        if (output.sideBySideFullTiming) {
            o["sideBySideFullTiming"] = int(*output.sideBySideFullTiming);
        }
        if (output.stereoDepthSource) {
            o["stereoDepthSource"] = int(*output.stereoDepthSource);
        }
        if (output.stereoViewingDistance) {
            o["stereoViewingDistance"] = int(*output.stereoViewingDistance);
        }
        if (output.stereoSwapEyes) {
            o["stereoSwapEyes"] = *output.stereoSwapEyes;
        }
        if (output.stereoPairMode && *output.stereoPairMode != StereoPairMode::None) {
            o["stereoPairMode"] = stereoPairModeToString(*output.stereoPairMode);
        }
        if (output.stereoPairRole) {
            o["stereoPairRole"] = stereoPairRoleToString(*output.stereoPairRole);
        }
        if (output.stereoPairReflection) {
            o["stereoPairReflection"] = stereoPairReflectionToString(*output.stereoPairReflection);
        }
        if (output.detectedDdcCi) {
            o["detectedDdcCi"] = *output.detectedDdcCi;
        }
        if (output.allowDdcCi) {
            o["allowDdcCi"] = *output.allowDdcCi;
        }
        if (output.maxBitsPerColor.has_value()) {
            o["maxBitsPerColor"] = int(*output.maxBitsPerColor);
        }
        if (output.edrPolicy.has_value()) {
            switch (*output.edrPolicy) {
            case BackendOutput::EdrPolicy::Never:
                o["edrPolicy"] = "never";
                break;
            case BackendOutput::EdrPolicy::Always:
                o["edrPolicy"] = "always";
                break;
            }
        }
        if (output.sharpness) {
            o["sharpness"] = *output.sharpness;
        }
        if (output.customModes.has_value()) {
            QJsonArray modes;
            for (const auto &mode : *output.customModes) {
                QJsonObject obj;
                obj["width"] = mode.size.width();
                obj["height"] = mode.size.height();
                obj["refreshRate"] = int(mode.refreshRate);
                obj["flags"] = int(mode.flags);
                modes.append(obj);
            }
            o["customModes"] = modes;
        }
        if (output.automaticBrightness) {
            o["automaticBrightness"] = *output.automaticBrightness;
        }
        if (output.autoBrightnessCurve) {
            o["autoBrightnessCurve"] = output.autoBrightnessCurve->toArray();
        }
        if (output.anaglyph) {
            o["anaglyph"] = *output.anaglyph;
        }
        if (output.otherStereoFormats) {
            o["otherStereoFormats"] = *output.otherStereoFormats;
        }
        if (output.stereoGlasses) {
            o["stereoGlasses"] = *output.stereoGlasses;
        }
        if (output.colorIntensity) {
            // the setting is kept as a float: saved at the protocol's own step (10000 is 1) instead of its rounding noise
            o["colorIntensity"] = std::round(*output.colorIntensity * 10'000) / 10'000;
        }
        if (output.automaticMode) {
            o["automaticMode"] = *output.automaticMode;
        }
        if (output.transmissionSize) {
            o["transmissionSize"] = QJsonObject{{"width", output.transmissionSize->width()}, {"height", output.transmissionSize->height()}};
        }
        if (output.abmLevel.has_value()) {
            o["abmLevel"] = int(*output.abmLevel);
        }
        outputsData.append(o);
    }
    outputs["data"] = outputsData;
    array.append(outputs);

    QJsonObject setups;
    setups["name"] = "setups";
    QJsonArray setupData;
    for (const auto &setup : m_setups) {
        QJsonObject o;
        o["lidClosed"] = setup.lidClosed;
        QJsonArray outputs;
        for (ssize_t i = 0; i < setup.outputs.size(); i++) {
            const auto &output = setup.outputs[i];
            QJsonObject o;
            o["enabled"] = output.enabled;
            o["outputIndex"] = int(output.outputIndex);
            o["priority"] = output.priority;
            QJsonObject pos;
            pos["x"] = output.position.x();
            pos["y"] = output.position.y();
            o["position"] = pos;
            o["replicationSource"] = output.replicationSource;

            outputs.append(o);
        }
        o["outputs"] = outputs;

        setupData.append(o);
    }
    setups["data"] = setupData;
    array.append(setups);

    const QString folderPath = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    if (!QDir().mkpath(folderPath)) {
        qCWarning(KWIN_OUTPUT_CONFIG, "Couldn't create config folder for %s", qPrintable(folderPath));
        return;
    }
    const QString path = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/kwinoutputconfig.json";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        qCWarning(KWIN_OUTPUT_CONFIG, "Couldn't open output config file %s", qPrintable(path));
        return;
    }
    document.setArray(array);
    f.write(document.toJson());
    f.flush();
}

bool OutputConfigurationStore::isAutoRotateActive(const QList<BackendOutput *> &outputs, bool isTabletMode) const
{
    const auto internalIt = std::find_if(outputs.begin(), outputs.end(), [](BackendOutput *output) {
        return output->isInternal() && output->isEnabled();
    });
    if (internalIt == outputs.end()) {
        return false;
    }
    BackendOutput *internal = *internalIt;
    // if output is not on, disable auto-rotate
    if (internal->dpmsMode() != BackendOutput::DpmsMode::On) {
        return false;
    }
    switch (internal->autoRotationPolicy()) {
    case BackendOutput::AutoRotationPolicy::Never:
        return false;
    case BackendOutput::AutoRotationPolicy::InTabletMode:
        return isTabletMode;
    case BackendOutput::AutoRotationPolicy::Always:
        return true;
    }
    Q_UNREACHABLE();
}

bool OutputConfigurationStore::isAutoBrightnessActive(const QList<BackendOutput *> &outputs) const
{
    return std::ranges::any_of(outputs, [](BackendOutput *output) {
        return output->isEnabled()
            && output->automaticBrightness()
            && output->dpmsMode() == BackendOutput::DpmsMode::On;
    });
}

}
