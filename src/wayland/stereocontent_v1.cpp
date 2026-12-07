/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include "stereocontent_v1.h"

#include "display.h"
#include "effect/globals.h"
#include "subcompositor.h"
#include "surface.h"
#include "surface_p.h"

#include <algorithm>

namespace KWin
{

static constexpr uint32_t s_version = 7;

static constexpr StereoContent toStereoContent(uint32_t content)
{
    return content == StereoContentSideBySideFull ? StereoContentSideBySideFull : StereoContentNone;
}

StereoContentManagerV1::StereoContentManagerV1(Display *display, QObject *parent)
    : QObject(parent)
    , QtWaylandServer::kde_stereo_content_manager_v1(*display, s_version)
{
}

void StereoContentManagerV1::kde_stereo_content_manager_v1_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void StereoContentManagerV1::kde_stereo_content_manager_v1_create(Resource *resource, uint32_t id, ::wl_resource *surface)
{
    SurfaceInterface *surf = SurfaceInterface::get(surface);
    SurfaceInterfacePrivate *priv = SurfaceInterfacePrivate::get(surf);
    if (priv->stereoContent) {
        wl_resource_post_error(resource->handle, error_already_declared, "wl_surface already has a stereo content declaration");
        return;
    }
    priv->stereoContent = new StereoContentSurfaceV1(resource->client(), id, resource->version(), surf);
}

void StereoContentManagerV1::kde_stereo_content_manager_v1_get_depth(Resource *resource, uint32_t id, ::wl_resource *surface)
{
    SurfaceInterface *surf = SurfaceInterface::get(surface);
    auto depth = new StereoDepthSurfaceV1(resource->client(), id, resource->version(), surf);
    SurfaceInterfacePrivate::get(surf)->stereoDepths.append(depth);
    // the window's depth states are made from its top-level surface: a subsurface that starts
    // following later is announced up to the top-level, so the update that tells it comes
    for (SurfaceInterface *followed = surf; followed;) {
        Q_EMIT followed->stereoDepthFollowed();
        const SubSurfaceInterface *sub = followed->subSurface();
        followed = sub ? sub->parentSurface() : nullptr;
    }
    // a surface whose state is known tells a new follower at once
    if (const auto state = SurfaceInterfacePrivate::get(surf)->stereoDepthState) {
        depth->sendState(state->awake, state->outputEdges, state->sunk, state->popped, state->outputWidth, state->outputId, state->elementLimit);
    }
}

StereoContentSurfaceV1::StereoContentSurfaceV1(wl_client *client, uint32_t id, uint32_t version, SurfaceInterface *surface)
    : QtWaylandServer::kde_stereo_content_v1(client, id, version)
    , m_surface(surface)
{
}

StereoContentSurfaceV1::~StereoContentSurfaceV1()
{
    if (m_surface) {
        const auto priv = SurfaceInterfacePrivate::get(m_surface);
        priv->stereoContent = nullptr;
        priv->pending->stereoContent = StereoContentNone;
        priv->pending->stereoContentOneViewWide = false;
        priv->pending->stereoViewSource.reset();
        priv->pending->committed |= SurfaceState::Field::StereoContent;
    }
}

void StereoContentSurfaceV1::kde_stereo_content_v1_destroy_resource(Resource *resource)
{
    delete this;
}

void StereoContentSurfaceV1::kde_stereo_content_v1_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void StereoContentSurfaceV1::kde_stereo_content_v1_set_content(Resource *resource, uint32_t content)
{
    if (!m_surface) {
        wl_resource_post_error(resource->handle, error_no_surface, "wl_surface was destroyed before a set_content request");
        return;
    }
    const auto priv = SurfaceInterfacePrivate::get(m_surface);
    priv->pending->stereoContent = toStereoContent(content);
    if (priv->pending->stereoContent == StereoContentNone) {
        priv->pending->stereoViewSource.reset();
    }
    priv->pending->stereoContentOneViewWide = resource->version() >= 2;
    priv->pending->committed |= SurfaceState::Field::StereoContent;
}

void StereoContentSurfaceV1::postBadSource()
{
    wl_resource_post_error(resource()->handle, error_bad_source, "per-view source rectangle is outside the native view");
}

void StereoContentSurfaceV1::kde_stereo_content_v1_set_view_source(Resource *resource, wl_fixed_t x, wl_fixed_t y, wl_fixed_t width, wl_fixed_t height)
{
    if (!m_surface) {
        wl_resource_post_error(resource->handle, error_no_surface, "wl_surface was destroyed before set_view_source");
        return;
    }
    const auto priv = SurfaceInterfacePrivate::get(m_surface);
    if (x == wl_fixed_from_int(-1) && y == x && width == x && height == x) {
        priv->pending->stereoViewSource.reset();
    } else if (x < 0 || y < 0 || width <= 0 || height <= 0) {
        postBadSource();
        return;
    } else {
        priv->pending->stereoViewSource = RectF(wl_fixed_to_double(x), wl_fixed_to_double(y),
                                              wl_fixed_to_double(width), wl_fixed_to_double(height));
    }
    priv->pending->committed |= SurfaceState::Field::StereoContent;
}

// orders the places set by several objects of one surface
static quint64 s_placeSerial = 0;

StereoDepthSurfaceV1::StereoDepthSurfaceV1(wl_client *client, uint32_t id, uint32_t version, SurfaceInterface *surface)
    : QtWaylandServer::kde_stereo_depth_v1(client, id, version)
    , m_surface(surface)
{
}

StereoDepthSurfaceV1::~StereoDepthSurfaceV1()
{
    if (m_surface) {
        const auto priv = SurfaceInterfacePrivate::get(m_surface);
        priv->stereoDepths.removeOne(this);
        // what this object marked or declared is withdrawn on the next commit
        if (m_desktopDepth || m_place) {
            m_desktopDepth = false;
            m_place.reset();
            priv->updatePendingStereoDepth();
        }
    }
}

bool StereoDepthSurfaceV1::desktopDepth() const
{
    return m_desktopDepth;
}

std::optional<qreal> StereoDepthSurfaceV1::place() const
{
    return m_place;
}

quint64 StereoDepthSurfaceV1::placeSerial() const
{
    return m_placeSerial;
}

void StereoDepthSurfaceV1::sendState(bool awake, uint32_t outputEdges, qreal sunk, qreal popped, uint32_t outputWidth, const QUuid &outputId,
                                     const std::pair<qreal, qreal> &elementLimit)
{
    if (!m_surface) {
        return;
    }
    const auto state = std::make_pair(awake, outputEdges);
    if (m_sent != state) {
        m_sent = state;
        send_depth_state(awake ? 1 : 0, outputEdges);
    }
    const auto limits = std::make_pair(sunk, popped);
    const auto output = std::make_pair(outputWidth, outputId);
    const bool hasOutputWidth = resource()->version() >= KDE_STEREO_DEPTH_V1_OUTPUT_WIDTH_SINCE_VERSION;
    // since version 7 the element limit opens the group that depth_limits ends
    const bool hasElementLimit = resource()->version() >= KDE_STEREO_DEPTH_V1_ELEMENT_LIMIT_SINCE_VERSION;
    if (resource()->version() >= KDE_STEREO_DEPTH_V1_DEPTH_LIMITS_SINCE_VERSION
        && (m_sentLimits != limits || (hasOutputWidth && m_sentOutput != output) || (hasElementLimit && m_sentElementLimit != elementLimit))) {
        m_sentLimits = limits;
        m_sentOutput = output;
        m_sentElementLimit = elementLimit;
        if (hasElementLimit) {
            send_element_limit(wl_fixed_from_double(elementLimit.first), wl_fixed_from_double(elementLimit.second));
        }
        if (hasOutputWidth) {
            send_output_width(outputWidth);
        }
        send_depth_limits(wl_fixed_from_double(sunk), wl_fixed_from_double(popped));
    }
}

void StereoDepthSurfaceV1::kde_stereo_depth_v1_destroy_resource(Resource *resource)
{
    delete this;
}

void StereoDepthSurfaceV1::kde_stereo_depth_v1_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void StereoDepthSurfaceV1::kde_stereo_depth_v1_set_desktop_depth(Resource *resource, uint32_t desktopDepth)
{
    // inert once the surface is gone
    if (!m_surface) {
        return;
    }
    m_desktopDepth = desktopDepth != 0;
    SurfaceInterfacePrivate::get(m_surface)->updatePendingStereoDepth();
}

void StereoDepthSurfaceV1::kde_stereo_depth_v1_set_place(Resource *resource, wl_fixed_t depth)
{
    if (!m_surface) {
        return;
    }
    m_place = std::clamp(wl_fixed_to_double(depth), -1.0, 1.0);
    m_placeSerial = ++s_placeSerial;
    SurfaceInterfacePrivate::get(m_surface)->updatePendingStereoDepth();
}

void StereoDepthSurfaceV1::kde_stereo_depth_v1_unset_place(Resource *resource)
{
    if (!m_surface) {
        return;
    }
    m_place.reset();
    SurfaceInterfacePrivate::get(m_surface)->updatePendingStereoDepth();
}

}
