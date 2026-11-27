/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2019 Roman Gilg <subdiff@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include <kwin_export.h>

#include "core/rect.h"
#include "core/region.h"
#include "renderloop.h"
#include "utils/edid.h"

#include <QDebug>
#include <QList>
#include <QMatrix4x4>
#include <QObject>
#include <QSize>
#include <QString>
#include <QUuid>

class TestXdgOutput;
class TestWaylandOutput;

namespace KWin
{

class BackendOutput;
class OutputChangeSet;
class OutputMode;
struct CustomModeDefinition;

/**
 * The OutputTransform type is used to describe the transform applied to the output content.
 */
class KWIN_EXPORT OutputTransform
{
public:
    enum Kind {
        Normal = 0, // no rotation
        Rotate90 = 1, // rotate 90 degrees counterclockwise
        Rotate180 = 2, // rotate 180 degrees counterclockwise
        Rotate270 = 3, // rotate 270 degrees counterclockwise
        FlipX = 4, // mirror horizontally
        FlipX90 = 5, // mirror horizontally, then rotate 90 degrees counterclockwise
        FlipX180 = 6, // mirror horizontally, then rotate 180 degrees counterclockwise
        FlipX270 = 7, // mirror horizontally, then rotate 270 degrees counterclockwise
        FlipY = FlipX180, // mirror vertically
        FlipY90 = FlipX270, // mirror vertically, then rotate 90 degrees counterclockwise
        FlipY180 = FlipX, // mirror vertically, then rotate 180 degrees counterclockwise
        FlipY270 = FlipX90, // mirror vertically, then rotate 270 degrees counterclockwise
    };

    OutputTransform() = default;
    OutputTransform(Kind kind)
        : m_kind(kind)
    {
    }

    auto operator<=>(const OutputTransform &other) const = default;

    /**
     * Returns the transform kind.
     */
    Kind kind() const;

    /**
     * Returns the inverse transform. The inverse transform can be used for mapping between
     * surface and buffer coordinate systems.
     */
    OutputTransform inverted() const;

    /**
     * Applies the output transform to the given @a size.
     */
    QSizeF map(const QSizeF &size) const;
    QSize map(const QSize &size) const;

    /**
     * Applies the output transform to the given @a rect within a buffer with dimensions @a bounds.
     */
    RectF map(const RectF &rect, const QSizeF &bounds) const;
    Rect map(const Rect &rect, const QSize &bounds) const;

    /**
     * Applies the output transform to the given @a point.
     */
    QPointF map(const QPointF &point, const QSizeF &bounds) const;
    QPoint map(const QPoint &point, const QSize &bounds) const;

    /**
     * Applies the output transform to the given @a region
     */
    Region map(const Region &region, const QSize &bounds) const;

    /**
     * Returns an output transform that is equivalent to applying this transform and @a other
     * transform sequentially.
     */
    OutputTransform combine(OutputTransform other) const;

    /**
     * Returns the matrix corresponding to this output transform.
     */
    QMatrix4x4 toMatrix() const;

private:
    Kind m_kind = Kind::Normal;
};

class KWIN_EXPORT OutputModeline
{
public:
    enum class Flag : uint {
        Preferred = 0x1,
        Generated = 0x2,
        Custom = 0x8,
        ReducedBlanking = 0x10,
        // HDMI 1.4 3D structures a mode is sent in; a 3D mode is only ever the user's choice
        Stereo3DSideBySideHalf = 0x20,
        Stereo3DTopAndBottom = 0x40,
        Stereo3DFramePacking = 0x80,
        Stereo3DSideBySideFull = 0x100,
        Stereo3DAnaglyphModern = 0x200,
        Stereo3DAnaglyphCrt = 0x400,
        Stereo3DRowsLeftFirst = 0x800,
        Stereo3DRowsRightFirst = 0x1000,
        Stereo3DColumnsLeftFirst = 0x2000,
        Stereo3DColumnsRightFirst = 0x4000,
        Stereo3DCheckerboardLeftFirst = 0x8000,
        Stereo3DCheckerboardRightFirst = 0x10000,
        VirtualStereo = 0x20000,
        // one eye per refresh of the base timing, alternating; twins of 2D modes at 100 Hz or more
        Stereo3DSequentialLeftFirst = 0x40000,
        Stereo3DSequentialRightFirst = 0x80000,
        // the other HDMI 1.4a 3D structures (Appendix H): the eyes field by field and line by
        // line, and the left eye's picture with its depth, alone or with graphics and their depth
        Stereo3DFieldAlternative = 0x100000,
        Stereo3DLineAlternative = 0x200000,
        Stereo3DLDepth = 0x400000,
        Stereo3DLDepthGraphics = 0x800000,
        // DisplayPort's own frame sequential stereo: the kernel sends one eye per frame of the
        // mode's 2D timing, left eye first, and tells the display which eye each frame carries;
        // a display 3D mode when the display declares it, else a twin of a 2D mode at 100 Hz or more
        Stereo3DSequentialDisplayPort = 0x1000000,
        Interlaced = 0x2000000,
    };
    Q_DECLARE_FLAGS(Flags, Flag)

