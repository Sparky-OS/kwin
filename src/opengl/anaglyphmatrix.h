/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include <QMatrix4x4>

namespace KWin
{

// Dubois least-squares matrices for red/cyan glasses (REEL3D No. 7003): the CRT set as
// given by Sanders and McAllister, the modern-screen set as given by Zhang and McAllister
// (coefficients as collected at http://chrisjones.id.au/Dubois/Dubois.html); rows are the
// output's red, green and blue, columns the eye's. One copy for every output that draws an
// anaglyph: a screen's own layer and a network screen's stream.
inline QMatrix4x4 duboisAnaglyphMatrix(bool modernScreen, bool leftEye)
{
    if (modernScreen) {
        return leftEye ? QMatrix4x4(0.4154, 0.4710, 0.1669, 0, -0.0458, -0.0484, -0.0257, 0, -0.0547, -0.0615, 0.0128, 0, 0, 0, 0, 0)
                       : QMatrix4x4(-0.0109, -0.0364, -0.0060, 0, 0.3756, 0.7333, 0.0111, 0, -0.0651, -0.1287, 1.2971, 0, 0, 0, 0, 0);
    }
    return leftEye ? QMatrix4x4(0.456, 0.500, 0.176, 0, -0.040, -0.038, -0.016, 0, -0.015, -0.021, -0.005, 0, 0, 0, 0, 0)
                   : QMatrix4x4(-0.043, -0.088, -0.002, 0, 0.378, 0.734, -0.018, 0, -0.072, -0.113, 1.226, 0, 0, 0, 0, 0);
}

} // namespace KWin
