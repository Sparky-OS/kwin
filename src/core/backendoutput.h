/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2025 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "headsetview.h"

#include "output.h"
#include "stereodepthcoding.h"

class QJsonArray;

namespace KWin
{

class RenderLoop;
class OutputConfiguration;
class ColorTransformation;
class IccProfile;
class OutputChangeSet;
class BrightnessDevice;
class OutputFrame;
class OutputLayer;
struct VirtualOutputProperties;

class KWIN_EXPORT AutoBrightnessCurve
{
public:
    AutoBrightnessCurve();

    /**
     * Returns the brightness value for the given @a lux light sensor reading.
     */
    double sample(double lux) const;
    /**
     * Adjusts the curve making it report the given @a brightness for the specified @a lux light sensor reading.
     * NOTE this may affect other sensor readings as well, for example to keep the curve monotonic
     */
    void adjust(double brightness, double lux);

    QJsonArray toArray() const;
    static std::optional<AutoBrightnessCurve> fromArray(const QJsonArray &array);

private:
    static constexpr size_t s_controlPointCount = 11;
    // brightness in lux. First value is 0% brightness, last is 100%
    std::array<double, s_controlPointCount> m_luxAtBrightness;
};

class KWIN_EXPORT BackendOutput : public QObject
{
    Q_OBJECT

public:
    enum class DpmsMode {
        On,
        TurningOff,
        Off,
    };
    Q_ENUM(DpmsMode)

    enum class Capability : uint {
        Dpms = 1,
        Overscan = 1 << 1,
        Vrr = 1 << 2,
        RgbRange = 1 << 3,
        HighDynamicRange = 1 << 4,
        WideColorGamut = 1 << 5,
        AutoRotation = 1 << 6,
        IccProfile = 1 << 7,
        Tearing = 1 << 8,
        BrightnessControl = 1 << 9,
        BuiltInColorProfile = 1 << 10,
        DdcCi = 1 << 11,
        MaxBitsPerColor = 1 << 12,
        Edr = 1 << 13,
        SharpnessControl = 1 << 14,
        CustomModes = 1 << 15,
        AutomaticBrightness = 1 << 16,
        HdrIccProfile = 1 << 17,
        AbmLevel = 1 << 18,
        VirtualStereo = 1 << 19,
        StereoSwapEyes = 1 << 20,
        Ized3dOptions = 1 << 21,
        SideBySideFullTiming = 1 << 22,
        StereoDepth = 1 << 23,
        StereoGlasses = 1 << 24,
        TransmissionSize = 1 << 25,
        AutomaticMode = 1 << 26,
        // row 687: KWin applies the output's colour intensity (its OpenGL output pass)
        ColorIntensity = 1 << 27,
    };
    Q_DECLARE_FLAGS(Capabilities, Capability)

    enum class SubPixel {
        Unknown,
        None,
        Horizontal_RGB,
        Horizontal_BGR,
        Vertical_RGB,
        Vertical_BGR,
    };
    Q_ENUM(SubPixel)

    enum class RgbRange {
        Automatic = 0,
        Full = 1,
        Limited = 2,
    };
    Q_ENUM(RgbRange)

    enum class AutoRotationPolicy {
        Never = 0,
        InTabletMode,
        Always,
    };
    Q_ENUM(AutoRotationPolicy);
    enum class ColorProfileSource {
        sRGB = 0,
        ICC,
        EDID,
    };
    enum class ColorPowerTradeoff {
        PreferEfficiency = 0,
        PreferAccuracy,
    };
    Q_ENUM(ColorPowerTradeoff);

    enum class EdrPolicy {
        Never = 0,
        Always,
    };
    Q_ENUM(EdrPolicy);

    enum class BrightnessReason {
        ManualAdjustment,
        AutomaticBrightness,
    };
    Q_ENUM(BrightnessReason);

    explicit BackendOutput();
    ~BackendOutput() override;

    void ref();
    void unref();

    /**
     * Returns a short identifiable name of this output.
     */
    QString name() const;

    /**
     * Returns the identifying uuid of this output.
     * NOTE that this is set by the output configuration store, and
     * can potentially change on hotplug events, because displays are terrible
     */
    QString uuid() const;

    /**
     * Returns @c true if the output is enabled; otherwise returns @c false.
     */
    bool isEnabled() const;

    /**
     * Returns the position setting of this output
     */
    QPoint position() const;

    /**
     * Returns the approximate vertical refresh rate of this output, in mHz.
     */
    uint32_t refreshRate() const;