    inline static constexpr Flags AllStereo3D = Flags(Flag::Stereo3DSideBySideHalf)
        | Flag::Stereo3DTopAndBottom
        | Flag::Stereo3DFramePacking
        | Flag::Stereo3DSideBySideFull
        | Flag::Stereo3DAnaglyphModern
        | Flag::Stereo3DAnaglyphCrt
        | Flag::Stereo3DRowsLeftFirst
        | Flag::Stereo3DRowsRightFirst
        | Flag::Stereo3DColumnsLeftFirst
        | Flag::Stereo3DColumnsRightFirst
        | Flag::Stereo3DCheckerboardLeftFirst
        | Flag::Stereo3DCheckerboardRightFirst
        | Flag::Stereo3DSequentialLeftFirst
        | Flag::Stereo3DSequentialRightFirst
        | Flag::Stereo3DFieldAlternative
        | Flag::Stereo3DLineAlternative
        | Flag::Stereo3DLDepth
        | Flag::Stereo3DLDepthGraphics
        | Flag::Stereo3DSequentialDisplayPort;

    OutputModeline();
    OutputModeline(const QSize &size, uint32_t refreshRate, Flags flags = {});

    bool operator==(const OutputModeline &other) const = default;
    bool operator!=(const OutputModeline &other) const = default;

    bool isEmpty() const;
    QSize size() const;
    uint32_t refreshRate() const;
    QString name() const;
    Flags flags() const;

    std::shared_ptr<OutputMode> match(const QList<std::shared_ptr<OutputMode>> &modes) const;
    std::optional<CustomModeDefinition> match(const QList<CustomModeDefinition> &definitions) const;

    static OutputModeline custom(const CustomModeDefinition &definition);

private:
    QSize m_size;
    uint32_t m_refreshRate;
    Flags m_flags;
};

/**
 * Whether a 2D mode is two eyes wide, as the side by side mode of USB-C 3D glasses is (3840x1080:
 * the left half to the left eye, the right half to the right eye). Each half then has the aspect
 * ratio of an ordinary picture, 4:3 to 18:9; an ultrawide 21:9 mode is not two eyes wide.
 */
KWIN_EXPORT bool isTwoEyesWide(const QSize &size);

class KWIN_EXPORT OutputMode
{
public:
    explicit OutputMode(const OutputModeline &modeline);
    virtual ~OutputMode() = default;

    QSize size() const;
    uint32_t refreshRate() const;
    QString name() const;
    OutputModeline::Flags flags() const;
    OutputModeline modeline() const;

