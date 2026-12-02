/*
    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "singlepixel.h"

#include "wayland-single-pixel-buffer-v1-client-protocol.h"

namespace KWin::WaylandClient
{

SinglePixelBufferManager::SinglePixelBufferManager(wl_registry *registry, uint32_t name, uint32_t version)
    : m_obj(reinterpret_cast<wp_single_pixel_buffer_manager_v1 *>(wl_registry_bind(registry, name, &wp_single_pixel_buffer_manager_v1_interface, version)))
{
}

SinglePixelBufferManager::~SinglePixelBufferManager()
{
    wp_single_pixel_buffer_manager_v1_destroy(m_obj);
}

wl_buffer *SinglePixelBufferManager::create(const QColor &color) const
{
    return wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(m_obj,
                                                                    std::round(color.redF() * double(std::numeric_limits<uint32_t>::max())),
                                                                    std::round(color.greenF() * double(std::numeric_limits<uint32_t>::max())),
                                                                    std::round(color.blueF() * double(std::numeric_limits<uint32_t>::max())),
                                                                    std::round(color.alphaF() * double(std::numeric_limits<uint32_t>::max())));
}

}