    /**
     * Returns whether this output is connected through an internal connector,
     * e.g. LVDS, or eDP.
     */
    bool isInternal() const;

    /**
     * Returns @c true if the output sends separate images to the viewer's eyes.
     */
    virtual bool hasStereoEyes() const;
    /**
     * Set while this output shows the eyes of another output's scene by copying them (see
     * StereoEyePair): the picture then holds the pointer and any overlay already, so the
     * output uses its primary plane only, as an output with stereo eyes does.
     */
    void setReplicatesEyes(bool replicates);
    bool replicatesEyes() const;

    /**
     * Returns whether the next frame-sequential refresh is the first eye of a pair.
     * Non-frame-sequential outputs always need their normal rendering path.
     */
    virtual bool frameSequentialNeedsNewFrame() const;

    /**
     * Returns the ratio between physical pixels and logical pixels.
     */
    qreal scale() const;

    /**
     * Returns the non-rotated physical size of this output, in millimeters.
     */
    QSize physicalSize() const;

    /** Returns the resolution of the output.  */
    QSize pixelSize() const;
    QSize modeSize() const;
    QSize viewSize() const;
    QSize viewSizeForMode(const OutputModeline &mode) const;
    bool isSplitEyeDisplay() const;
    std::optional<OutputModeline> initialVirtualMode() const;

    QString eisaId() const;

    /**
     * Returns the manufacturer of the screen.
     */
    QString manufacturer() const;
    /**
     * Returns the model of the screen.
     */
    QString model() const;
    /**
     * Returns the serial number of the screen.
     */
    QString serialNumber() const;

    /**
     * Returns the RenderLoop for this output. If the platform does not support per screen
     * rendering, all outputs will share the same render loop.
     * FIXME: remove this and decouple RenderLoop from Output
     */
    virtual RenderLoop *renderLoop() const = 0;

    OutputTransform transform() const;
    /**
     * The transform that the user has configured, and which doesn't get changed
     * by automatic rotation
     */
    OutputTransform manualTransform() const;
    QSize orientateSize(const QSize &size) const;

    virtual void applyChanges(const OutputConfiguration &config);

    SubPixel subPixel() const;
    QString description() const;
    Capabilities capabilities() const;
    const Edid &edid() const;
    QList<std::shared_ptr<OutputMode>> modes() const;
    std::shared_ptr<OutputMode> currentMode() const;
    OutputModeline desiredMode() const;
    DpmsMode dpmsMode() const;

    uint32_t overscan() const;

    VrrPolicy vrrPolicy() const;
    RgbRange rgbRange() const;

    bool isPlaceholder() const;
    bool isNetworked() const;
    /**
     * A network screen that is not split into eyes: it offers the 3D formats and the eye swap of a monitor.
     */
    bool offersNetworkFormats() const;
    /**
     * The 2D modes of @p modes with the format twins a network screen offers for the given switches.
     */
    static QList<std::shared_ptr<OutputMode>> withNetworkFormatModes(const QList<std::shared_ptr<OutputMode>> &modes, bool anaglyph, bool otherStereoFormats);
    bool isNonDesktop() const;
    OutputTransform panelOrientation() const;
    bool wideColorGamut() const;
    bool highDynamicRange() const;
    uint32_t referenceLuminance() const;
    AutoRotationPolicy autoRotationPolicy() const;
    std::shared_ptr<IccProfile> iccProfile() const;
    QString iccProfilePath() const;
    QString hdrIccProfilePath() const;
    /**
     * @returns the mst path of this output. Is empty if invalid
     */
    QByteArray mstPath() const;

    virtual void setChannelFactors(const QVector3D &rgb);

    // these values are advertised by the output,
    // and not configurable by the user
    std::optional<double> advertisedMaxPeakBrightness() const;
    std::optional<double> advertisedMaxAverageBrightness() const;
    double advertisedMinBrightness() const;
    // these are the configured values from the user
    std::optional<double> maxPeakBrightnessOverride() const;
    std::optional<double> maxAverageBrightnessOverride() const;
    std::optional<double> minBrightnessOverride() const;

    double sdrGamutWideness() const;
    ColorProfileSource colorProfileSource() const;
    ColorProfileSource hdrColorProfileSource() const;

    double brightnessSetting() const;
    std::optional<double> currentBrightness() const;
    double currentDimming() const;
    double artificialHdrHeadroom() const;
    double maxPossibleArtificialHdrHeadroom() const;
    double dimming() const;

