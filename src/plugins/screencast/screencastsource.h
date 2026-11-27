/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QObject>
#include <functional>
#include <memory>

class QImage;

namespace KWin
{

class Cursor;
class GLFramebuffer;
class GLTexture;
class RectF;
class Region;

class ScreenCastSource : public QObject
{
    Q_OBJECT

public:
    explicit ScreenCastSource(bool stereo = false);
    ~ScreenCastSource() override;

    bool isStereo() const;

    virtual uint refreshRate() const = 0;
    virtual quint32 drmFormat() const = 0;
    virtual QSize textureSize() const = 0;
    virtual qreal devicePixelRatio() const = 0;

    virtual void setRenderCursor(bool enable) = 0;
    virtual Region render(GLFramebuffer *target, const Region &bufferRepair) = 0;
    virtual Region render(QImage *target, const Region &bufferRepair) = 0;
    virtual std::chrono::nanoseconds clock() const = 0;

    virtual void resume() = 0;
    virtual void pause() = 0;

    virtual bool includesCursor(Cursor *cursor) const = 0;

    virtual QPointF mapFromGlobal(const QPointF &point) const = 0;
    virtual RectF mapFromGlobal(const RectF &rect) const = 0;

protected:
    QSize packedSize(const QSize &eyeSize) const;
    Region renderStereoPair(GLFramebuffer *target, const std::function<Region(GLFramebuffer *)> &renderEye);

private:
    const bool m_stereo;
    std::unique_ptr<GLTexture> m_pairEyeTexture;
    std::unique_ptr<GLFramebuffer> m_pairEyeFramebuffer;

Q_SIGNALS:
    void frame();
    void closed();
};

} // namespace KWin
