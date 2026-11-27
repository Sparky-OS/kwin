/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "outputscreencastsource.h"
#include "filteredsceneview.h"
#include "screencastlayer.h"
#include "screencastutils.h"

#include "compositor.h"
#include "core/backendoutput.h"
#include "core/colorconversion.h"
#include "core/stereoeyepair.h"
#include "core/syncobjtimeline.h"
#include "core/output.h"
#include "core/outputbackend.h"
#include "core/renderbackend.h"
#include "core/renderloop.h"
#include "cursor.h"
#include "opengl/eglbackend.h"
#include "opengl/egldisplay.h"
#include "opengl/eglcontext.h"
#include "opengl/eglnativefence.h"
#include "opengl/eglswapchain.h"
#include "opengl/glshadermanager.h"
#include "opengl/glshader.h"
#include "kwinscreencast_logging.h"
#include "utils/stereoreplicaproblems.h"
#include "opengl/glframebuffer.h"
#include "opengl/gltexture.h"
#include "scene/workspacescene.h"
#include "scene/itemrenderer.h"

#include <QScopeGuard>
#include <algorithm>
#include "workspace.h"
#include "window.h"

#include <drm_fourcc.h>

namespace KWin
{

OutputScreenCastSource::OutputScreenCastSource(LogicalOutput *output, std::optional<pid_t> pidToHide)
    : ScreenCastSource()
    , m_output(output)
    , m_pidToHide(pidToHide)
{
    connect(workspace(), &Workspace::outputRemoved, this, [this](LogicalOutput *output) {
        if (m_output == output) {
            Q_EMIT closed();
        }
    });
}

OutputScreenCastSource::OutputScreenCastSource(BackendOutput *panel, std::optional<pid_t> pidToHide)
    : ScreenCastSource()
    , m_output(workspace()->findOutput(panel))
    , m_panel(panel)
    , m_pidToHide(pidToHide)
{
    // A panel shows its own logical output, or the one it replicates. Follow it when the
    // configuration changes, and end the cast only when the panel itself goes away.
    connect(workspace(), &Workspace::outputRemoved, this, [this](LogicalOutput *output) {
        if (m_output == output) {
            const bool active = m_active;
            pause();
            m_output.clear();
            m_resumeOnRebind = active;
        }
    });
    connect(workspace(), &Workspace::outputsChanged, this, &OutputScreenCastSource::followPanel);
    connect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, [this](BackendOutput *output) {
        if (m_panel == output) {
            Q_EMIT closed();
        }
    });
    connect(panel, &BackendOutput::scaleChanged, this, &OutputScreenCastSource::updateView);
    connect(panel, &BackendOutput::deviceOffsetChanged, this, &OutputScreenCastSource::updateView);
    connect(panel, &BackendOutput::headsetViewChanged, this, &OutputScreenCastSource::updateView);
    connect(Cursors::self(), &Cursors::positionChanged, this, &OutputScreenCastSource::updateView);
    connect(workspace(), &Workspace::windowActivated, this, &OutputScreenCastSource::updateView);
}

OutputScreenCastSource::~OutputScreenCastSource()
{
    pause();
}

quint32 OutputScreenCastSource::drmFormat() const
{
    return DRM_FORMAT_ARGB8888;
}

static bool isSplitEyeCapture(BackendOutput *output)
{
    return output->isSplitEyeDisplay();
}

BackendOutput *OutputScreenCastSource::backendOutput() const
{
    return m_panel ? m_panel.data() : m_output->backendOutput();
}

RectF OutputScreenCastSource::captureViewport() const
{
    if (!m_output) {
        return {};
    }
    const QRectF source = m_output->geometryF();
    if (!m_panel || m_panel->replicationSource().isEmpty() || !isSplitEyeCapture(m_panel)) {
        return source;
    }
    const auto view = m_panel->headsetView();
    QPointF focus = source.topLeft() + QPointF(view.center.x() * source.width(), view.center.y() * source.height());
    if (view.centerActiveWindow && workspace()->activeWindow() && workspace()->activeWindow()->output() == m_output) {
        focus = workspace()->activeWindow()->frameGeometry().center();
        if (view.mode == HeadsetView::Mode::Fit) {
            QRectF centered = source;
            centered.moveCenter(focus);
            return centered;
        }
    } else if (view.followPointer && source.contains(Cursors::self()->mouse()->pos())) {
        focus = Cursors::self()->mouse()->pos();
    }
    return view.viewport(source, m_panel->viewSize(), focus);
}