    bool detectedDdcCi() const;
    bool allowDdcCi() const;
    bool isDdcCiKnownBroken() const;

    BrightnessDevice *brightnessDevice() const;
    virtual void unsetBrightnessDevice();
    bool allowSdrSoftwareBrightness() const;

    ColorPowerTradeoff colorPowerTradeoff() const;
    QString replicationSource() const;
    QString stereoPartner() const;
    StereoPairMode stereoPairMode() const;
    StereoPairRole stereoPairRole() const;
    StereoPairReflection stereoPairReflection() const;
    bool isStereoPair() const;
    bool stereoSwapEyes() const;
    Ized3dMode ized3dMode() const;
    Ized3dTransfer ized3dTransfer() const;
    SideBySideFullTiming sideBySideFullTiming() const;
    StereoDepthSource stereoDepthSource() const;
    /**
     * The viewer's distance from the screen in centimetres for the 3D metadata of a picture
     * and depth mode, 0 to derive it from the display's size.
     */
    uint32_t stereoViewingDistance() const;
    /**
     * How the depth picture of the current mode is coded, when it is a picture and depth mode.
     */
    std::optional<StereoDepthCoding> stereoDepthCoding() const;
    uint32_t maxBitsPerColor() const;
    struct BpcRange
    {
        uint32_t min = 0;
        uint32_t max = 0;
        auto operator<=>(const BpcRange &) const = default;
    };
    BpcRange bitsPerColorRange() const;
    std::optional<uint32_t> automaticMaxBitsPerColorLimit() const;
    EdrPolicy edrPolicy() const;
    std::optional<uint32_t> minVrrRefreshRateHz() const;
    double sharpnessSetting() const;

    virtual void setAutoRotateAvailable(bool isAvailable);
    virtual void setAutoBrightnessAvailable(bool isAvailable);

    virtual bool presentAsync(OutputLayer *layer, std::optional<std::chrono::nanoseconds> allowedVrrDelay);
    virtual bool testPresentation(const std::shared_ptr<OutputFrame> &frame) = 0;
    virtual bool present(const QList<OutputLayer *> &layersToUpdate, const std::shared_ptr<OutputFrame> &frame) = 0;
    virtual void repairPresentation();

    /**
     * Can be used by the backend to suggest the compositor (not) to
     * use overlay planes, to avoid driver issues
     */
    virtual bool recommendsOverlayUse() const;

    /**
     * The color space in which the scene is blended
     */
    const std::shared_ptr<ColorDescription> &blendingColor() const;
    /**
     * The color space in which output layers are blended.
     * Note that this may be different from blendingColor.
     */
    const std::shared_ptr<ColorDescription> &layerBlendingColor() const;
    /**
     * The color space that is sent to the output, after blending
     * has happened. May be different from layerBlendingColor.
     */
    const std::shared_ptr<ColorDescription> &colorDescription() const;

    uint32_t priority() const;
    const AutoBrightnessCurve &autoBrightnessCurve() const;
    bool automaticBrightness() const;
    BrightnessReason lastBrightnessAdjustmentReason() const;
    QList<CustomModeDefinition> customModes() const;

    /**
     * The setting for the scale factor, which may differ from scale
     * if the screen is mirrored
     */
    double scaleSetting() const;

    /**
     * The offset at which the screen contents should be rendered,
     * used for creating black bars while mirroring.
     */
    QPoint deviceOffset() const;
    HeadsetView headsetView() const;

