/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2019 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/colorspace.h"
#include "kwin_export.h"

#include <QByteArray>
#include <QList>
#include <QSize>
#include <QVector2D>

namespace KWin
{

/**
 * Helper class that can be used for parsing EDID blobs.
 *
 * http://read.pudn.com/downloads110/ebook/456020/E-EDID%20Standard.pdf
 */
class KWIN_EXPORT Edid
{
public:
    Edid();
    explicit Edid(const void *data, uint32_t size);
    explicit Edid(QByteArrayView data);
    /**
     * for testing purpose, optionally overrides the identifier with the specified value
     */
    explicit Edid(QByteArrayView data, std::optional<QByteArrayView> identifierOverride);

    /**
     * Whether this instance of EDID is valid.
     */
    bool isValid() const;

    /**
     * Returns physical dimensions of the monitor, in millimeters.
     */
    QSize physicalSize() const;

    /**
     * Returns EISA ID of the manufacturer of the monitor.
     */
    QByteArray eisaId() const;

    /**
     * Returns the product name of the monitor.
     */
    QByteArray monitorName() const;

    /**
     * Returns the serial number of the monitor.
     */
    QByteArray serialNumber() const;

    /**
     * Returns the name of the vendor.
     */
    QByteArray vendor() const;

    /**
     * Returns the raw edid
     */
    QByteArray raw() const;

    /**
     * returns the vendor if included, the EISA ID if not
     */
    QString manufacturerString() const;

    /**
     * returns a string representing the monitor name
     * Can be a serial number or "unknown" if the name is empty
     */
    QString nameString() const;

    QString hash() const;

    std::optional<Colorimetry> defaultColorimetry() const;
    std::optional<Colorimetry> nativeColorimetry() const;
    /**
     * @returns whether the base block's own chromaticity coordinates are real colours (Colorimetry::isReal), the
     * screen's declared colours; false when nativeColorimetry() only holds the default colorimetry in their place
     */
    bool hasDeclaredColorimetry() const;

    double desiredMinLuminance() const;
    std::optional<double> desiredMaxFrameAverageLuminance() const;
    std::optional<double> desiredMaxLuminance() const;
    bool supportsPQ() const;
    bool supportsBT2020() const;
    bool requiresYcbcr420(const QSize &size, uint32_t refreshRate) const;

    /**
     * @returns a string that is intended to identify the monitor uniquely.
     * Note that multiple monitors can have the same EDID, so this is not always actually unique
     */
    QByteArray identifier() const;

    /**
     * @returns the resolution that's most likely native. This is unreliable, because
     * - some displays provide the wrong information
     * - libdisplay-info doesn't parse all the DisplayID things yet
     * so it should only be used as a fallback, when the kernel doesn't provide a preferred mode
     */
    std::optional<QSize> likelyNativeResolution() const;

    QByteArray pnpId() const;
    /**
     * the manufacturer's product code (bytes 10 and 11), with pnpId() the identity of a display model
     */
    uint16_t productCode() const;

    std::optional<uint32_t> minVrrRefreshRateHz() const;

private:
    QSize m_physicalSize;
    QByteArray m_vendor;
    QByteArray m_eisaId;
    QByteArray m_pnpId;
    uint16_t m_productCode = 0;
    QByteArray m_monitorName;
    QByteArray m_serialNumber;
    QString m_hash;
    std::optional<Colorimetry> m_defaultColorimetry;
    std::optional<Colorimetry> m_nativeColorimetry;
    struct HDRMetadata
    {
        double desiredContentMinLuminance;
        std::optional<double> desiredContentMaxLuminance;
        std::optional<double> desiredMaxFrameAverageLuminance;
        bool supportsPQ;
        bool supportsBT2020;
    };
    std::optional<HDRMetadata> m_hdrMetadata;
    std::optional<QSize> m_nativeResolution;
    std::optional<uint32_t> m_minVrrRefreshRateHz;

    QByteArray m_identifier;

    QList<std::pair<QSize, uint32_t>> m_ycbcr420OnlyModes;
    QByteArray m_raw;
    bool m_isValid = false;
    // last, in the padding after m_isValid: the class keeps its size and its members their offsets
    bool m_declaredColorimetry = false;
};

} // namespace KWin
