/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "opengl/outputintensity.h"
#include "core/colorspace.h"
#include "opengl/glshader.h"

#include <QVector2D>
#include <cmath>

namespace KWin
{

void setOutputIntensityUniforms(GLShader *shader, const std::shared_ptr<ColorDescription> &blending, double intensity)
{
    if (std::abs(intensity - 1.0) < 1e-6) {
        shader->setUniform("outputIntensityEnabled", 0);
        return;
    }
    // Oklab's M1: XYZ (D65) to LMS
    static const QMatrix4x4 xyzToLms(0.8189330101, 0.3618667424, -0.1288597137, 0,
                                     0.0329845436, 0.9293118715, 0.0361456387, 0,
                                     0.0482003018, 0.2643662691, 0.6338517070, 0,
                                     0, 0, 0, 1);
    QMatrix4x4 toLms = xyzToLms * Colorimetry::BT709.toXYZ() * blending->containerColorimetry().relativeColorimetricTo(Colorimetry::BT709);
    // the blending white goes to equal LMS, so a grey has no chroma at all
    const QVector3D white = toLms.map(QVector3D(1, 1, 1));
    QMatrix4x4 equalWhite;
    equalWhite.scale(1.0 / white.x(), 1.0 / white.y(), 1.0 / white.z());
    toLms = equalWhite * toLms;
    const TransferFunction &tf = blending->transferFunction();
    shader->setUniform("outputIntensityEnabled", 1);
    shader->setUniform("outputIntensity", float(intensity));
    shader->setUniform("outputIntensityToLms", toLms);
    shader->setUniform("outputIntensityFromLms", toLms.inverted());
    shader->setUniform("outputIntensityRange", QVector2D(tf.minLuminance, tf.maxLuminance - tf.minLuminance));
}

}