    bool anaglyph() const;
    bool otherStereoFormats() const;
    /**
     * USB-C 3D glasses that show a picture two eyes wide as two eyes: a 2D mode of that shape
     * comes up as its side by side (full) twin when no saved mode fits. On by default for the
     * glasses the output configuration store knows by their EDID, off for every other output.
     */
    bool stereoGlasses() const;
    /**
     * Row 1034: an output whose picture is sent over a link (a phone's or a headset's split-eye screen) has a
     * transmission size beside its mode: the size of the whole picture sent, both eyes, empty for automatic.
     * Automatic sends the picture at its own size, scaled down by one factor to fit transmissionBound().
     */
    QSize transmissionSize() const;
    /**
     * The largest picture the device at the other end shows, as the client that made the output declared it.
     */
    QSize transmissionBound() const;
    /**
     * The size the output's own stream sends now, empty while nothing is sent.
     */
    QSize transmissionSent() const;
    void setTransmissionSent(const QSize &size);
    /**
     * Whether the compositor chooses the output's mode itself: the device's own size while it shows its own
     * desktop, the replicated screen's size while it replicates one. Off, the mode is the one the person chose.
     */
    bool automaticMode() const;
    /**
     * The mode automatic mode takes among @a modes for a replication source @a replicationSource (empty: none),
     * the source found among @a outputs; a mode of the source's size is made when the list has none. The source's
     * size is taken only in the Fit view of @a view: the full-height and zoom views the person chose show part of the
     * source at the panel's own size, so the panel keeps its own size per eye for them.
     */
    std::shared_ptr<OutputMode> automaticVirtualMode(QList<std::shared_ptr<OutputMode>> &modes, const QList<BackendOutput *> &outputs, const QString &replicationSource,
                                                     const HeadsetView &view) const;
    uint32_t abmLevel() const;
    /**
     * How intense the colours of everything shown on this output are: 1 is the picture as it is, 0 grey, above 1
     * more intense. Applied once at the output, after the scene, in each eye alike; greys, hue and lightness are kept.
     */
    double colorIntensity() const;

Q_SIGNALS:
    /**
     * This signal is emitted when the position of this output has changed.
     */
    void positionChanged();
    /**
     * This signal is emitted when the output has been enabled or disabled.
     */
    void enabledChanged();
    /**
     * This signal is emitted when the device pixel ratio of the output has changed.
     */
    void scaleChanged();
    /**
     * This signal is emitted when the scale setting of the output has changed
     */
    void scaleSettingChanged();
    void deviceOffsetChanged();
    void headsetViewChanged();

    /**
     * Notifies that the output is about to change configuration based on a
     * user interaction.
     *
     * Be it because it gets a transformation or moved around.
     *
     * Only to be used for effects
     */
    void aboutToChange(OutputChangeSet *changeSet);

    /**
     * Notifies that the output changed based on a user interaction.
     *
     * Be it because it gets a transformation or moved around.
     *
     * Only to be used for effects
     */
    void changed();

    void currentModeChanged();
    void modesChanged();
    void transformChanged();
    void dpmsModeChanged();
    void capabilitiesChanged();
    void overscanChanged();
    void vrrPolicyChanged();
    void rgbRangeChanged();
    void wideColorGamutChanged();
    void referenceLuminanceChanged();
    void highDynamicRangeChanged();
    void autoRotationPolicyChanged();
    void iccProfileChanged();
    void iccProfilePathChanged();
    void brightnessMetadataChanged();
    void sdrGamutWidenessChanged();
    void colorDescriptionChanged();
    void blendingColorChanged();
    void colorProfileSourceChanged();
    void brightnessChanged();
    void colorPowerTradeoffChanged();
    void dimmingChanged();
    void uuidChanged();
    void replicationSourceChanged();
    void stereoPairChanged();
    void stereoSwapEyesChanged();
    void ized3dOptionsChanged();
    void sideBySideFullTimingChanged();
    void stereoDepthChanged();
    void allowDdcCiChanged();
    void maxBitsPerColorChanged();
    void edrPolicyChanged();
    void sharpnessChanged();
    void priorityChanged();
    void automaticBrightnessChanged();
    void hdrIccProfilePathChanged();
    void hdrColorProfileSourceChanged();
    void stereoFormatsChanged();
    void stereoGlassesChanged();
    void transmissionSizeChanged();
    void transmissionSentChanged();
    void automaticModeChanged();
    void abmLevelChanged();
    void colorIntensityChanged();

protected:
    bool m_replicatesEyes = false;
    struct Information
    {
        QString name;
        QString manufacturer;
        QString model;
        QString serialNumber;
        QString eisaId;
        QSize physicalSize;
        Edid edid;
        SubPixel subPixel = SubPixel::Unknown;
        Capabilities capabilities;
        OutputTransform panelOrientation = OutputTransform::Normal;
        bool internal = false;
        bool placeholder = false;
        bool nonDesktop = false;
        bool networked = false;
        QByteArray mstPath;
        std::optional<double> maxPeakBrightness;
        std::optional<double> maxAverageBrightness;
        double minBrightness = 0;
        BpcRange bitsPerColorRange;
        std::optional<uint32_t> minVrrRefreshRateHz;
        bool splitEyeDisplay = false;
        std::optional<OutputModeline> initialVirtualMode;
        QSize transmissionBound;
    };

