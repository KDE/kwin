/*
    SPDX-FileCopyrightText: 2026 Xaver Hugl <xaver.hugl@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "kwin_export.h"
#include <QColor>

struct wl_registry;
struct wl_buffer;
struct wp_single_pixel_buffer_manager_v1;

namespace KWin::WaylandClient
{

class KWIN_EXPORT SinglePixelBufferManager
{
public:
    explicit SinglePixelBufferManager(wl_registry *registry, uint32_t name, uint32_t version);
    ~SinglePixelBufferManager();

    wl_buffer *create(const QColor &color) const;

private:
    wp_single_pixel_buffer_manager_v1 *const m_obj;
};

}
