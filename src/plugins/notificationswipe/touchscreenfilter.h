/*
    SPDX-FileCopyrightText: 2026 Artem Grinev <agrinev98@gmail.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

#include "input.h"
#include "notificationdrag.h"

#include <QPointF>

#include <optional>

namespace KWin
{

/**
 * Drags notifications with a single-finger horizontal touchscreen swipe.
 */
class TouchScreenFilter : public InputEventFilter
{
public:
    TouchScreenFilter();
    ~TouchScreenFilter() override;

    bool touchDown(TouchDownEvent *event) override;
    bool touchMotion(TouchMotionEvent *event) override;
    bool touchUp(TouchUpEvent *event) override;
    bool touchCancel() override;

private:
    /**
     * Cancels the touch sequence for the client and the other filters, while we keep consuming it.
     * @see GlobalShortcutFilter::touchDown, which does the same for fullscreen touch gestures
     */
    void cancelClientTouch();
    bool m_syntheticCancel = false;

    std::optional<qint32> m_trackedId;
    QPointF m_startPosition;
    QPointF m_lastPosition;
    std::unique_ptr<NotificationDrag> m_drag;
};

} // namespace KWin
