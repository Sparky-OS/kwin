/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2018 Roman Gilg <subdiff@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "backendoutput.h"
#include "outputbackend.h"
#include "brightnessdevice.h"
#include "iccprofile.h"
#include "outputconfiguration.h"

#include <KConfigGroup>
#include <KSharedConfig>
#include <QJsonArray>

#include <algorithm>

namespace KWin
{

AutoBrightnessCurve::AutoBrightnessCurve()
    : m_luxAtBrightness({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})
{
}

double AutoBrightnessCurve::sample(double lux) const
{
    if (lux >= m_luxAtBrightness.back()) {
        return 1.0;
    }
    for (int i = m_luxAtBrightness.size() - 1; i > 0; i--) {
        const double low = m_luxAtBrightness[i - 1];
        const double high = m_luxAtBrightness[i];
        if (lux >= low && lux <= high) {
            const double range = high - low;
            const double highPercent = i / double(m_luxAtBrightness.size() - 1);
            if (qFuzzyIsNull(range)) {
                return highPercent;
            }
            const double lowPercent = (i - 1) / double(m_luxAtBrightness.size() - 1);
            const double factor = (lux - low) / range;
            return std::clamp(std::lerp(lowPercent, highPercent, factor), 0.0, 1.0);
        }
    }
    // lux is <= m_luxAtBrightness[0] -> always 0% brightness
    return 0;
}

void AutoBrightnessCurve::adjust(double brightness, double lux)
{
    // This is the really difficult part about automatic brightness:
    // Adjust the brightness curve in a way that's intuitive for the user,
    // without the user having to care about how it works

    // in lux
    constexpr double minAbsDifference = 1;
    // unitless factor
    constexpr double minRelativeDifference = 0.5 / (s_controlPointCount - 1);

    // the constraints on the curve are:
    // - it must be strictly monotonic, so
    //      - m_luxAtBrightness[i] > m_luxAtBrightness[i - 1]
    // - the difference between two control points has to be large enough to avoid small
    //   luminance fluctuations from triggering large brightness jumps. More specifically,
    //      - m_luxAtBrightness[i] >= m_luxAtBrightness[i - 1] * (1 + minRelativeDifference)
    //          - aka m_luxAtBrightness[i] / (1 + minRelativeDifference) >= m_luxAtBrightness[i - 1]
    //      - m_luxAtBrightness[i] >= m_luxAtBrightness[i - 1] + minAbsDifference
    // - after this method ran, adjust(lux) = brightness

    const size_t lowMatch = std::floor(brightness * (m_luxAtBrightness.size() - 1));
    if (lowMatch == m_luxAtBrightness.size() - 1) {
        // == 100% brightness
        m_luxAtBrightness.back() = lux;
        double last = lux;
        for (int i = m_luxAtBrightness.size() - 2; i >= 0; i--) {
            m_luxAtBrightness[i] = std::min({m_luxAtBrightness[i], last / (1 + minRelativeDifference), last - minAbsDifference});
            last = m_luxAtBrightness[i];
        }
        return;
    }

    // Intermediate values between control points are computed using linear interpolation. We want to
    // end up with such low and high control points that when you interpolate between them, you land
    // at the given lux level for the given screen brightness.
    //
    //               (*) high control point
    //               /
    //              /
    //            (*) lux point
    //            /
    //           /
    //         (*) low control point
    //
    // Visually, you can think of the adjustment algorithm as follows: high and low control points
    // are distributed relative to the lux point (i.e. it acts as the pivot point for rotation and scaling)
    // until linear interpolation produces the desired results.
    //
    // Given
    //
    //    lux = low + (high - low) * highFactor
    //
    // The low control point can be found based on the lux and high points as follows:
    //
    //    lux = low + (high - low) * highFactor
    //    -> lux = highFactor * high + (1 - highFactor) * low
    //    -> (1 - highFactor) * low = lux - highFactor * high
    //    -> low = (lux - highFactor * high) / (1 - highFactor)
    //
    // The high control point is chosen using a "sufficiently reasonable heuristic" - the sample point
    // influences the high control point the closer it lies to it.
    //
    // Given that the adjustment algorithm can be viewed as rotation and scaling around a pivot point,
    // in order to satisfy the auto brightness curve constraints, we only need to pick the appropriate
    // coordinates for the high control point.
    //
    // In order to guarantee that `m_luxAtBrightness[i] >= m_luxAtBrightness[i - 1] + minAbsDifference`
    // is satisfied, the high control point should be at least `minAbsDifference * (1 - highFactor)` away
    // from the lux point. In that case, the low control point and the lux point will be
    // `minAbsDifference * highFactor` far apart from each other:
    //
    //     low = (lux - highFactor * high) / (1 - highFactor)
    //         = (lux - highFactor * (lux + minAbsDifference * (1 - highFactor))) / (1 - highFactor)
    //         ...
    //         = lux - minAbsDifference * highFactor
    //
    //     distance(high, low) = high - low
    //                         = (lux + minAbsDifference * (1 - highFactor)) - (lux - minAbsDifference * highFactor)
    //                         = minAbsDifference
    //
    // Similarly, in order to guarantee the `m_luxAtBrightness[i] >= m_luxAtBrightness[i - 1] * (1 + minRelativeDifference)`
    // constraint, the high control point should be at least `minRelativeDifference * (1 - highFactor) * lux`
    // away from the lux point. Then, the low control point and the lux point will be
    // `minRelativeDifference * highFactor * lux` far apart from each other (it can be confirmed by
    // plugging in the corresponding high control point coordinate to the low control point equation).

    double &low = m_luxAtBrightness[lowMatch];
    double &high = m_luxAtBrightness[lowMatch + 1];

    const double highFactor = brightness * (m_luxAtBrightness.size() - 1) - lowMatch;
    high = std::lerp(high, lux, highFactor);

    const double minHighValueRelative = lux + minRelativeDifference * (1 - highFactor) * lux;
    const double minHighValueAbsolute = lux + minAbsDifference * (1 - highFactor);
    high = std::max({minHighValueAbsolute, minHighValueRelative, high});
    low = (lux - highFactor * high) / (1 - highFactor);

    // ensure the curve stays strictly monotonic below the low control point (lowMatch)
    double last = low;
    for (int i = lowMatch - 1; i >= 0; i--) {
        m_luxAtBrightness[i] = std::min({m_luxAtBrightness[i], last / (1 + minRelativeDifference), last - minAbsDifference});
        last = m_luxAtBrightness[i];
    }
    // and do the same above the high control point (lowMatch + 1)
    last = high;
    for (size_t i = lowMatch + 2; i < m_luxAtBrightness.size(); i++) {
        m_luxAtBrightness[i] = std::max({m_luxAtBrightness[i], last * (1 + minRelativeDifference), last + minAbsDifference});
        last = m_luxAtBrightness[i];
    }
}

QJsonArray AutoBrightnessCurve::toArray() const
{
    QJsonArray ret;
    for (const double lux : m_luxAtBrightness) {
        ret.push_back(lux);
    }
    return ret;
}

std::optional<AutoBrightnessCurve> AutoBrightnessCurve::fromArray(const QJsonArray &array)
{
    // also accept 6 control points since that is how it was in 6.6.x
    if (array.size() != s_controlPointCount && array.size() != 6) {
        return std::nullopt;
    }
    size_t index = 0;
    AutoBrightnessCurve ret;

    if (array.size() == 6) {
        // this case assumes that there are 11 control points
        static_assert(s_controlPointCount == 11);

        // for the first 5 points (0%, 20%, 40%, 60%, 80%) also interpolate 10%, 30%, 50%, 70%, 90%
        for (qsizetype i = 0; i < array.size() - 1; i++) {
            double low = array[i].toDouble(0.0);
            double high = array[i + 1].toDouble(0.0);

            ret.m_luxAtBrightness[index] = low;
            ret.m_luxAtBrightness[index + 1] = (low + high) / 2;

            index += 2;
        }

        // copy the last point normally (100%)
        ret.m_luxAtBrightness[index] = array[array.size() - 1].toDouble(0.0);
    } else {
        for (const auto &value : array) {
            ret.m_luxAtBrightness[index] = value.toDouble(0.0);
            index++;
        }
    }

    return ret;
}

BackendOutput::BackendOutput()
{
}

BackendOutput::~BackendOutput()
{
}

void BackendOutput::ref()
{
    m_refCount++;
}

void BackendOutput::unref()
{
    Q_ASSERT(m_refCount > 0);
    m_refCount--;
    if (m_refCount == 0) {
        delete this;
    }
}

QString BackendOutput::name() const
{
    return m_information.name;
}

QString BackendOutput::uuid() const
{
    return m_state.uuid;
}

OutputTransform BackendOutput::transform() const
{
    return m_state.transform;
}

OutputTransform BackendOutput::manualTransform() const
{
    return m_state.manualTransform;
}

QString BackendOutput::eisaId() const
{
    return m_information.eisaId;
}

QString BackendOutput::manufacturer() const
{
    return m_information.manufacturer;
}

QString BackendOutput::model() const
{
    return m_information.model;
}

QString BackendOutput::serialNumber() const
{
    return m_information.serialNumber;
}

bool BackendOutput::isInternal() const
{
    return m_information.internal;
}

bool BackendOutput::hasStereoEyes() const
{
    return false;
}

void BackendOutput::setReplicatesEyes(bool replicates)
{
    m_replicatesEyes = replicates;
}

bool BackendOutput::replicatesEyes() const
{
    return m_replicatesEyes;
}

bool BackendOutput::frameSequentialNeedsNewFrame() const
{
    return true;
}

BackendOutput::Capabilities BackendOutput::capabilities() const
{
    return m_information.capabilities;
}

qreal BackendOutput::scale() const
{
    return m_state.scale;
}

QPoint BackendOutput::position() const
{
    return m_state.position;
}

QSize BackendOutput::physicalSize() const
{
    return m_information.physicalSize;
}

uint32_t BackendOutput::refreshRate() const
{
    return m_state.currentMode ? m_state.currentMode->refreshRate() : 0;
}

QSize BackendOutput::modeSize() const
{
    return m_state.currentMode ? m_state.currentMode->size() : QSize();
}

QSize BackendOutput::pixelSize() const
{
    return orientateSize(modeSize());
}

bool BackendOutput::isSplitEyeDisplay() const
{
    return m_information.splitEyeDisplay;
}

QSize BackendOutput::viewSize() const
{
    return currentMode() ? viewSizeForMode(currentMode()->modeline()) : QSize();
}

QSize BackendOutput::viewSizeForMode(const OutputModeline &mode) const
{
    const QSize size = mode.size();
    // the side by side (full) twin of a mode two eyes wide: the desktop is one eye, each half of the frame
    const bool twoEyesWide = mode.flags().testFlag(OutputModeline::Flag::VirtualStereo) && mode.flags().testFlag(OutputModeline::Flag::Stereo3DSideBySideFull);
    if (twoEyesWide || (isSplitEyeDisplay() && mode.flags().testFlag(OutputModeline::Flag::Stereo3DSideBySideHalf))) {
        return QSize(size.width() / 2, size.height());
    }
    return size;
}

std::optional<OutputModeline> BackendOutput::initialVirtualMode() const
{
    return m_information.initialVirtualMode;
}

// Row 1034: the modes of a split-eye panel. Each desktop size is offered twice: as a split-eye mode, whose picture
// is two eyes of that size side by side, and as a plain mode, a 2D desktop of that size shown to both eyes. The
// sizes are the panel's own per eye (one desktop pixel on one panel pixel), 1280x720, the computer's own screens,
// and the panel's whole size as a plain mode, which phones' screens always had. Every mode runs at the panel's
// refresh; none is above 16384 pixels wide.
static QList<std::shared_ptr<OutputMode>> splitEyePanelModes(const VirtualOutputProperties &properties, const std::shared_ptr<OutputMode> &native)
{
    using Flag = OutputModeline::Flag;
    QList<std::shared_ptr<OutputMode>> modes{native};
    auto add = [&modes, &properties](const QSize &size, OutputModeline::Flags flags) {
        if (size.isEmpty() || size.width() > 16384 || size.height() > 16384) {
            return;
        }
        // the panel's whole size is already there as a plain mode marked preferred: a size is one mode of each kind
        const auto kind = flags & ~OutputModeline::Flags(Flag::Preferred);
        const bool known = std::ranges::any_of(modes, [&](const std::shared_ptr<OutputMode> &mode) {
            return mode->size() == size && mode->refreshRate() == properties.refreshRate && (mode->flags() & ~OutputModeline::Flags(Flag::Preferred)) == kind;
        });
        if (!known) {
            modes.push_back(std::make_shared<OutputMode>(OutputModeline(size, properties.refreshRate, flags)));
        }
    };
    add(properties.pixelSize, Flag::Preferred);
    QList<QSize> eyes{QSize(properties.pixelSize.width() / 2, properties.pixelSize.height()), QSize(1280, 720)};
    for (const QSize &size : properties.screenSizes) {
        if (!eyes.contains(size)) {
            eyes.push_back(size);
        }
    }
    for (const QSize &eye : std::as_const(eyes)) {
        add(QSize(eye.width() * 2, eye.height()), Flag::VirtualStereo | Flag::Stereo3DSideBySideHalf);
        add(eye, OutputModeline::Flags());
    }
    return modes;
}

void BackendOutput::initializeVirtualOutput(const VirtualOutputProperties &properties)
{
    const OutputModeline modeline(properties.pixelSize, properties.refreshRate,
                                 properties.splitEye
                                     ? OutputModeline::Flag::VirtualStereo | OutputModeline::Flag::Stereo3DSideBySideHalf
                                     : OutputModeline::Flags(OutputModeline::Flag::Preferred));
    auto information = m_information;
    information.name = QStringLiteral("Virtual-") + properties.name;
    information.model = properties.description;
    information.physicalSize = properties.physicalSize;
    information.edid = Edid(QByteArrayView(), properties.name.toUtf8());
    information.splitEyeDisplay = properties.splitEye;
    information.networked = properties.networked;
    information.initialVirtualMode = modeline;
    if (properties.splitEye) {
        // Row 1034: its picture is sent over a link, at a size of its own, and its mode can be chosen automatically
        information.capabilities |= Capability::VirtualStereo | Capability::StereoSwapEyes | Capability::TransmissionSize | Capability::AutomaticMode;
        information.transmissionBound = properties.pixelSize;
    } else if (properties.networked) {
        // a network screen offers the 3D formats and the eye swap a monitor offers: the device behind it
        // (a television behind a Cast device) takes the packing the person chooses for it
        information.capabilities |= Capability::VirtualStereo | Capability::StereoSwapEyes;
    }
    setInformation(information);

    const auto mode = std::make_shared<OutputMode>(modeline);
    auto state = m_state;
    state.scale = properties.scale;
    state.scaleSetting = properties.scale;
    state.modes = {mode};
    if (properties.splitEye) {
        state.modes = splitEyePanelModes(properties, mode);
        state.automaticMode = true;
    }
    state.currentMode = mode;
    state.desiredMode = modeline;
    state.otherStereoFormats = properties.splitEye;
    setState(state);
}

bool BackendOutput::offersNetworkFormats() const
{
    return isNetworked() && !isSplitEyeDisplay();
}

QList<std::shared_ptr<OutputMode>> BackendOutput::withNetworkFormatModes(const QList<std::shared_ptr<OutputMode>> &modes, bool anaglyph, bool otherStereoFormats)
{
    using Flag = OutputModeline::Flag;
    // the 2D modes stay, the twins are made again from them; a twin already made is kept as the same object
    QList<std::shared_ptr<OutputMode>> result;
    QList<std::shared_ptr<OutputMode>> previousTwins;
    for (const auto &mode : modes) {
        if (mode->flags() & Flag::VirtualStereo) {
            previousTwins.append(mode);
        } else {
            result.append(mode);
        }
    }
    const auto bases = result;
    for (const auto &base : bases) {
        if (base->flags() & Flag::Custom) {
            continue;
        }
        // a monitor's twins under a monitor's conditions (DrmConnector::withVirtualStereoModes); a network screen's
        // mode is its native raster
        QList<Flag> layouts;
        if (otherStereoFormats) {
            // every packing left eye first: the output's eye swap gives the other order
            layouts << Flag::Stereo3DSideBySideHalf << Flag::Stereo3DTopAndBottom;
            // a mode two eyes wide: each eye whole in its half
            if (isTwoEyesWide(base->size())) {
                layouts << Flag::Stereo3DSideBySideFull;
            }
            // the interleaved packings of a passive panel
            layouts << Flag::Stereo3DRowsLeftFirst << Flag::Stereo3DColumnsLeftFirst << Flag::Stereo3DCheckerboardLeftFirst;
            // frame sequential is not offered: a stream sends a frame on damage, not at every refresh, so alternate
            // frames cannot carry alternate eyes
        }
        if (anaglyph) {
            layouts << Flag::Stereo3DAnaglyphModern << Flag::Stereo3DAnaglyphCrt;
        }
        for (const Flag layout : layouts) {
            const OutputModeline twin(base->size(), base->refreshRate(), Flag::VirtualStereo | layout);
            if (auto previous = twin.match(previousTwins)) {
                result.append(previous);
            } else {
                result.append(std::make_shared<OutputMode>(twin));
            }
        }
    }
    return result;
}

const Edid &BackendOutput::edid() const
{
    return m_information.edid;
}

QList<std::shared_ptr<OutputMode>> BackendOutput::modes() const
{
    return m_state.modes;
}

std::shared_ptr<OutputMode> BackendOutput::currentMode() const
{
    return m_state.currentMode;
}

OutputModeline BackendOutput::desiredMode() const
{
    return m_state.desiredMode;
}

BackendOutput::SubPixel BackendOutput::subPixel() const
{
    return m_information.subPixel;
}

void BackendOutput::applyChanges(const OutputConfiguration &config)
{
    auto props = config.constChangeSet(this);
    if (!props) {
        return;
    }
    Q_EMIT aboutToChange(props.get());

    State next = m_state;
    next.enabled = props->enabled.value_or(m_state.enabled);
    next.transform = props->transform.value_or(m_state.transform);
    next.position = props->pos.value_or(m_state.position);
    next.scale = props->scale.value_or(m_state.scale);
    next.scaleSetting = props->scaleSetting.value_or(m_state.scaleSetting);
    next.rgbRange = props->rgbRange.value_or(m_state.rgbRange);
    next.anaglyph = props->anaglyph.value_or(m_state.anaglyph);
    next.otherStereoFormats = props->otherStereoFormats.value_or(m_state.otherStereoFormats);
    next.stereoGlasses = props->stereoGlasses.value_or(m_state.stereoGlasses);
    next.autoRotatePolicy = props->autoRotationPolicy.value_or(m_state.autoRotatePolicy);
    next.iccProfilePath = props->iccProfilePath.value_or(m_state.iccProfilePath);
    if (props->iccProfilePath) {
        next.iccProfile = IccProfile::load(*props->iccProfilePath).value_or(nullptr);
    }
    next.vrrPolicy = props->vrrPolicy.value_or(m_state.vrrPolicy);
    next.desiredMode = props->desiredMode.value_or(m_state.desiredMode);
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
    next.headsetView = props->headsetView.value_or(m_state.headsetView);
    next.transmissionSize = props->transmissionSize.value_or(m_state.transmissionSize);
    next.automaticMode = props->automaticMode.value_or(m_state.automaticMode);
    next.colorIntensity = props->colorIntensity.value_or(m_state.colorIntensity);

    setState(next);

    Q_EMIT changed();
}

bool BackendOutput::isEnabled() const
{
    return m_state.enabled;
}

QString BackendOutput::description() const
{
    return manufacturer() + ' ' + model();
}

void BackendOutput::setInformation(const Information &information)
{
    const auto oldInfo = m_information;
    m_information = information;
    if (oldInfo.capabilities != information.capabilities) {
        Q_EMIT capabilitiesChanged();
    }
}

void BackendOutput::setState(const State &state)
{
    Q_ASSERT(!state.modes.isEmpty());

    const State oldState = m_state;
    m_state = state;

    if (oldState.position != state.position) {
        Q_EMIT positionChanged();
    }
    if (oldState.scaleSetting != state.scaleSetting) {
        Q_EMIT scaleSettingChanged();
    }
    if (oldState.scale != state.scale) {
        Q_EMIT scaleChanged();
    }
    if (oldState.scaleSetting != state.scaleSetting) {
        Q_EMIT scaleSettingChanged();
    }
    if (oldState.modes != state.modes) {
        Q_EMIT modesChanged();
    }
    if (oldState.currentMode != state.currentMode) {
        Q_EMIT currentModeChanged();
    }
    if (oldState.transform != state.transform) {
        Q_EMIT transformChanged();
    }
    if (oldState.overscan != state.overscan) {
        Q_EMIT overscanChanged();
    }
    if (oldState.dpmsMode != state.dpmsMode) {
        Q_EMIT dpmsModeChanged();
    }
    if (oldState.rgbRange != state.rgbRange) {
        Q_EMIT rgbRangeChanged();
    }
    if (oldState.highDynamicRange != state.highDynamicRange) {
        Q_EMIT highDynamicRangeChanged();
    }
    if (oldState.referenceLuminance != state.referenceLuminance) {
        Q_EMIT referenceLuminanceChanged();
    }
    if (oldState.wideColorGamut != state.wideColorGamut) {
        Q_EMIT wideColorGamutChanged();
    }
    if (oldState.autoRotatePolicy != state.autoRotatePolicy) {
        Q_EMIT autoRotationPolicyChanged();
    }
    if (oldState.iccProfile != state.iccProfile) {
        Q_EMIT iccProfileChanged();
    }
    if (oldState.iccProfilePath != state.iccProfilePath) {
        Q_EMIT iccProfilePathChanged();
    }
    if (oldState.maxPeakBrightnessOverride != state.maxPeakBrightnessOverride
        || oldState.maxAverageBrightnessOverride != state.maxAverageBrightnessOverride
        || oldState.minBrightnessOverride != state.minBrightnessOverride) {
        Q_EMIT brightnessMetadataChanged();
    }
    if (oldState.sdrGamutWideness != state.sdrGamutWideness) {
        Q_EMIT sdrGamutWidenessChanged();
    }
    if (oldState.vrrPolicy != state.vrrPolicy) {
        Q_EMIT vrrPolicyChanged();
    }
    if (oldState.colorDescription != state.colorDescription) {
        Q_EMIT colorDescriptionChanged();
    }
    if (oldState.colorProfileSource != state.colorProfileSource) {
        Q_EMIT colorProfileSourceChanged();
    }
    if (oldState.brightnessSetting != state.brightnessSetting) {
        Q_EMIT brightnessChanged();
    }
    if (oldState.colorPowerTradeoff != state.colorPowerTradeoff) {
        Q_EMIT colorPowerTradeoffChanged();
    }
    if (oldState.dimming != state.dimming) {
        Q_EMIT dimmingChanged();
    }
    if (oldState.uuid != state.uuid) {
        Q_EMIT uuidChanged();
    }
    if (oldState.replicationSource != state.replicationSource) {
        Q_EMIT replicationSourceChanged();
    }
    if (oldState.stereoPartner != state.stereoPartner
        || oldState.stereoPairMode != state.stereoPairMode
        || oldState.stereoPairRole != state.stereoPairRole
        || oldState.stereoPairReflection != state.stereoPairReflection) {
        Q_EMIT stereoPairChanged();
    }
    if (oldState.stereoSwapEyes != state.stereoSwapEyes) {
        Q_EMIT stereoSwapEyesChanged();
    }
    if (oldState.ized3dMode != state.ized3dMode || oldState.ized3dTransfer != state.ized3dTransfer) {
        Q_EMIT ized3dOptionsChanged();
    }
    if (oldState.sideBySideFullTiming != state.sideBySideFullTiming) {
        Q_EMIT sideBySideFullTimingChanged();
    }
    if (oldState.stereoDepthSource != state.stereoDepthSource || oldState.stereoViewingDistance != state.stereoViewingDistance) {
        Q_EMIT stereoDepthChanged();
    }
    // detectedDdcCi is ignored here, it should result in capabilitiesChanged() instead
    if (oldState.allowDdcCi != state.allowDdcCi) {
        Q_EMIT allowDdcCiChanged();
    }
    if (oldState.maxBitsPerColor != state.maxBitsPerColor
        || oldState.automaticMaxBitsPerColorLimit != state.automaticMaxBitsPerColorLimit) {
        Q_EMIT maxBitsPerColorChanged();
    }
    if (oldState.edrPolicy != state.edrPolicy) {
        Q_EMIT edrPolicyChanged();
    }
    if (oldState.blendingColor != state.blendingColor) {
        Q_EMIT blendingColorChanged();
    }
    if (oldState.sharpnessSetting != state.sharpnessSetting) {
        Q_EMIT sharpnessChanged();
    }
    if (oldState.priority != state.priority) {
        Q_EMIT priorityChanged();
    }
    if (oldState.headsetView != state.headsetView) {
        Q_EMIT headsetViewChanged();
    }
    if (oldState.deviceOffset != state.deviceOffset) {
        Q_EMIT deviceOffsetChanged();
    }
    if (oldState.automaticBrightness != state.automaticBrightness) {
        Q_EMIT automaticBrightnessChanged();
    }
    if (oldState.hdrIccProfilePath != state.hdrIccProfilePath) {
        Q_EMIT hdrIccProfilePathChanged();
    }
    if (oldState.hdrColorProfileSource != state.hdrColorProfileSource) {
        Q_EMIT hdrColorProfileSourceChanged();
    }
    if (oldState.anaglyph != state.anaglyph || oldState.otherStereoFormats != state.otherStereoFormats) {
        Q_EMIT stereoFormatsChanged();
    }
    if (oldState.stereoGlasses != state.stereoGlasses) {
        Q_EMIT stereoGlassesChanged();
    }
    if (oldState.transmissionSize != state.transmissionSize) {
        Q_EMIT transmissionSizeChanged();
    }
    if (oldState.automaticMode != state.automaticMode) {
        Q_EMIT automaticModeChanged();
    }
    if (oldState.colorIntensity != state.colorIntensity) {
        Q_EMIT colorIntensityChanged();
    }
    if (oldState.abmLevel != state.abmLevel) {
        Q_EMIT abmLevelChanged();
    }
    if (oldState.enabled != state.enabled) {
        Q_EMIT enabledChanged();
    }
}

QSize BackendOutput::orientateSize(const QSize &size) const
{
    switch (m_state.transform.kind()) {
    case OutputTransform::Rotate90:
    case OutputTransform::Rotate270:
    case OutputTransform::FlipX90:
    case OutputTransform::FlipX270:
        return size.transposed();
    default:
        return size;
    }
}

BackendOutput::DpmsMode BackendOutput::dpmsMode() const
{
    return m_state.dpmsMode;
}

uint32_t BackendOutput::overscan() const
{
    return m_state.overscan;
}

VrrPolicy BackendOutput::vrrPolicy() const
{
    return m_state.vrrPolicy;
}

bool BackendOutput::isNetworked() const
{
    return m_information.networked;
}

bool BackendOutput::isPlaceholder() const
{
    return m_information.placeholder;
}

bool BackendOutput::isNonDesktop() const
{
    return m_information.nonDesktop;
}

BackendOutput::RgbRange BackendOutput::rgbRange() const
{
    return m_state.rgbRange;
}

void BackendOutput::setChannelFactors(const QVector3D &rgb)
{
}

OutputTransform BackendOutput::panelOrientation() const
{
    return m_information.panelOrientation;
}

bool BackendOutput::wideColorGamut() const
{
    return m_state.wideColorGamut;
}

bool BackendOutput::highDynamicRange() const
{
    return m_state.highDynamicRange;
}

uint32_t BackendOutput::referenceLuminance() const
{
    return m_state.referenceLuminance;
}

BackendOutput::AutoRotationPolicy BackendOutput::autoRotationPolicy() const
{
    return m_state.autoRotatePolicy;
}

std::shared_ptr<IccProfile> BackendOutput::iccProfile() const
{
    return m_state.iccProfile;
}

QString BackendOutput::iccProfilePath() const
{
    return m_state.iccProfilePath;
}

QString BackendOutput::hdrIccProfilePath() const
{
    return m_state.hdrIccProfilePath;
}

QByteArray BackendOutput::mstPath() const
{
    return m_information.mstPath;
}

const std::shared_ptr<ColorDescription> &BackendOutput::colorDescription() const
{
    return m_state.colorDescription;
}

std::optional<double> BackendOutput::advertisedMaxPeakBrightness() const
{
    return m_information.maxPeakBrightness;
}

std::optional<double> BackendOutput::advertisedMaxAverageBrightness() const
{
    return m_information.maxAverageBrightness;
}

double BackendOutput::advertisedMinBrightness() const
{
    return m_information.minBrightness;
}

std::optional<double> BackendOutput::maxPeakBrightnessOverride() const
{
    return m_state.maxPeakBrightnessOverride;
}

std::optional<double> BackendOutput::maxAverageBrightnessOverride() const
{
    return m_state.maxAverageBrightnessOverride;
}

std::optional<double> BackendOutput::minBrightnessOverride() const
{
    return m_state.minBrightnessOverride;
}

double BackendOutput::sdrGamutWideness() const
{
    return m_state.sdrGamutWideness;
}

BackendOutput::ColorProfileSource BackendOutput::colorProfileSource() const
{
    return m_state.colorProfileSource;
}

BackendOutput::ColorProfileSource BackendOutput::hdrColorProfileSource() const
{
    return m_state.hdrColorProfileSource;
}

double BackendOutput::brightnessSetting() const
{
    return m_state.brightnessSetting;
}

double BackendOutput::dimming() const
{
    return m_state.dimming;
}

std::optional<double> BackendOutput::currentBrightness() const
{
    return m_state.currentBrightness;
}

double BackendOutput::currentDimming() const
{
    return m_state.currentDimming;
}

double BackendOutput::maxPossibleArtificialHdrHeadroom() const
{
    return m_state.maxPossibleArtificialHdrHeadroom;
}

double BackendOutput::artificialHdrHeadroom() const
{
    return m_state.artificialHdrHeadroom;
}

BrightnessDevice *BackendOutput::brightnessDevice() const
{
    return m_state.brightnessDevice;
}

void BackendOutput::unsetBrightnessDevice()
{
    State next;
    next.brightnessDevice = nullptr;
    setState(next);
}

bool BackendOutput::allowSdrSoftwareBrightness() const
{
    return m_state.allowSdrSoftwareBrightness;
}

BackendOutput::ColorPowerTradeoff BackendOutput::colorPowerTradeoff() const
{
    return m_state.colorPowerTradeoff;
}

QString BackendOutput::replicationSource() const
{
    return m_state.replicationSource;
}

QString BackendOutput::stereoPartner() const
{
    return m_state.stereoPartner;
}

StereoPairMode BackendOutput::stereoPairMode() const
{
    return m_state.stereoPairMode;
}

StereoPairRole BackendOutput::stereoPairRole() const
{
    return m_state.stereoPairRole;
}

StereoPairReflection BackendOutput::stereoPairReflection() const
{
    return m_state.stereoPairReflection;
}

bool BackendOutput::stereoSwapEyes() const
{
    return m_state.stereoSwapEyes;
}

Ized3dMode BackendOutput::ized3dMode() const
{
    return m_state.ized3dMode;
}

Ized3dTransfer BackendOutput::ized3dTransfer() const
{
    return m_state.ized3dTransfer;
}

SideBySideFullTiming BackendOutput::sideBySideFullTiming() const
{
    return m_state.sideBySideFullTiming;
}

StereoDepthSource BackendOutput::stereoDepthSource() const
{
    return m_state.stereoDepthSource;
}

uint32_t BackendOutput::stereoViewingDistance() const
{
    return m_state.stereoViewingDistance;
}

std::optional<StereoDepthCoding> BackendOutput::stereoDepthCoding() const
{
    const auto mode = m_state.currentMode;
    if (!mode || !(mode->flags() & (OutputModeline::Flag::Stereo3DLDepth | OutputModeline::Flag::Stereo3DLDepthGraphics))) {
        return std::nullopt;
    }
    return StereoDepthCoding(mode->size(), physicalSize(), m_state.stereoViewingDistance);
}

bool BackendOutput::isStereoPair() const
{
    return m_state.stereoPairMode != StereoPairMode::None && !m_state.stereoPartner.isEmpty();
}

bool BackendOutput::detectedDdcCi() const
{
    return m_state.detectedDdcCi;
}

bool BackendOutput::allowDdcCi() const
{
    return m_state.allowDdcCi;
}

uint32_t BackendOutput::maxBitsPerColor() const
{
    return m_state.maxBitsPerColor;
}

BackendOutput::BpcRange BackendOutput::bitsPerColorRange() const
{
    return m_information.bitsPerColorRange;
}

std::optional<uint32_t> BackendOutput::automaticMaxBitsPerColorLimit() const
{
    return m_state.automaticMaxBitsPerColorLimit;
}

BackendOutput::EdrPolicy BackendOutput::edrPolicy() const
{
    return m_state.edrPolicy;
}

double BackendOutput::sharpnessSetting() const
{
    return m_state.sharpnessSetting;
}

void BackendOutput::setAutoRotateAvailable(bool isAvailable)
{
}

void BackendOutput::setAutoBrightnessAvailable(bool isAvailable)
{
}

std::optional<uint32_t> BackendOutput::minVrrRefreshRateHz() const
{
    return m_information.minVrrRefreshRateHz;
}

bool BackendOutput::presentAsync(OutputLayer *layer, std::optional<std::chrono::nanoseconds> allowedVrrDelay)
{
    return false;
}

void BackendOutput::repairPresentation()
{
}

const std::shared_ptr<ColorDescription> &BackendOutput::blendingColor() const
{
    return m_state.blendingColor;
}

const std::shared_ptr<ColorDescription> &BackendOutput::layerBlendingColor() const
{
    return m_state.layerBlendingColor;
}

uint32_t BackendOutput::priority() const
{
    return m_state.priority;
}

double BackendOutput::scaleSetting() const
{
    return m_state.scaleSetting;
}

HeadsetView BackendOutput::headsetView() const
{
    return m_state.headsetView;
}

QPoint BackendOutput::deviceOffset() const
{
    return m_state.deviceOffset;
}

// TODO move these quirks to libdisplay-info?
static const std::array s_brokenDdcCi = {
    std::make_pair(QByteArrayLiteral("SAM"), QByteArrayLiteral("Odyssey G5")),
    std::make_pair(QByteArrayLiteral("SAM"), QByteArrayLiteral("LS24D60xU")),
};

bool BackendOutput::isDdcCiKnownBroken() const
{
    return m_information.edid.isValid() && std::ranges::any_of(s_brokenDdcCi, [this](const auto &pair) {
        return m_information.edid.eisaId() == pair.first
            && m_information.edid.monitorName() == pair.second;
    });
}

bool BackendOutput::recommendsOverlayUse() const
{
    return true;
}

const AutoBrightnessCurve &BackendOutput::autoBrightnessCurve() const
{
    return m_state.autoBrightnessCurve;
}

bool BackendOutput::automaticBrightness() const
{
    return m_state.automaticBrightness;
}

BackendOutput::BrightnessReason BackendOutput::lastBrightnessAdjustmentReason() const
{
    return m_state.lastBrightnessAdjustmentReason;
}

QList<CustomModeDefinition> BackendOutput::customModes() const
{
    return m_state.customModes;
}

bool BackendOutput::anaglyph() const
{
    return m_state.anaglyph;
}

bool BackendOutput::otherStereoFormats() const
{
    return m_state.otherStereoFormats;
}

bool BackendOutput::stereoGlasses() const
{
    return m_state.stereoGlasses;
}

QSize BackendOutput::transmissionSize() const
{
    return m_state.transmissionSize;
}

QSize BackendOutput::transmissionBound() const
{
    return m_information.transmissionBound;
}

QSize BackendOutput::transmissionSent() const
{
    return m_transmissionSent;
}

void BackendOutput::setTransmissionSent(const QSize &size)
{
    if (m_transmissionSent != size) {
        m_transmissionSent = size;
        Q_EMIT transmissionSentChanged();
    }
}

bool BackendOutput::automaticMode() const
{
    return m_state.automaticMode;
}

double BackendOutput::colorIntensity() const
{
    return m_state.colorIntensity;
}

std::shared_ptr<OutputMode> BackendOutput::automaticVirtualMode(QList<std::shared_ptr<OutputMode>> &modes, const QList<BackendOutput *> &outputs, const QString &replicationSource,
                                                                const HeadsetView &view) const
{
    using Flag = OutputModeline::Flag;
    if (!isSplitEyeDisplay() || m_information.transmissionBound.isEmpty() || modes.isEmpty()) {
        return nullptr;
    }
    // the panel's own size per eye while it shows its own desktop; the replicated screen's desktop size while it
    // replicates one
    QSize eye(m_information.transmissionBound.width() / 2, m_information.transmissionBound.height());
    if (!replicationSource.isEmpty() && view.mode == HeadsetView::Mode::Fit) {
        const auto source = std::ranges::find_if(outputs, [&replicationSource](BackendOutput *output) {
            return output->uuid() == replicationSource;
        });
        if (source != outputs.end() && !(*source)->viewSize().isEmpty()) {
            eye = (*source)->viewSize();
        }
    }
    const uint32_t refresh = m_information.initialVirtualMode ? m_information.initialVirtualMode->refreshRate() : modes.front()->refreshRate();
    const OutputModeline wanted(QSize(eye.width() * 2, eye.height()), refresh, Flag::VirtualStereo | Flag::Stereo3DSideBySideHalf);
    if (auto mode = wanted.match(modes)) {
        return mode;
    }
    if (wanted.size().width() > 16384 || wanted.size().height() > 16384) {
        return nullptr;
    }
    // a screen of the computer whose size the list did not have when the panel came: its two modes join the list
    auto mode = std::make_shared<OutputMode>(wanted);
    modes.push_back(mode);
    const OutputModeline plain(eye, refresh, OutputModeline::Flags());
    if (!plain.match(modes)) {
        modes.push_back(std::make_shared<OutputMode>(plain));
    }
    return mode;
}

uint32_t BackendOutput::abmLevel() const
{
    return m_state.abmLevel;
}

} // namespace KWin

#include "moc_backendoutput.cpp"
