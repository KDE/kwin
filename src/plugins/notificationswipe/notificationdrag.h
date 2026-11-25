/*
    SPDX-FileCopyrightText: 2026 Artem Grinev <agrinev98@gmail.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

#include <QObject>
#include <QPointF>
#include <QPointer>

#include <chrono>
#include <memory>

namespace KWin
{

class PlasmaShellSurfaceInterface;
class Window;

/**
 * Drags a notification towards the screen edge it sits at, dismissing it once dragged far enough.
 * A notification centered horizontally on the screen can be dismissed towards either edge.
 */
class NotificationDrag : public QObject
{
    Q_OBJECT

public:
    static std::unique_ptr<NotificationDrag> startAt(const QPointF &position);
    ~NotificationDrag() override;

    void update(qreal delta, std::chrono::microseconds time);
    void finish(std::chrono::microseconds time);
    void cancel();

private:
    explicit NotificationDrag(Window *notification);

    void sendFinished();
    bool isFlick(std::chrono::microseconds time) const;

    QPointer<Window> m_window;
    const QPointF m_initialPosition;
    // The edges the notification can be dismissed towards
    Qt::Edges m_edges = Qt::RightEdge;

    // Horizontal, in logical pixels, positive to the right
    qreal m_offset = 0.0;
    // Horizontal, in notification widths per second, positive to the right
    qreal m_velocity = 0.0;
    std::chrono::microseconds m_lastUpdateTime = std::chrono::microseconds::zero();
    QPointer<PlasmaShellSurfaceInterface> m_shellSurface;
};

} // namespace KWin
