/*
    SPDX-FileCopyrightText: 2020 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "window.h"

namespace KWin
{

class WaylandWindow : public Window
{
    Q_OBJECT

public:
    WaylandWindow(SurfaceInterface *surface);

    QString captionNormal() const override;
    QString captionSuffix() const override;
    pid_t pid() const override;
    bool isClient() const override;
    bool isLockScreen() const override;
    bool isLockScreenWallpaper() const override;
    bool isLocalhost() const override;
    RectF resizeWithChecks(const RectF &geometry, const QSizeF &size) const override;
    void killWindow() override;
    QString windowRole() const override;

    virtual RectF frameRectToBufferRect(const RectF &rect) const;

    void setCaption(const QString &caption);

protected:
    bool belongsToSameApplication(const Window *other, SameApplicationChecks checks) const override;
    bool belongsToDesktop() const override;
    void updateCaption() override;
    void updateClientOutputs();
    void sendPreferredSurfaceState();
    std::unique_ptr<WindowItem> createItem(Item *parentItem) override;

    void cleanGrouping();
    void updateGeometry(const RectF &rect);
    void markAsMapped();

private:
    void updateResourceName();

    QString m_captionNormal;
    QString m_captionSuffix;
    bool m_isScreenLocker = false;
    bool m_isScreenLockerWallpaper = false;
    const pid_t m_pid;
};

} // namespace KWin
