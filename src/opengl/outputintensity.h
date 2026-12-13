/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "kwin_export.h"

#include <memory>

namespace KWin
{

class ColorDescription;
class GLShader;

/**
 * An output's colour intensity (Sparky Stereo OS row 687), for applyOutputIntensity() in colormanagement.glsl: the
 * chroma of the blending colour space's linear values scaled in Oklab (Bjorn Ottosson, 2020), lightness and hue kept,
 * the blending space's own white (night light's too) taken as Oklab's neutral so greys stay; above 1 the largest scale
 * that keeps a colour inside the screen's range. @p intensity 1 sets the step off. Set by the output pass only, on the
 * shader it draws the shadow buffer with; a shader the scene shares must be set back to 1 afterwards.
 */
KWIN_EXPORT void setOutputIntensityUniforms(GLShader *shader, const std::shared_ptr<ColorDescription> &blending, double intensity);

}
