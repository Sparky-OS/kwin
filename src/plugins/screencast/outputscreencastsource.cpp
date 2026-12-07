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
#include "cursor.h"
#include "opengl/eglbackend.h"
#include "opengl/egldisplay.h"
#include "opengl/eglcontext.h"
#include "opengl/eglnativefence.h"
#include "opengl/eglswapchain.h"
#include "opengl/glshadermanager.h"
#include "opengl/glshader.h"
#include "opengl/anaglyphmatrix.h"
#include "opengl/glvertexbuffer.h"
#include "kwinscreencast_logging.h"
#include "utils/stereoreplicaproblems.h"
#include "opengl/glframebuffer.h"
#include "opengl/gltexture.h"
#include "scene/workspacescene.h"
#include "scene/itemrenderer.h"

#include <QScopeGuard>
#include <QVector2D>
#include <QVector4D>
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include "workspace.h"
#include "window.h"

#include <drm_fourcc.h>

namespace KWin
{

OutputScreenCastSource::OutputScreenCastSource(LogicalOutput *output, std::optional<pid_t> pidToHide, bool stereo)
    : ScreenCastSource(stereo)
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
    // a network screen's 3D format and eye order change every pixel of its stream without any damage in the scene
    connect(panel, &BackendOutput::currentModeChanged, this, &OutputScreenCastSource::repaintWhole);
    connect(panel, &BackendOutput::stereoSwapEyesChanged, this, &OutputScreenCastSource::repaintWhole);
    // a new transmission size is taken at the next frame: one is made now, as nothing in the scene is damaged by it
    connect(panel, &BackendOutput::transmissionSizeChanged, this, &OutputScreenCastSource::repaintWhole);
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

// A network screen in one of its 3D formats: what it sends is that output's picture, the two eyes
// packed as the format packs them.
static std::optional<OutputModeline::Flag> networkFormat(BackendOutput *output)
{
    using Flag = OutputModeline::Flag;
    if (!output->offersNetworkFormats() || !output->currentMode()) {
        return std::nullopt;
    }
    const auto flags = output->currentMode()->flags();
    if (!(flags & Flag::VirtualStereo)) {
        return std::nullopt;
    }
    for (const Flag layout : {Flag::Stereo3DSideBySideHalf, Flag::Stereo3DTopAndBottom, Flag::Stereo3DSideBySideFull, Flag::Stereo3DRowsLeftFirst,
                              Flag::Stereo3DColumnsLeftFirst, Flag::Stereo3DCheckerboardLeftFirst, Flag::Stereo3DAnaglyphModern, Flag::Stereo3DAnaglyphCrt}) {
        if (flags.testFlag(layout)) {
            return layout;
        }
    }
    return std::nullopt;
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
    if (m_panel && isSplitEyeCapture(m_panel)) {
        const QSize eye = backendOutput()->viewSize();
        return QSize(eye.width() * 2, eye.height());
    }
    return m_panel ? m_panel->pixelSize() : packedSize(m_output->pixelSize());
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

bool OutputScreenCastSource::fitsStreamSize() const
{
    return m_panel && isSplitEyeCapture(m_panel);
}

// Row 1034: the whole picture, both eyes side by side, at the size the person chose for sending it, or automatically
// at its own size; never above the panel the device declared, a larger picture scaled down by one factor to fit it.
QSize OutputScreenCastSource::streamSize() const
{
    if (!fitsStreamSize()) {
        return textureSize();
    }
    const QSize chosen = m_panel->transmissionSize();
    const QSize wanted = chosen.isEmpty() ? textureSize() : chosen;
    const QSize bound = m_panel->transmissionBound();
    if (wanted.isEmpty() || bound.isEmpty() || (wanted.width() <= bound.width() && wanted.height() <= bound.height())) {
        return wanted;
    }
    const qreal factor = std::min(qreal(bound.width()) / wanted.width(), qreal(bound.height()) / wanted.height());
    int width = std::clamp(int(std::lround(wanted.width() * factor)), 2, bound.width());
    width -= width % 2;
    const int height = std::clamp(int(std::lround(wanted.height() * factor)), 1, bound.height());
    return QSize(width, height);
}

void OutputScreenCastSource::setStreamSent(const QSize &size)
{
    if (!fitsStreamSize()) {
        return;
    }
    m_panel->setTransmissionSent(size);
    const QSize chosen = m_panel->transmissionSize();
    if (!chosen.isEmpty() && !size.isEmpty() && size != chosen) {
        qCWarning(KWIN_SCREENCAST) << m_panel->name() << "is sent at" << size << "and not at the chosen" << chosen;
        setTransmissionSizeProblem(m_panel, std::make_pair(chosen, size));
    } else if (!size.isEmpty()) {
        setTransmissionSizeProblem(m_panel, std::nullopt);
    }
}

// Row 1034: the place of each eye of EYE in a stream buffer of FRAME: its own half, scaled by one factor for both
// directions (the smaller of the two that fit), centred, so that the margins on both sides are equal and whole.
static std::optional<std::array<Rect, 2>> fitEyes(const QSize &eye, const QSize &frame)
{
    if (eye.isEmpty() || frame.width() < 2 || frame.width() % 2 || frame.height() < 1) {
        return std::nullopt;
    }
    const int half = frame.width() / 2;
    const qreal scale = std::min(qreal(half) / eye.width(), qreal(frame.height()) / eye.height());
    int width = std::clamp(int(std::lround(eye.width() * scale)), 1, half);
    int height = std::clamp(int(std::lround(eye.height() * scale)), 1, frame.height());
    width -= (half - width) % 2;
    height -= (frame.height() - height) % 2;
    if (width < 1 || height < 1) {
        return std::nullopt;
    }
    const int y = (frame.height() - height) / 2;
    return std::array<Rect, 2>{Rect((half - width) / 2, y, width, height), Rect(half + (half - width) / 2, y, width, height)};
}

// Row 1034: KWin integrates the area for any shrink (Daniel, 2026-10-22, "agreed"). A picture drawn smaller than its
// source takes every source pixel under each of its pixels, with the area filter the scene draws a declared window's
// eyes with (base.frag's stereoAreaSample, in the eye's own texels, nothing from beyond its edges); a picture drawn at
// its own size or larger keeps the copy it had.
static bool shrinks(const QSize &source, const QSize &destination)
{
    return destination.width() < source.width() || destination.height() < source.height();
}

// The whole of SOURCE, a framebuffer's colour attachment read row for row as a blit reads it, into PLACE of TARGET,
// placed as GLFramebuffer::blitFromFramebuffer places a rectangle, through the area filter.
static void drawShrunk(GLTexture *source, GLFramebuffer *target, const Rect &place)
{
    GLFramebuffer::pushFramebuffer(target);
    // the blit's own coordinates: storage rows, the first one at GL's y 0, both pictures alike
    const QSize size = target->size();
    const float x0 = place.x();
    const float x1 = place.x() + place.width();
    const float y0 = size.height() - (place.y() + place.height());
    const float y1 = size.height() - place.y();
    QMatrix4x4 projection;
    projection.ortho(0, size.width(), 0, size.height(), -1, 1);
    ShaderBinder binder(ShaderTrait::MapTexture | ShaderTrait::StereoAreaFilter);
    GLShader *shader = binder.shader();
    shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, projection);
    shader->setUniform(GLShader::IntUniform::Sampler, 0);
    shader->setUniform("stereoTextureSize", QVector2D(source->width(), source->height()));
    shader->setUniform("stereoEyeBounds", QVector4D(0, 0, 1, 1));
    GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();
    vbo->reset();
    vbo->setAttribLayout(std::span(GLVertexBuffer::GLVertex2DLayout), sizeof(GLVertex2D));
    if (const auto map = vbo->map<GLVertex2D>(6)) {
        (*map)[0] = GLVertex2D{.position = QVector2D(x0, y0), .texcoord = QVector2D(0, 0)};
        (*map)[1] = GLVertex2D{.position = QVector2D(x1, y1), .texcoord = QVector2D(1, 1)};
        (*map)[2] = GLVertex2D{.position = QVector2D(x0, y1), .texcoord = QVector2D(0, 1)};
        (*map)[3] = GLVertex2D{.position = QVector2D(x0, y0), .texcoord = QVector2D(0, 0)};
        (*map)[4] = GLVertex2D{.position = QVector2D(x1, y0), .texcoord = QVector2D(1, 0)};
        (*map)[5] = GLVertex2D{.position = QVector2D(x1, y1), .texcoord = QVector2D(1, 1)};
        vbo->unmap();
        vbo->setVertexCount(6);
        glDisable(GL_BLEND);
        glActiveTexture(GL_TEXTURE0);
        source->bind();
        vbo->render(GL_TRIANGLES);
        source->unbind();
    }
    GLFramebuffer::popFramebuffer();
}

// The eye in m_eyeFramebuffer, the current framebuffer, into PLACE of TARGET: the area filter for a shrink, the blit
// with FILTER otherwise.
void OutputScreenCastSource::placeEye(GLFramebuffer *target, const Rect &place, unsigned int filter)
{
    if (shrinks(m_eyeTexture->size(), place.size())) {
        drawShrunk(m_eyeTexture.get(), target, place);
    } else {
        target->blitFromFramebuffer(Rect(QPoint(), m_eyeTexture->size()), place, filter);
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
    if (m_panel && isSplitEyeCapture(m_panel)) {
        return renderStereo(target);
    }
    if (m_panel) {
        if (const auto layout = networkFormat(m_panel)) {
            return renderNetworkFormat(target, *layout);
        }
    }
    if (isStereo()) {
        return renderStereoPair(target, [this](GLFramebuffer *eye) {
            return renderView(eye, Rect(QPoint(), eye->size()));
        });
    }
    return renderView(target, bufferRepair);
}

Region OutputScreenCastSource::renderView(GLFramebuffer *target, const Region &bufferRepair)
{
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
    return isStereo() ? repaints : bufferDamage;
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
    // a stream fitted to another size (row 1034) takes each eye straight from the pair, scaled once into its place there;
    // a stream of the output's own size takes it through the eye buffer, copied 1:1
    const bool direct = m_eyePlace[0].size() != destination->size();
    if (!direct) {
        GLFramebuffer::pushFramebuffer(destination);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        GLFramebuffer::popFramebuffer();
    }
    for (int eye = 0; eye < 2; ++eye) {
        const auto &slot = (eye == 0) != backendOutput()->stereoSwapEyes() ? eyes->left : eyes->right;
        GLFramebuffer *drawTarget = destination;
        Rect drawPlace = place;
        if (direct) {
            const Rect &eyePlace = m_eyePlace[eye];
            const qreal sx = qreal(eyePlace.width()) / destination->size().width();
            const qreal sy = qreal(eyePlace.height()) / destination->size().height();
            const int left = eyePlace.x() + int(std::lround(place.x() * sx));
            const int right = eyePlace.x() + int(std::lround((place.x() + place.width()) * sx));
            const int top = eyePlace.y() + int(std::lround(place.y() * sy));
            const int bottom = eyePlace.y() + int(std::lround((place.y() + place.height()) * sy));
            drawTarget = streamTarget;
            drawPlace = Rect(left, top, std::max(1, right - left), std::max(1, bottom - top));
        }
        // Daniel, 2026-10-22: KWin integrates the area for any shrink
        const bool shrink = shrinks(eyes->size, drawPlace.size());
        GLFramebuffer::pushFramebuffer(drawTarget);
        QMatrix4x4 matrix;
        matrix.ortho(QRectF(QPointF(), drawTarget->size()));
        matrix.translate(drawPlace.x(), drawPlace.y());
        ShaderTraits traits = ShaderTrait::MapTexture | ShaderTrait::TransformColorspace;
        if (shrink) {
            traits |= ShaderTrait::StereoAreaFilter;
        }
        ShaderBinder binder(traits);
        binder.shader()->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, matrix);
        binder.shader()->setColorspaceUniforms(*conversion);
        if (shrink) {
            binder.shader()->setUniform("stereoTextureSize", QVector2D(slot->texture()->width(), slot->texture()->height()));
            binder.shader()->setUniform("stereoEyeBounds", QVector4D(0, 0, 1, 1));
        }
        slot->texture()->setFilter(GL_LINEAR);
        glDisable(GL_BLEND);
        slot->texture()->render(Rect(QPoint(), eyes->size), Region::infinite(), drawPlace.size(), 1);
        GLFramebuffer::popFramebuffer();
        if (!direct) {
            GLFramebuffer::pushFramebuffer(destination);
            streamTarget->blitFromFramebuffer(Rect(QPoint(), destination->size()), m_eyePlace[eye], m_eyeFilter);
            GLFramebuffer::popFramebuffer();
        }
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
    // A stream of the output's own size gets each eye at 1:1 in its half; a stream of the size its consumer asked for
    // (row 1034) gets each eye fitted by itself into its half, black around it, and no eye reaches the other's half.
    const bool fitted = target->size() != textureSize();
    if (fitted) {
        const auto places = fitEyes(eyeSize, target->size());
        if (!places) {
            return Region{};
        }
        m_eyePlace = *places;
        m_eyeFilter = GL_LINEAR;
    } else {
        m_eyePlace = {Rect(QPoint(), eyeSize), Rect(QPoint(eyeSize.width(), 0), eyeSize)};
        m_eyeFilter = GL_NEAREST;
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
    if (fitted) {
        GLFramebuffer::pushFramebuffer(target);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        GLFramebuffer::popFramebuffer();
    }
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
        placeEye(target, m_eyePlace[eye], m_eyeFilter);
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

Region OutputScreenCastSource::renderNetworkFormat(GLFramebuffer *target, OutputModeline::Flag layout)
{
    using Flag = OutputModeline::Flag;
    updateView();
    // each eye is the whole desktop at the device's raster (half of it for side by side full), as on a screen in
    // that format; the format then places the two in the frame (side by side, top and bottom), mixes them
    // (anaglyph) or interleaves them (rows, columns, checkerboard)
    const QSize eyeSize = backendOutput()->viewSize();
    const QSize frameSize = target->size();
    if (frameSize != textureSize() || eyeSize.isEmpty()) {
        return Region{};
    }
    const bool anaglyph = layout == Flag::Stereo3DAnaglyphModern || layout == Flag::Stereo3DAnaglyphCrt;
    const bool interleaved = layout == Flag::Stereo3DRowsLeftFirst || layout == Flag::Stereo3DColumnsLeftFirst
        || layout == Flag::Stereo3DCheckerboardLeftFirst;
    const bool mixed = anaglyph || interleaved;
    const auto allocate = [&eyeSize](std::unique_ptr<GLTexture> &texture, std::unique_ptr<GLFramebuffer> &framebuffer) {
        if (!texture || texture->size() != eyeSize) {
            framebuffer.reset();
            texture = GLTexture::allocate(GL_RGBA8, eyeSize);
            if (!texture) {
                return false;
            }
            framebuffer = std::make_unique<GLFramebuffer>(texture.get());
        }
        return framebuffer->valid();
    };
    if (!allocate(m_eyeTexture, m_eyeFramebuffer) || (mixed && !allocate(m_firstEyeTexture, m_firstEyeFramebuffer))) {
        return Region{};
    }
    if (interleaved && !m_patternShader && !m_patternShaderFailed) {
        m_patternShader = ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), QStringLiteral(":/opengl/stereopattern.frag"));
        if (!m_patternShader) {
            m_patternShaderFailed = true;
            qCWarning(KWIN_SCREENCAST, "Failed to load the stereo pattern shader: the stream of %s cannot show its format", qPrintable(backendOutput()->name()));
        }
    }
    if (interleaved && !m_patternShader) {
        return Region{};
    }
    if (anaglyph && !m_anaglyphShader && !m_anaglyphShaderFailed) {
        m_anaglyphShader = ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), QStringLiteral(":/opengl/anaglyph.frag"));
        if (!m_anaglyphShader) {
            m_anaglyphShaderFailed = true;
            qCWarning(KWIN_SCREENCAST, "Failed to load the anaglyph shader: the stream of %s cannot show its format", qPrintable(backendOutput()->name()));
        }
    }
    if (anaglyph && !m_anaglyphShader) {
        return Region{};
    }
    const OutputTransform storage = target->colorAttachment()->contentTransform();
    m_eyeTexture->setContentTransform(backendOutput()->transform().combine(storage));
    if (m_firstEyeTexture) {
        m_firstEyeTexture->setContentTransform(backendOutput()->transform().combine(storage));
    }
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
    // where each eye goes in the frame, as the person sees it, then as the frame stores it
    const int w = frameSize.width();
    const int h = frameSize.height();
    const bool sideBySide = layout == Flag::Stereo3DSideBySideHalf || layout == Flag::Stereo3DSideBySideFull;
    const std::array<Rect, 2> places = sideBySide
        ? std::array<Rect, 2>{Rect(0, 0, w / 2, h), Rect(w / 2, 0, w - w / 2, h)}
        : std::array<Rect, 2>{Rect(0, 0, w, h / 2), Rect(0, h / 2, w, h - h / 2)};
    qCDebug(KWIN_SCREENCAST, "network screen %s: stream in its 3D format, scene passes 2", qPrintable(backendOutput()->name()));
    for (int eye = 0; eye < 2; ++eye) {
        // the first place takes the left eye, or the right one when the output swaps its eyes
        renderer->setStereoEye((eye == 0) != backendOutput()->stereoSwapEyes() ? StereoEye::Left : StereoEye::Right);
        m_sceneView->paint(beginInfo->renderTarget, m_sceneView->renderOffset(), eyeDamage);
        GLFramebuffer::pushFramebuffer(m_eyeFramebuffer.get());
        if (mixed) {
            if (eye == 0) {
                m_firstEyeFramebuffer->blitFromFramebuffer(Rect(QPoint(), eyeSize), Rect(QPoint(), eyeSize), GL_NEAREST);
            }
        } else {
            placeEye(target, storage.map(places[eye], frameSize), GL_LINEAR);
        }
        GLFramebuffer::popFramebuffer();
    }
    if (mixed) {
        // as a screen's own layer draws it: the anaglyph, its red from the first eye and its green and blue from the
        // second; or the interleaving, the first eye on the frame's first row, column or pixel as the receiver sees it
        GLFramebuffer::pushFramebuffer(target);
        ShaderBinder binder(anaglyph ? m_anaglyphShader.get() : m_patternShader.get());
        GLShader *shader = binder.shader();
        shader->setColorspaceUniforms(beginInfo->renderTarget.colorDescription(), beginInfo->renderTarget.colorDescription(), RenderingIntent::AbsoluteColorimetricNoAdaptation);
        shader->setUniform("leftEye", 0);
        shader->setUniform("rightEye", 1);
        if (anaglyph) {
            const bool modern = layout == Flag::Stereo3DAnaglyphModern;
            shader->setUniform("leftMatrix", duboisAnaglyphMatrix(modern, true));
            shader->setUniform("rightMatrix", duboisAnaglyphMatrix(modern, false));
        } else {
            const int pattern = layout == Flag::Stereo3DRowsLeftFirst ? 0 : (layout == Flag::Stereo3DColumnsLeftFirst ? 1 : 2);
            // the shader counts rows and columns in GL's own coordinates, its rows from the bottom one; where the
            // receiver's first pixel lies there (storage is mapped top-left first) decides which parity takes the
            // first eye
            const Rect origin = storage.map(Rect(0, 0, 1, 1), frameSize);
            const int glRow = frameSize.height() - 1 - origin.y();
            const int originParity = pattern == 0 ? glRow : (pattern == 1 ? origin.x() : origin.x() + glRow);
            shader->setUniform("pattern", pattern);
            shader->setUniform("rightFirst", originParity % 2);
        }
        // as a screen's own layer draws it: storage rows onto storage rows
        QMatrix4x4 projection;
        projection.scale(1, -1);
        projection.ortho(QRectF(QPointF(), frameSize));
        shader->setUniform(GLShader::Mat4Uniform::ModelViewProjectionMatrix, projection);
        GLVertexBuffer *vbo = GLVertexBuffer::streamingBuffer();
        vbo->reset();
        vbo->setAttribLayout(std::span(GLVertexBuffer::GLVertex2DLayout), sizeof(GLVertex2D));
        if (const auto map = vbo->map<GLVertex2D>(6)) {
            // the whole frame samples the whole of each eye, texel for texel in storage order
            const float x1 = w;
            const float y1 = h;
            (*map)[0] = GLVertex2D{.position = QVector2D(0, 0), .texcoord = QVector2D(0, 0)};
            (*map)[1] = GLVertex2D{.position = QVector2D(x1, y1), .texcoord = QVector2D(1, 1)};
            (*map)[2] = GLVertex2D{.position = QVector2D(0, y1), .texcoord = QVector2D(0, 1)};
            (*map)[3] = GLVertex2D{.position = QVector2D(0, 0), .texcoord = QVector2D(0, 0)};
            (*map)[4] = GLVertex2D{.position = QVector2D(x1, 0), .texcoord = QVector2D(1, 0)};
            (*map)[5] = GLVertex2D{.position = QVector2D(x1, y1), .texcoord = QVector2D(1, 1)};
            vbo->unmap();
            vbo->setVertexCount(6);
            glDisable(GL_BLEND);
            glActiveTexture(GL_TEXTURE1);
            m_eyeTexture->bind();
            glActiveTexture(GL_TEXTURE0);
            m_firstEyeTexture->bind();
            vbo->render(GL_TRIANGLES);
            m_firstEyeTexture->unbind();
            glActiveTexture(GL_TEXTURE1);
            m_eyeTexture->unbind();
            glActiveTexture(GL_TEXTURE0);
        }
        GLFramebuffer::popFramebuffer();
    }
    m_sceneView->postPaint();
    if (!m_layer->endFrame(eyeDamage, eyeDamage, nullptr)) {
        return Region{};
    }
    return Rect(QPoint(), frameSize);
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

void OutputScreenCastSource::repaintWhole()
{
    if (!m_active) {
        return;
    }
    m_layer->addDeviceRepaint(Region::infinite());
    Q_EMIT frame();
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
    if (m_eyeFramebuffer || m_firstEyeFramebuffer || m_anaglyphShader || m_patternShader) {
        static_cast<EglBackend *>(Compositor::self()->backend())->openglContext()->makeCurrent();
    }
    m_eyeFramebuffer.reset();
    m_eyeTexture.reset();
    m_firstEyeFramebuffer.reset();
    m_firstEyeTexture.reset();
    m_anaglyphShader.reset();
    m_anaglyphShaderFailed = false;
    m_patternShader.reset();
    m_patternShaderFailed = false;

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
