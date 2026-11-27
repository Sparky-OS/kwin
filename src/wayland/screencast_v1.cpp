/*
    SPDX-FileCopyrightText: 2020 Aleix Pol Gonzalez <aleixpol@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/

#include "screencast_v1.h"
#include "clientconnection.h"
#include "display.h"
#include "output.h"

#include <QDebug>
#include <limits>

#include "qwayland-server-zkde-screencast-unstable-v1.h"

namespace KWin
{

static constexpr int s_version = 8;

class ScreencastStreamV1InterfacePrivate : public QtWaylandServer::zkde_screencast_stream_unstable_v1
{
public:
    ScreencastStreamV1InterfacePrivate(ScreencastStreamV1Interface *q)
        : q(q)
    {
    }

    void zkde_screencast_stream_unstable_v1_destroy_resource(Resource *resource) override
    {
        if (!stopped) {
            Q_EMIT q->finished();
        }

        q->deleteLater();
    }

    void zkde_screencast_stream_unstable_v1_close(Resource *resource) override
    {
        Q_EMIT q->finished();
        stopped = true;
        wl_resource_destroy(resource->handle);
    }

    bool stopped = false;
    bool forceMono = false;
    ScreencastStreamV1Interface *const q;
};

ScreencastStreamV1Interface::ScreencastStreamV1Interface(QObject *parent)
    : QObject(parent)
    , d(new ScreencastStreamV1InterfacePrivate(this))
{
}

ScreencastStreamV1Interface::~ScreencastStreamV1Interface() = default;

void ScreencastStreamV1Interface::sendCreated(quint32 nodeid)
{
    d->send_created(nodeid);
}

void ScreencastStreamV1Interface::sendFailed(const QString &error)
{
    d->send_failed(error);
}

void ScreencastStreamV1Interface::sendClosed()
{
    if (!d->stopped) {
        d->send_closed();
    }
}

void ScreencastStreamV1Interface::sendObjectSerial(quint64 objectSerial)
{
    if (d->resource()->version() >= ZKDE_SCREENCAST_STREAM_UNSTABLE_V1_SERIAL_SINCE_VERSION) {
        d->send_serial(objectSerial >> 32, objectSerial);
    }
}

ClientConnection *ScreencastStreamV1Interface::connection() const
{
    return ClientConnection::get(d->resource()->client());
}

bool ScreencastStreamV1Interface::forceMono() const
{
    return d->forceMono;
}

class ScreencastV1InterfacePrivate : public QtWaylandServer::zkde_screencast_unstable_v1
{
public:
    ScreencastV1InterfacePrivate(Display *display, ScreencastV1Interface *q)
        : QtWaylandServer::zkde_screencast_unstable_v1(*display, s_version)
        , q(q)
    {
    }

    ScreencastStreamV1Interface *createStream(Resource *resource, quint32 streamid) const
    {
        auto stream = new ScreencastStreamV1Interface(q);
        stream->d->init(resource->client(), streamid, resource->version());
        return stream;
    }

    ScreencastStreamV1Interface *createCaptureStream(Resource *resource, quint32 streamid, uint32_t &pointer) const
    {
        auto stream = createStream(resource, streamid);
        if (resource->version() >= ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_FORCE_MONO_SINCE_VERSION) {
            stream->d->forceMono = pointer & pointer_force_mono;
            pointer &= ~pointer_force_mono;
        }
        return stream;
    }

    void zkde_screencast_unstable_v1_stream_output(Resource *resource, uint32_t streamid, struct ::wl_resource *output, uint32_t pointer) override
    {
        auto stream = createCaptureStream(resource, streamid, pointer);
        Q_EMIT q->outputScreencastRequested(stream, OutputInterface::get(output), ScreencastV1Interface::CursorMode(pointer));
    }

    void zkde_screencast_unstable_v1_stream_window(Resource *resource, uint32_t streamid, const QString &uuid, uint32_t pointer) override
    {
        auto stream = createCaptureStream(resource, streamid, pointer);
        Q_EMIT q->windowScreencastRequested(stream, uuid, ScreencastV1Interface::CursorMode(pointer));
    }
    void zkde_screencast_unstable_v1_stream_virtual_output(Resource *resource,
                                                           uint32_t streamid,
                                                           const QString &name,
                                                           int32_t width,
                                                           int32_t height,
                                                           wl_fixed_t scale,
                                                           uint32_t pointer) override
    {
        Q_EMIT q->virtualOutputScreencastRequested(createStream(resource, streamid),
                                                   name,
                                                   QString(),
                                                   {width, height},
                                                   wl_fixed_to_double(scale),
                                                   ScreencastV1Interface::CursorMode(pointer));
    }

    void zkde_screencast_unstable_v1_stream_virtual_output_with_description(Resource *resource, uint32_t streamid, const QString &name, const QString &description, int32_t width, int32_t height, wl_fixed_t scale, uint32_t pointer) override
    {
        Q_EMIT q->virtualOutputScreencastRequested(createStream(resource, streamid),
                                                   name,
                                                   description,
                                                   {width, height},
                                                   wl_fixed_to_double(scale),
                                                   ScreencastV1Interface::CursorMode(pointer));
    }

#ifdef ZKDE_SCREENCAST_UNSTABLE_V1_STREAM_VIRTUAL_OUTPUT_WITH_PROPERTIES_SINCE_VERSION
    void zkde_screencast_unstable_v1_stream_virtual_output_with_properties(Resource *resource, uint32_t streamid,
        const QString &name, const QString &description, int32_t width, int32_t height, uint32_t refresh,
        wl_fixed_t scale, uint32_t physicalWidth, uint32_t physicalHeight, uint32_t headset, uint32_t pointer) override
    {
        auto stream = createStream(resource, streamid);
        if (physicalWidth > std::numeric_limits<int>::max() || physicalHeight > std::numeric_limits<int>::max()
            || headset > 1 || (pointer != ScreencastV1Interface::Hidden && pointer != ScreencastV1Interface::Embedded && pointer != ScreencastV1Interface::Metadata)) {
            stream->sendFailed(QStringLiteral("Invalid virtual panel properties"));
            return;
        }
        const VirtualOutputProperties properties{
            .name = name,
            .description = description,
            .pixelSize = QSize(width, height),
            .refreshRate = refresh,
            .scale = wl_fixed_to_double(scale),
            .physicalSize = QSize(physicalWidth, physicalHeight),
            .splitEye = bool(headset),
        };
        if (!properties.isValid()) {
            stream->sendFailed(QStringLiteral("Invalid virtual panel properties"));
            return;
        }
        Q_EMIT q->virtualPanelScreencastRequested(stream, properties, ScreencastV1Interface::CursorMode(pointer));
    }
#endif

    void zkde_screencast_unstable_v1_stream_region(QtWaylandServer::zkde_screencast_unstable_v1::Resource *resource,
                                                   uint32_t stream,
                                                   int32_t x,
                                                   int32_t y,
                                                   uint32_t width,
                                                   uint32_t height,
                                                   wl_fixed_t scale,
                                                   uint32_t pointer) override
    {
        auto capture = createCaptureStream(resource, stream, pointer);
        Q_EMIT q->regionScreencastRequested(capture,
                                            {x, y, int(width), int(height)},
                                            wl_fixed_to_double(scale),
                                            ScreencastV1Interface::CursorMode(pointer));
    }

    void zkde_screencast_unstable_v1_destroy(Resource *resource) override
    {
        wl_resource_destroy(resource->handle);
    }

    ScreencastV1Interface *const q;
};

ScreencastV1Interface::ScreencastV1Interface(Display *display, QObject *parent)
    : QObject(parent)
    , d(new ScreencastV1InterfacePrivate(display, this))
{
}

ScreencastV1Interface::~ScreencastV1Interface() = default;

} // namespace KWin

#include "moc_screencast_v1.cpp"