qreal OutputScreenCastSource::renderScale() const
{
    if (m_panel && !m_panel->replicationSource().isEmpty() && isSplitEyeCapture(m_panel)
        && m_panel->headsetView().mode != HeadsetView::Mode::Fit) {
        return m_panel->viewSize().height() / captureViewport().height();
    }
    // a panel that replicates another output keeps that output's view, scaled to fit
    return m_panel ? m_panel->scale() : m_output->scale();
}

QPoint OutputScreenCastSource::renderOffset() const
{
    if (m_panel && !m_panel->replicationSource().isEmpty() && isSplitEyeCapture(m_panel)
        && m_panel->headsetView().mode != HeadsetView::Mode::Fit) {
        return {};
    }
    return m_panel ? m_panel->deviceOffset() : QPoint();
}

QSize OutputScreenCastSource::textureSize() const
{
    if (isSplitEyeCapture(backendOutput())) {
        const QSize eye = backendOutput()->viewSize();
        return QSize(eye.width() * 2, eye.height());
    }
    return m_panel ? m_panel->pixelSize() : m_output->pixelSize();
}

qreal OutputScreenCastSource::devicePixelRatio() const
{
    return renderScale();
}

void OutputScreenCastSource::setRenderCursor(bool enable)
{
    m_renderCursor = enable;
    if (m_cursorView) {
        m_cursorView->setExclusive(!enable);
    }
}

Region OutputScreenCastSource::render(QImage *target, const Region &bufferRepair)
{
    auto texture = GLTexture::allocate(GL_RGBA8, target->size());
    if (!texture) {
        return Region{};
    }
    GLFramebuffer buffer(texture.get());
    const Region ret = render(&buffer, Region::infinite());
    grabTexture(texture.get(), target);
    return ret;
}

Region OutputScreenCastSource::render(GLFramebuffer *target, const Region &bufferRepair)
{
    if (isSplitEyeCapture(backendOutput())) {
        return renderStereo(target);
    }
    m_layer->setFramebuffer(target, bufferRepair & Rect(QPoint(), target->size()));
    if (!m_layer->preparePresentationTest()) {
        return Region{};
    }
    const auto beginInfo = m_layer->beginFrame();
    if (!beginInfo) {
        return Region{};
    }
    m_sceneView->prePaint();
    const auto bufferDamage = (m_layer->deviceRepaints() | m_sceneView->collectDamage()) & Rect(QPoint(), target->size());
    const auto repaints = beginInfo->repaint | bufferDamage;
    m_layer->resetRepaints();
    m_sceneView->paint(beginInfo->renderTarget, m_sceneView->renderOffset(), repaints);
    m_sceneView->postPaint();
    if (!m_layer->endFrame(repaints, bufferDamage, nullptr)) {
        return Region{};
    }
    return bufferDamage;
}

