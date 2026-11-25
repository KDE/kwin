/*
    SPDX-FileCopyrightText: 2026 Artem Grinev <agrinev98@gmail.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "notificationswipe.h"
#include "input.h"
#include "touchpadswipefilter.h"
#include "touchscreenfilter.h"

namespace KWin
{

NotificationSwipe::NotificationSwipe()
    : m_touchpadFilter(std::make_unique<TouchpadSwipeFilter>())
    , m_touchscreenFilter(std::make_unique<TouchScreenFilter>())
{
    input()->installInputEventFilter(m_touchpadFilter.get());
    input()->installInputEventFilter(m_touchscreenFilter.get());
}

NotificationSwipe::~NotificationSwipe()
{
    if (input()) {
        input()->uninstallInputEventFilter(m_touchpadFilter.get());
        input()->uninstallInputEventFilter(m_touchscreenFilter.get());
    }
}

} // namespace KWin
