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
    if (auto rects = std::get_if<QList<Rect>>(&m_builder)) [[likely]] {
        *rects += Rect(x, y, width, height);
    } else if (auto region = std::get_if<Region>(&m_builder)) {
        *region += Region(x, y, width, height);
    } else {
        Q_UNREACHABLE();
    }
}

void RegionInterface::region_subtract(Resource *, int32_t x, int32_t y, int32_t width, int32_t height)
{
    if (auto region = std::get_if<Region>(&m_builder)) {
        *region -= Region(x, y, width, height);
    } else if (auto rects = std::get_if<QList<Rect>>(&m_builder)) {
        auto &region = m_builder.emplace<Region>(Region::fromUnsortedRects(*rects));
        region -= Region(x, y, width, height);
    } else {
        Q_UNREACHABLE();
    }
}

Region RegionInterface::region() const
{
    if (const auto region = std::get_if<Region>(&m_builder)) {
        return *region;
    } else if (auto rects = std::get_if<QList<Rect>>(&m_builder)) {
        return m_builder.emplace<Region>(Region::fromUnsortedRects(*rects));
    } else {
        Q_UNREACHABLE_RETURN(Region());
    }
}

RegionInterface *RegionInterface::get(wl_resource *native)
{
    return resource_cast<RegionInterface *>(native);
}

} // namespace KWin
