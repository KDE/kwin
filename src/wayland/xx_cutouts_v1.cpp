/*
    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include "xx_cutouts_v1.h"

#include "display.h"
#include "surface_p.h"

namespace KWin
{

CutoutsManagerV1::CutoutsManagerV1(Display *display, QObject *parent)
    : QObject(parent)
    , QtWaylandServer::xx_cutouts_manager_v1(*display, 1)
{
}

void CutoutsManagerV1::xx_cutouts_manager_v1_get_cutouts(Resource *resource, uint32_t id, struct ::wl_resource *surface)
{
    const auto surf = SurfaceInterface::get(surface);
    const auto priv = SurfaceInterfacePrivate::get(surf);
    if (!priv->cutouts) {
        priv->cutouts = std::make_unique<CutoutsV1>(surf);
    }
    priv->cutouts->add(resource->client(), id, resource->version());
    Q_EMIT surf->cutoutsCreated();
}

CutoutsV1::CutoutsV1(SurfaceInterface *surface)
    : m_surface(surface)
{
}

CutoutsV1::~CutoutsV1()
{
}

void CutoutsV1::setCutouts(const QList<RectF> &cutouts, BorderRadius corners)
{
    uint32_t id = 1;
    for (const RectF &box : cutouts) {
        const Rect surfaceLocal = box.scaled(1 / m_surface->compositorToClientScale()).rounded();
        if (surfaceLocal.isEmpty()) {
            continue;
        }
        for (const auto &resource : resourceMap()) {
            send_cutout_box(resource->handle,
                            surfaceLocal.x(), surfaceLocal.y(),
                            surfaceLocal.width(), surfaceLocal.height(),
                            type_cutout, id++);
        }
    }
    if (corners.topLeft()) {
        const uint32_t radius = std::round(corners.topLeft() / m_surface->compositorToClientScale());
        for (const auto &resource : resourceMap()) {
            send_cutout_corner(resource->handle, corner_position_top_left, radius, id++);
        }
    }
    if (corners.topRight()) {
        const uint32_t radius = std::round(corners.topRight() / m_surface->compositorToClientScale());
        for (const auto &resource : resourceMap()) {
            send_cutout_corner(resource->handle, corner_position_top_right, radius, id++);
        }
    }
    if (corners.bottomRight()) {
        const uint32_t radius = std::round(corners.bottomRight() / m_surface->compositorToClientScale());
        for (const auto &resource : resourceMap()) {
            send_cutout_corner(resource->handle, corner_position_bottom_right, radius, id++);
        }
    }
    if (corners.bottomLeft()) {
        const uint32_t radius = std::round(corners.bottomLeft() / m_surface->compositorToClientScale());
        for (const auto &resource : resourceMap()) {
            send_cutout_corner(resource->handle, corner_position_bottom_left, radius, id++);
        }
    }
    for (const auto &resource : resourceMap()) {
        send_configure(resource->handle);
    }
}

void CutoutsV1::xx_cutouts_v1_set_unhandled(Resource *resource, wl_array *unhandled)
{
    // intentionally left empty, should be removed in future versions of the protocol
}

}