    bool isRemoved() const;
    void setRemoved();

private:
    const OutputModeline m_modeline;
    bool m_removed = false;
};

enum class StereoPairMode {
    None,
    DualProjection,
    MirrorRig,
    Ized3d,
};

enum class Ized3dMode {
    CF,
    CFL,
    BlackWhiteCFL,
    LeftRightCFL,
    Interlaced,
    Checkerboard,
};

enum class Ized3dTransfer {
    Linear,
    Encoded,
};

/**
 * How a side by side (full) 3D mode is timed: with the whole line doubled, blanking included,
 * as HDMI 1.4a, Appendix H, Figure H-4 does, or with the 2D horizontal blanking kept, as
 * NVIDIA's driver does. The picture is the same; the signal and the pixel clock differ.
 */
enum class SideBySideFullTiming {
    WholeLineDoubled,
    BlankingKept,
};

/**
 * What the depth picture of a picture and depth 3D mode (L + depth, L + depth + graphics +
 * graphics-depth) shows: everything at the screen's depth, the desktop's depth levels with
 * 3D content at the level of its window, or the desktop's levels and the depth of 3D content
 * estimated from its two views.
 */
enum class StereoDepthSource {
    Flat,
    Desktop,
    DesktopAndContent,
};

/**
 * The pictures of the HDMI 1.4a picture and depth structures, in the order they are sent: the
 * left eye's picture and its depth (L + depth, Appendix H, Figure H-5), then graphics and
 * their depth (L + depth + graphics + graphics-depth, Figure H-6).
 */
enum class StereoPlane {
    Picture,
    Depth,
    Graphics,
    GraphicsDepth,
};

enum class StereoPairRole {
    Left,
    Right,
    Back,
    Front,
};

enum class StereoPairReflection {
    None,
    Horizontal,
    Vertical,
};

// TODO: Replace it with the OutputModeline type.
struct CustomModeDefinition
{
    QSize size;
    uint32_t refreshRate;
    OutputModeline::Flags flags;
};

/*!
 * \qmltype LogicalOutput
 * \inqmlmodule org.kde.kwin
 * \nativetype KWin::LogicalOutput
 *
 * \brief Generic output representation for window management purposes
 *
 * This type cannot be created from QML.
 */

/*!
 * \class KWin::LogicalOutput
 * \inmodule KWin
 * \inheaderfile core/output.h
 *
 * \brief Generic output representation for window management purposes
 */
class KWIN_EXPORT LogicalOutput : public QObject
{
    Q_OBJECT

    /*!
     * \qmlproperty Rect LogicalOutput::geometry
     *
     * Returns geometry of this output in device independent pixels
     */

    /*!
     * \property KWin::LogicalOutput::geometry
     *
     * Returns geometry of this output in device independent pixels
     */
    Q_PROPERTY(KWin::Rect geometry READ geometry NOTIFY geometryChanged)

    /*!
     * \qmlproperty real LogicalOutput::devicePixelRatio
     *
     * The ratio between physical pixels and logical pixels
     */

    /*!
     * \property KWin::LogicalOutput::devicePixelRatio
     *
     * The ratio between physical pixels and logical pixels
     */
    Q_PROPERTY(qreal devicePixelRatio READ scale NOTIFY scaleChanged)

    /*!
     * \qmlproperty string LogicalOutput::name
     *
     * A short identifiable name of this output
     */

    /*!
     * \property KWin::LogicalOutput::name
     *
     * A short identifiable name of this output
     */
    Q_PROPERTY(QString name READ name CONSTANT)

    /*!
     * \qmlproperty string LogicalOutput::manufacturer
     *
     * The name of this output's manufacturer
     */

    /*!
     * \property KWin::LogicalOutput::manufacturer
     *
     * The name of this output's manufacturer
     */
    Q_PROPERTY(QString manufacturer READ manufacturer CONSTANT)

    /*!
     * \qmlproperty string LogicalOutput::model
     *
     * The model name for this output
     */

    /*!
     * \property KWin::LogicalOutput::model
     *
     * The model name for this output
     */
    Q_PROPERTY(QString model READ model CONSTANT)

    /*!
     * \qmlproperty string LogicalOutput::serialNumber
     *
     * The serial number for this output
     */

    /*!
     * \property KWin::LogicalOutput::serialNumber
     *
     * The serial number for this output
     */
    Q_PROPERTY(QString serialNumber READ serialNumber CONSTANT)

public:
    explicit LogicalOutput(BackendOutput *backendOutput);
    ~LogicalOutput() override;

    void ref();

    void unref();

    /*!
     * Maps the specified \a rect from the global coordinate system to the output-local coords.
     */
    Rect mapFromGlobal(const Rect &rect) const;

    /*!
     * Maps the specified \a rect from the global coordinate system to the output-local coords.
     */
    RectF mapFromGlobal(const RectF &rect) const;

    /*!
     * Maps a \a rect in this output coordinates to the global coordinate system.
     */
    RectF mapToGlobal(const RectF &rect) const;

    /*!
     * Maps a \a region in this output coordinates to the global coordinate system.
     */
    Region mapToGlobal(const Region &region) const;

    /*!
     * \qmlmethod LogicalOutput::mapToGlobal(point pos)
     *
     * Maps a \a pos in this output coordinates to the global coordinate system.
     */

    /*!
     * Maps a \a pos in this output coordinates to the global coordinate system.
     */
    Q_INVOKABLE QPointF mapToGlobal(const QPointF &pos) const;