    struct State
    {
        QPoint position;
        qreal scale = 1;
        OutputTransform transform = OutputTransform::Normal;
        OutputTransform manualTransform = OutputTransform::Normal;
        QList<std::shared_ptr<OutputMode>> modes;
        std::shared_ptr<OutputMode> currentMode;
        OutputModeline desiredMode;
        DpmsMode dpmsMode = DpmsMode::On;
        SubPixel subPixel = SubPixel::Unknown;
        bool enabled = false;
        uint32_t overscan = 0;
        RgbRange rgbRange = RgbRange::Automatic;
        bool wideColorGamut = false;
        bool highDynamicRange = false;
        uint32_t referenceLuminance = 200;
        AutoRotationPolicy autoRotatePolicy = AutoRotationPolicy::InTabletMode;
        QString iccProfilePath;
        std::shared_ptr<IccProfile> iccProfile;
        QString hdrIccProfilePath;
        std::shared_ptr<IccProfile> hdrIccProfile;
        ColorProfileSource colorProfileSource = ColorProfileSource::sRGB;
        ColorProfileSource hdrColorProfileSource = ColorProfileSource::EDID;
        // color description without night light applied
        std::shared_ptr<ColorDescription> originalColorDescription = ColorDescription::sRGB;
        std::shared_ptr<ColorDescription> colorDescription = ColorDescription::sRGB;
        std::shared_ptr<ColorDescription> blendingColor = ColorDescription::sRGB;
        std::shared_ptr<ColorDescription> layerBlendingColor = ColorDescription::sRGB;
        std::optional<double> maxPeakBrightnessOverride;
        std::optional<double> maxAverageBrightnessOverride;
        std::optional<double> minBrightnessOverride;
        double sdrGamutWideness = 0;
        VrrPolicy vrrPolicy = VrrPolicy::Automatic;
        /// the desired brightness level as set by the user
        double brightnessSetting = 1.0;
        /// the actually applied brightness level
        std::optional<double> currentBrightness;
        double currentDimming = 1.0;
        bool allowSdrSoftwareBrightness = true;
        /// how much HDR headroom is created by increasing the backlight beyond the user setting
        double artificialHdrHeadroom = 1.0;
        double maxPossibleArtificialHdrHeadroom = 1.0;
        ColorPowerTradeoff colorPowerTradeoff = ColorPowerTradeoff::PreferAccuracy;
        double dimming = 1.0;
        BrightnessDevice *brightnessDevice = nullptr;
        QString uuid;
        QString replicationSource;
        QString stereoPartner;
        StereoPairMode stereoPairMode = StereoPairMode::None;
        StereoPairRole stereoPairRole = StereoPairRole::Left;
        StereoPairReflection stereoPairReflection = StereoPairReflection::None;
        bool stereoSwapEyes = false;
        Ized3dMode ized3dMode = Ized3dMode::CF;
        Ized3dTransfer ized3dTransfer = Ized3dTransfer::Linear;
        SideBySideFullTiming sideBySideFullTiming = SideBySideFullTiming::WholeLineDoubled;
        StereoDepthSource stereoDepthSource = StereoDepthSource::DesktopAndContent;
        uint32_t stereoViewingDistance = 0;
        bool detectedDdcCi = false;
        bool allowDdcCi = true;
        uint32_t maxBitsPerColor = 0;
        std::optional<uint32_t> automaticMaxBitsPerColorLimit;
        EdrPolicy edrPolicy = EdrPolicy::Always;
        double sharpnessSetting = 0;
        uint32_t priority = 0;
        QList<CustomModeDefinition> customModes;
        double scaleSetting = 1;
        QPoint deviceOffset;
        bool automaticBrightness = false;
        AutoBrightnessCurve autoBrightnessCurve;
        BrightnessReason lastBrightnessAdjustmentReason = BrightnessReason::ManualAdjustment;
        uint32_t abmLevel = 0;
        bool anaglyph = false;
        bool otherStereoFormats = false;
        bool stereoGlasses = false;
        HeadsetView headsetView;
        QSize transmissionSize;
        bool automaticMode = false;
        // row 687: a float, in the tail padding after automaticMode, so State keeps its size
        float colorIntensity = 1.0f;
    };

    void setInformation(const Information &information);
    void initializeVirtualOutput(const VirtualOutputProperties &properties);
    void setState(const State &state);

    State m_state;
    Information m_information;
    QSize m_transmissionSent;
    int m_refCount = 1;
};

}

Q_DECLARE_OPERATORS_FOR_FLAGS(KWin::BackendOutput::Capabilities)
