/*
    SPDX-FileCopyrightText: 2014 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include "region_p.h"
#include "utils/resource.h"

namespace KWin
{

RegionInterface::RegionInterface(wl_resource *resource)
    : QtWaylandServer::wl_region(resource)
{
}

void RegionInterface::region_destroy_resource(Resource *)
{
    delete this;
}

void RegionInterface::region_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void RegionInterface::region_add(Resource *, int32_t x, int32_t y, int32_t width, int32_t height)
{
    if (m_complex) {
        m_region += Region(x, y, width, height);
    } else {
        m_dirty = true;
        m_rects.push_back(Rect(x, y, width, height));
    }
}

void RegionInterface::region_subtract(Resource *, int32_t x, int32_t y, int32_t width, int32_t height)
{
    m_complex = true;
    m_dirty = false;
    m_region -= Region(x, y, width, height);
}

Region RegionInterface::region()
{
    if (m_dirty) {
        m_region = Region::fromUnsortedRects(m_rects);
        m_dirty = false;
    }
    return m_region;
}

RegionInterface *RegionInterface::get(wl_resource *native)
{
    return resource_cast<RegionInterface *>(native);
}

} // namespace KWin