bool OutputScreenCastSource::copyStereoEyes(const RenderTarget &target, GLFramebuffer *streamTarget)
{
    // A filtered capture must still paint its own view. Never copy a window or cursor
    // the person asked to leave out of the stream.
    if (!m_panel || m_panel->replicationSource().isEmpty() || captureViewport() != m_output->geometryF()
        || backendOutput()->transform() != OutputTransform::Normal
        || std::ranges::any_of(workspace()->windows(), [this](Window *window) {
               return window->excludeFromCapture() || (m_pidToHide && window->pid() == *m_pidToHide);
           })) {
        return false;
    }
    bool hdrContent = false;
    bool cursorVisible = false;
    const auto eyes = Compositor::self()->composedEyes(m_output, &hdrContent, &cursorVisible);
    if (!m_renderCursor && cursorVisible) {
        return false;
    }
    if (!eyes || !eyes->left || !eyes->right || eyes->owner != EglContext::currentContext()
        || eyes->transform != OutputTransform(OutputTransform::Normal).combine(OutputTransform::FlipY)) {
        return false;
    }
    const auto conversion = ColorConversionTable::forCopy(eyes->blendingColor, target.colorDescription(), hdrContent, nullptr);
    if (!conversion) {
        return false;
    }
    const Rect place = target.transform().map(m_sceneView->deviceRect(), target.transformedSize()) & Rect(QPoint(), target.size());
    if (place.isEmpty() || place != target.transform().map(m_sceneView->deviceRect(), target.transformedSize())) {
        return false;
    }
    GLFramebuffer *destination = target.framebuffer();
    GLFramebuffer::pushFramebuffer(destination);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    GLFramebuffer::popFramebuffer();
    for (int eye = 0; eye < 2; ++eye) {
        const auto &slot = (eye == 0) != backendOutput()->stereoSwapEyes() ? eyes->left : eyes->right;
        GLFramebuffer::pushFramebuffer(destination);
        QMatrix4x4 matrix;
        matrix.ortho(QRectF(QPointF(), destination->size()));
        matrix.translate(place.x(), place.y());
        ShaderBinder binder(ShaderTrait::MapTexture | ShaderTrait::TransformColorspace);
        binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, matrix);
        binder.shader()->setColorspaceUniforms(*conversion);
        slot->texture()->setFilter(GL_LINEAR);
        glDisable(GL_BLEND);
        slot->texture()->render(Rect(QPoint(), eyes->size), Region::infinite(), place.size(), 1);
        GLFramebuffer::popFramebuffer();
        GLFramebuffer::pushFramebuffer(destination);
        streamTarget->blitFromFramebuffer(Rect(QPoint(), destination->size()), Rect(QPoint(eye * destination->size().width(), 0), destination->size()), GL_NEAREST);
        GLFramebuffer::popFramebuffer();
    }
    EGLNativeFence fence(EglContext::currentContext()->displayObject());
    if (fence.isValid()) {
        if (eyes->leftHold) {
            eyes->leftHold->addReleaseFence(fence.fileDescriptor());
        }
        if (eyes->rightHold) {
            eyes->rightHold->addReleaseFence(fence.fileDescriptor());
        }
    }
    qCDebug(KWIN_SCREENCAST, "stereo-replica: %s stream scene passes 0, eye copies 2", qPrintable(m_panel->name()));
    return true;
}

Region OutputScreenCastSource::renderStereo(GLFramebuffer *target)
{
    updateView();
    // Until a complete pair reaches the stream, retain a visible failure rather
    // than returning an empty update without telling the person.
    auto reportFailure = qScopeGuard([this] {
        setStereoReplicaProblem(backendOutput(), StereoReplicaFailure::EyeBuffer, true);
    });
    const QSize eyeSize = backendOutput()->viewSize();
    if (target->size() != textureSize()) {
        return Region{};
    }
    if (!m_eyeTexture || m_eyeTexture->size() != eyeSize) {
        m_eyeFramebuffer.reset();
        m_eyeTexture = GLTexture::allocate(GL_RGBA8, eyeSize);
        if (!m_eyeTexture) {
            return Region{};
        }
        m_eyeFramebuffer = std::make_unique<GLFramebuffer>(m_eyeTexture.get());
    }
    if (!m_eyeFramebuffer->valid()) {
        return Region{};
    }
    m_eyeTexture->setContentTransform(backendOutput()->transform().combine(target->colorAttachment()->contentTransform()));
    const Region eyeDamage(Rect(QPoint(), eyeSize));
    m_layer->setFramebuffer(m_eyeFramebuffer.get(), eyeDamage);
    if (!m_layer->preparePresentationTest()) {
        return Region{};
    }
    const auto beginInfo = m_layer->beginFrame();
    if (!beginInfo) {
        return Region{};
    }
    auto renderer = kwinApp()->scene()->renderer();
    const auto previousEye = renderer->stereoEye();
    const bool previousCapture = renderer->stereoCapture();
    const auto restoreRenderer = qScopeGuard([&] {
        renderer->setStereoEye(previousEye);
        renderer->setStereoCapture(previousCapture);
    });
    renderer->setStereoCapture(true);
    m_sceneView->prePaint();
    m_layer->resetRepaints();
    if (copyStereoEyes(beginInfo->renderTarget, target)) {
        m_sceneView->postPaint();
        if (!m_layer->endFrame(eyeDamage, eyeDamage, nullptr)) {
            return Region{};
        }
        reportFailure.dismiss();
        setStereoReplicaProblem(backendOutput(), std::nullopt, true);
        return Rect(QPoint(), target->size());
    }
    qCDebug(KWIN_SCREENCAST, "stereo-replica: %s stream scene passes 2", qPrintable(backendOutput()->name()));
    for (int eye = 0; eye < 2; ++eye) {
        renderer->setStereoEye((eye == 0) != backendOutput()->stereoSwapEyes() ? StereoEye::Left : StereoEye::Right);
        m_sceneView->paint(beginInfo->renderTarget, m_sceneView->renderOffset(), eyeDamage);
        GLFramebuffer::pushFramebuffer(m_eyeFramebuffer.get());
        target->blitFromFramebuffer(Rect(QPoint(), eyeSize), Rect(QPoint(eye * eyeSize.width(), 0), eyeSize), GL_NEAREST);
        GLFramebuffer::popFramebuffer();
    }
    m_sceneView->postPaint();
    if (!m_layer->endFrame(eyeDamage, eyeDamage, nullptr)) {
        return Region{};
    }
    reportFailure.dismiss();
    setStereoReplicaProblem(backendOutput(), std::nullopt, true);
    return Rect(QPoint(), target->size());
}

