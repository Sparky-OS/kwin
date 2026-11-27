/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "screencastsource.h"

#include "core/region.h"
#include "main.h"
#include "opengl/glframebuffer.h"
#include "opengl/gltexture.h"
#include "scene/itemrenderer.h"
#include "scene/workspacescene.h"

#include <QScopeGuard>

namespace KWin
{

ScreenCastSource::ScreenCastSource(bool stereo)
    : m_stereo(stereo)
{
}

ScreenCastSource::~ScreenCastSource() = default;

bool ScreenCastSource::isStereo() const
{
    return m_stereo;
}

QSize ScreenCastSource::packedSize(const QSize &eyeSize) const
{
    return QSize(eyeSize.width() * (m_stereo ? 2 : 1), eyeSize.height());
}

Region ScreenCastSource::renderStereoPair(GLFramebuffer *target, const std::function<Region(GLFramebuffer *)> &renderEye)
{
    const QSize size = target->size();
    const QSize eyeSize(size.width() / 2, size.height());
    if (size.width() % 2) {
        return {};
    }
    if (!m_pairEyeTexture || m_pairEyeTexture->size() != eyeSize) {
        m_pairEyeFramebuffer.reset();
        m_pairEyeTexture = GLTexture::allocate(GL_RGBA8, eyeSize);
        if (!m_pairEyeTexture) {
            return {};
        }
        m_pairEyeFramebuffer = std::make_unique<GLFramebuffer>(m_pairEyeTexture.get());
    }
    if (!m_pairEyeFramebuffer->valid()) {
        return {};
    }
    m_pairEyeTexture->setContentTransform(target->colorAttachment()->contentTransform());

    auto renderer = kwinApp()->scene()->renderer();
    const auto previousEye = renderer->stereoEye();
    const bool previousCapture = renderer->stereoCapture();
    const auto restore = qScopeGuard([&] {
        renderer->setStereoEye(previousEye);
        renderer->setStereoCapture(previousCapture);
    });
    renderer->setStereoCapture(true);
    for (int eye = 0; eye < 2; ++eye) {
        renderer->setStereoEye(eye == 0 ? StereoEye::Left : StereoEye::Right);
        if (renderEye(m_pairEyeFramebuffer.get()).isEmpty()) {
            return {};
        }
        GLFramebuffer::pushFramebuffer(m_pairEyeFramebuffer.get());
        target->blitFromFramebuffer(Rect(QPoint(), eyeSize), Rect(QPoint(eye * eyeSize.width(), 0), eyeSize), GL_NEAREST);
        GLFramebuffer::popFramebuffer();
    }
    return Rect(QPoint(), size);
}

} // namespace KWin

#include "moc_screencastsource.cpp"
