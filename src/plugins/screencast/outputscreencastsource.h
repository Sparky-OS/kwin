/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <array>
#include "screencastsource.h"
#include "core/output.h"

#include <QPointer>

namespace KWin
{

class BackendOutput;
class FilteredSceneView;
class GLShader;
class ItemTreeView;
class LogicalOutput;
class RenderTarget;
class ScreencastLayer;

class OutputScreenCastSource : public ScreenCastSource
{
    Q_OBJECT

public:
    explicit OutputScreenCastSource(LogicalOutput *output, std::optional<pid_t> pidToHide, bool stereo = false);
    explicit OutputScreenCastSource(BackendOutput *panel, std::optional<pid_t> pidToHide);
    ~OutputScreenCastSource() override;

    uint refreshRate() const override;
    QSize textureSize() const override;
    bool fitsStreamSize() const override;
    QSize streamSize() const override;
    void setStreamSent(const QSize &size) override;
    qreal devicePixelRatio() const override;
    quint32 drmFormat() const override;

    void setRenderCursor(bool enable) override;
    Region render(GLFramebuffer *target, const Region &bufferRepair) override;
    Region render(QImage *target, const Region &bufferRepair) override;

    void resume() override;
    void pause() override;

    bool includesCursor(Cursor *cursor) const override;

    QPointF mapFromGlobal(const QPointF &point) const override;
    RectF mapFromGlobal(const RectF &rect) const override;

private:
    Region renderView(GLFramebuffer *target, const Region &bufferRepair);
    Region renderStereo(GLFramebuffer *target);
    Region renderNetworkFormat(GLFramebuffer *target, OutputModeline::Flag layout);
    bool copyStereoEyes(const RenderTarget &target, GLFramebuffer *streamTarget);
    BackendOutput *backendOutput() const;
    RectF captureViewport() const;
    qreal renderScale() const;
    QPoint renderOffset() const;
    void updateView();
    void followPanel();
    void repaintWhole();
    void placeEye(GLFramebuffer *target, const Rect &place, unsigned int filter);

    QPointer<LogicalOutput> m_output;
    QPointer<BackendOutput> m_panel;
    std::optional<pid_t> m_pidToHide;
    std::unique_ptr<ScreencastLayer> m_layer;
    std::unique_ptr<FilteredSceneView> m_sceneView;
    std::unique_ptr<ItemTreeView> m_cursorView;
    std::unique_ptr<GLTexture> m_eyeTexture;
    // Where each eye goes in the stream's buffer, and the filter: the eye's own half at 1:1, or fitted (row 1034);
    // a fitted eye smaller than the eye is drawn through the area filter, a larger one with the blit's GL_LINEAR.
    std::array<Rect, 2> m_eyePlace;
    unsigned int m_eyeFilter = 0x2600; // GL_NEAREST; GL_LINEAR (0x2601) when fitted
    std::unique_ptr<GLFramebuffer> m_eyeFramebuffer;
    // the first eye of a network screen's anaglyph, kept while the second eye is drawn
    std::unique_ptr<GLTexture> m_firstEyeTexture;
    std::unique_ptr<GLFramebuffer> m_firstEyeFramebuffer;
    std::unique_ptr<GLShader> m_anaglyphShader;
    std::unique_ptr<GLShader> m_patternShader;
    bool m_patternShaderFailed = false;
    bool m_anaglyphShaderFailed = false;
    bool m_active = false;
    bool m_resumeOnRebind = false;
    bool m_renderCursor = false;
};

} // namespace KWin
