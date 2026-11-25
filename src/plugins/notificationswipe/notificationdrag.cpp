/*
    SPDX-FileCopyrightText: 2026 Artem Grinev <agrinev98@gmail.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "notificationdrag.h"

#include "core/output.h"
#include "effect/effecthandler.h"
#include "effect/effectwindow.h"
#include "wayland/plasmashell.h"
#include "window.h"
#include "workspace.h"

namespace KWin
{

// Fraction of the notification width
static constexpr qreal s_dismissRatio = 0.5;

static constexpr qreal s_overscrollDistance = 50;
static constexpr qreal s_overscrollSpeed = 0.5;

// Maps the finger's offset to the notification's like
// Qt Quick Flickable's EaseOvershoot (qtdeclarative/src/quick/items/qquickflickable.cpp)
static qreal overscroll(qreal offset)
{
    return s_overscrollDistance * std::atan(offset * s_overscrollSpeed / s_overscrollDistance);
}

static Qt::Edge edgeTowards(qreal offset)
{
    return offset < 0 ? Qt::LeftEdge : Qt::RightEdge;
}

// Notification widths per second
static constexpr qreal s_flickVelocity = 0.25;
// Movement older than this when the fingers are lifted doesn't count as a flick
static constexpr std::chrono::milliseconds s_flickTimeout(50);

std::unique_ptr<NotificationDrag> NotificationDrag::startAt(const QPointF &position)
{
    Window *notification = workspace()->findWindow([&position](const Window *window) {
        return (window->isNotification() || window->isCriticalNotification()) && window->frameGeometry().contains(position);
    });
    if (!notification) {
        return nullptr;
    }
    return std::unique_ptr<NotificationDrag>(new NotificationDrag(notification));
}

NotificationDrag::NotificationDrag(Window *notification)
    : m_window(notification)
    , m_initialPosition(notification->frameGeometry().topLeft())
{
    if (const LogicalOutput *output = notification->output()) {
        const RectF rect = notification->frameGeometry();
        const qreal screenCenter = output->geometryF().center().x();
        if (rect.left() < screenCenter && screenCenter < rect.right()) {
            m_edges = Qt::LeftEdge | Qt::RightEdge;
        } else {
            m_edges = edgeTowards(rect.center().x() - screenCenter);
        }
    }

    connect(notification, &Window::closed, this, [this] {
        m_window = nullptr;
    });

    if (auto shellSurface = PlasmaShellSurfaceInterface::get(notification->surface())) {
        shellSurface->startNotificationDrag();
        m_shellSurface = shellSurface;
    }
}

NotificationDrag::~NotificationDrag()
{
    sendFinished();
}

void NotificationDrag::sendFinished()
{
    if (m_shellSurface) {
        m_shellSurface->finishNotificationDrag();
        m_shellSurface.clear();
    }
}

void NotificationDrag::update(qreal delta, std::chrono::microseconds time)
{
    if (!m_window) {
        return;
    }

    const qreal width = m_window->frameGeometry().width();
    m_offset += delta;
    const bool dismissable = !m_window->isCriticalNotification() && m_edges.testFlag(edgeTowards(m_offset));
    const qreal offset = dismissable ? m_offset : overscroll(m_offset);

    const auto elapsed = std::chrono::duration<qreal>(time - m_lastUpdateTime);
    if (m_lastUpdateTime.count() && elapsed.count() > 0) {
        m_velocity = delta / width / elapsed.count();
    }
    m_lastUpdateTime = time;

    m_window->move(m_initialPosition + QPointF(offset, 0));
    m_window->setOpacity(std::clamp(1.0 - std::abs(offset) / width, 0.0, 1.0));
}

bool NotificationDrag::isFlick(std::chrono::microseconds time) const
{
    return m_edges.testFlag(edgeTowards(m_velocity))
        && std::abs(m_velocity) >= s_flickVelocity
        && time - m_lastUpdateTime <= s_flickTimeout;
}

void NotificationDrag::finish(std::chrono::microseconds time)
{
    if (!m_window) {
        return;
    }

    const bool draggedFarEnough = m_edges.testFlag(edgeTowards(m_offset))
        && std::abs(m_offset) > m_window->frameGeometry().width() * s_dismissRatio;
    if (m_window->isCriticalNotification() || (!draggedFarEnough && !isFlick(time))) {
        cancel();
        return;
    }

    Window *window = m_window;
    m_window = nullptr;
    if (EffectWindow *effectWindow = window->effectWindow()) {
        // Let the closing animation continue in the direction of the swipe
        const qreal direction = isFlick(time) ? m_velocity : m_offset;
        effectWindow->setData(NotificationDismissDirectionRole, QPointF(direction < 0 ? -1 : 1, 0));
    }
    sendFinished();
    window->closeWindow();
}

void NotificationDrag::cancel()
{
    if (!m_window) {
        return;
    }

    m_window->move(m_initialPosition);
    m_window->setOpacity(1.0);
    m_window = nullptr;
}

} // namespace KWin
