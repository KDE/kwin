/*
    SPDX-FileCopyrightText: 2026 Artem Grinev <agrinev98@gmail.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "touchscreenfilter.h"

#include "input_event.h"
#include "touch_input.h"

#include <QGuiApplication>
#include <QStyleHints>

namespace KWin
{

TouchScreenFilter::TouchScreenFilter()
    : InputEventFilter(InputFilterOrder::NotificationSwipe)
{
}

TouchScreenFilter::~TouchScreenFilter()
{
    if (m_drag) {
        m_drag->cancel();
    }
}

bool TouchScreenFilter::touchDown(TouchDownEvent *event)
{
    if (m_drag) {
        return true;
    }

    if (input()->touch()->touchPointCount() == 1) {
        m_trackedId = event->id;
        m_startPosition = event->pos;
        m_lastPosition = event->pos;
    } else {
        m_trackedId.reset();
    }
    return false;
}

bool TouchScreenFilter::touchMotion(TouchMotionEvent *event)
{
    if (event->id != m_trackedId) {
        return bool(m_drag);
    }

    if (m_drag) {
        m_drag->update(event->pos.x() - m_lastPosition.x(), event->time);
        m_lastPosition = event->pos;
        return true;
    }

    const QPointF delta = event->pos - m_startPosition;
    const qreal threshold = QGuiApplication::styleHints()->startDragDistance();

    if (std::abs(delta.x()) < threshold && std::abs(delta.y()) < threshold) {
        return false;
    }

    // Swipe is not horizontal, so we don't want to track it
    if (std::abs(delta.y()) >= std::abs(delta.x())) {
        m_trackedId.reset();
        return false;
    }

    m_drag = NotificationDrag::startAt(m_startPosition);
    if (!m_drag) {
        m_trackedId.reset();
        return false;
    }

    // We ate the touch event, so others should receive a cancel as they might depend on touch state.
    cancelClientTouch();

    m_drag->update(delta.x(), event->time);
    m_lastPosition = event->pos;
    return true;
}

bool TouchScreenFilter::touchUp(TouchUpEvent *event)
{
    const bool consumed = bool(m_drag);

    if (m_drag && event->id == m_trackedId) {
        m_drag->finish(event->time);
        m_trackedId.reset();
    }
    if (input()->touch()->touchPointCount() == 0) {
        m_drag.reset();
        m_trackedId.reset();
    }
    return consumed;
}

bool TouchScreenFilter::touchCancel()
{
    // Skip our own cancel event
    if (m_syntheticCancel) {
        return false;
    }

    if (m_drag) {
        m_drag->cancel();
        m_drag.reset();
    }
    m_trackedId.reset();
    return false;
}

void TouchScreenFilter::cancelClientTouch()
{
    m_syntheticCancel = true;
    input()->processFilters(&InputEventFilter::touchCancel);
    m_syntheticCancel = false;
}

} // namespace KWin