    /*!
     * \qmlmethod LogicalOutput::mapFromGlobal(point pos)
     *
     * Maps the specified \a pos from the global coordinate system to the output-local coords
     */

    /*!
     * Maps the specified \a pos from the global coordinate system to the output-local coords
     */
    Q_INVOKABLE QPointF mapFromGlobal(const QPointF &pos) const;

    QString name() const;
    QString description() const;
    QString manufacturer() const;
    QString model() const;
    QString serialNumber() const;
    QString uuid() const;

    Rect geometry() const;

    /*!
     * Returns geometry of this output in device independent pixels, without rounding
     */
    RectF geometryF() const;

    /*!
     * Equivalent to Rect(QPoint(0, 0), geometry().size())
     */
    Rect rect() const;

    /*!
     * Equivalent to RectF(QPointF(0, 0), geometryF().size())
     */
    RectF rectF() const;

    /*!
     * Returns the refresh rate of the output, in milli-Hertz
     */
    uint32_t refreshRate() const;

    /*!
     * Returns whether this output is connected through an internal connector,
     * e.g. LVDS, or eDP.
     */
    bool isInternal() const;

    /*!
     * Returns whether the output sends separate images to the viewer's eyes.
     */
    bool hasStereoEyes() const;

    /*!
     * Returns the ratio between physical pixels and logical pixels.
     */
    qreal scale() const;

    /*!
     * Returns the non-rotated physical size of this output, in millimeters.
     */
    QSize physicalSize() const;

    /*!
     * Returns the resolution of the output.
     */
    QSize pixelSize() const;

    /*!
     * Returns the native resolution of the output, unaffected by the output transform
     */
    QSize modeSize() const;

    /*!
     * Returns the output transform
     */
    OutputTransform transform() const;

    /*!
     * Orientates the \a size according to the current output transform
     */
    QSize orientateSize(const QSize &size) const;

    /*!
     * Returns \c true if this is a placeholder output; otherwise returns \c false.
     *
     * A placeholder output is created when there are no any physical outputs.
     */
    bool isPlaceholder() const;

    /*!
     * The color space in which the scene is blended
     */
    const std::shared_ptr<ColorDescription> &blendingColor() const;

    /*!
     * Returns the associated physical/backend output device
     */
    BackendOutput *backendOutput() const;

Q_SIGNALS:
    /*!
     * This signal is emitted when the geometry of this output has changed.
     */
    void geometryChanged();
    /*!
     * This signal is emitted when the device pixel ratio of the output has changed.
     */
    void scaleChanged();

    /*!
     * Notifies that the output is about to change configuration based on a
     * user interaction.
     *
     * Be it because it gets a transformation or moved around.
     *
     * Only to be used for effects
     */
    void aboutToChange(OutputChangeSet *changeSet);

    /*!
     * Notifies that the output changed based on a user interaction.
     *
     * Be it because it gets a transformation or moved around.
     *
     * Only to be used for effects
     */
    void changed();

    /*!
     * This signal is emitted when the blending color description changes
     */
    void blendingColorChanged();

    /*!
     * This signal is emitted when the output transform changes, e.g. the output gets rotated, etc
     */
    void transformChanged();

    /*!
     * This signal is emitted when either modeSize or refreshRate change
     */
    void currentModeChanged();

    void descriptionChanged();

protected:
    BackendOutput *const m_backendOutput;
    int m_refCount = 1;
    bool m_stereoReplicas = false;

    // only Workspace is meant to change these properties
    friend class Workspace;
    void setData(const QPoint logicalPosition, const QSize &modeSize,
                 uint32_t refreshRate, OutputTransform transform, double scale,
                 const QString &description);
    // and autotests... TODO make them integration tests instead!
    friend class ::TestXdgOutput;
    friend class ::TestWaylandOutput;
    void copyInfoFrom(BackendOutput *output);

    RectF m_geometry;
    QSize m_modeSize;
    uint32_t m_refreshRate = 60000;
    OutputTransform m_transform;
    double m_scale = 1.0;
    QString m_description;
};

inline Rect LogicalOutput::rect() const
{
    return Rect(QPoint(0, 0), geometry().size());
}

inline RectF LogicalOutput::rectF() const
{
    return RectF(QPointF(0, 0), geometryF().size());
}

KWIN_EXPORT QDebug operator<<(QDebug debug, const LogicalOutput *output);

} // namespace KWin

Q_DECLARE_OPERATORS_FOR_FLAGS(KWin::OutputModeline::Flags)