std::chrono::nanoseconds OutputScreenCastSource::clock() const
{
    return backendOutput()->renderLoop()->lastPresentationTimestamp();
}

uint OutputScreenCastSource::refreshRate() const
{
    return m_panel ? m_panel->refreshRate() : m_output->refreshRate();
}

void OutputScreenCastSource::updateView()
{
    if (m_sceneView && m_output) {
        m_sceneView->setViewport(captureViewport());
        m_sceneView->setScale(renderScale());
        m_sceneView->setRenderOffset(renderOffset());
        m_sceneView->setRefreshRate(refreshRate());
    }
}

void OutputScreenCastSource::followPanel()
{
    if (!m_panel) {
        return;
    }
    LogicalOutput *output = workspace()->findOutput(m_panel);
    if (output && output == m_output) {
        return;
    }
    const bool active = m_active || m_resumeOnRebind;
    pause();
    m_output = output;
    if (!m_output) {
        Q_EMIT closed();
        return;
    }
    if (active) {
        resume();
    }
}

void OutputScreenCastSource::resume()
{
    if (m_active) {
        return;
    }
    if (!m_output) {
        m_resumeOnRebind = true;
        return;
    }

    m_layer = std::make_unique<ScreencastLayer>(m_output, static_cast<EglBackend *>(Compositor::self()->backend())->openglContext()->displayObject()->nonExternalOnlySupportedDrmFormats());

    m_sceneView = std::make_unique<FilteredSceneView>(kwinApp()->scene(), m_output, m_layer.get(), m_pidToHide);
    updateView();
    connect(m_output, &LogicalOutput::changed, m_sceneView.get(), [this]() {
        updateView();
    });

    m_cursorView = std::make_unique<ItemTreeView>(m_sceneView.get(), kwinApp()->scene()->cursorItem(), m_output, nullptr, nullptr);
    m_cursorView->setExclusive(!m_renderCursor);

    connect(m_layer.get(), &OutputLayer::repaintScheduled, this, &OutputScreenCastSource::frame);
    Q_EMIT frame();

    m_active = true;
}

void OutputScreenCastSource::pause()
{
    m_resumeOnRebind = false;
    if (!m_active) {
        return;
    }

    disconnect(m_layer.get(), &OutputLayer::repaintScheduled, this, &OutputScreenCastSource::frame);

    m_cursorView.reset();
    m_sceneView.reset();
    m_layer.reset();
    if (m_eyeFramebuffer) {
        static_cast<EglBackend *>(Compositor::self()->backend())->openglContext()->makeCurrent();
    }
    m_eyeFramebuffer.reset();
    m_eyeTexture.reset();

    m_active = false;
}

bool OutputScreenCastSource::includesCursor(Cursor *cursor) const
{
    return m_output && cursor->isOnOutput(m_output);
}

QPointF OutputScreenCastSource::mapFromGlobal(const QPointF &point) const
{
    return point - captureViewport().topLeft() + QPointF(renderOffset()) / renderScale();
}

RectF OutputScreenCastSource::mapFromGlobal(const RectF &rect) const
{
    return rect.translated(-captureViewport().topLeft() + QPointF(renderOffset()) / renderScale());
}

} // namespace KWin

#include "moc_outputscreencastsource.cpp"
