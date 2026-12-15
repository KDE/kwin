/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 1999, 2000 Matthias Ettrich <ettrich@kde.org>
    SPDX-FileCopyrightText: 2003 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <kwin_export.h>

#include <QDBusContext>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariant>

#include <memory>

class KNotification;

namespace KWin
{

class XdgToplevelWindow;
class XdgSessionStorageV1;

class SessionManager : public QObject, public QDBusContext
{
    Q_OBJECT

public:
    SessionManager(QObject *parent);
    ~SessionManager() override;

    KWIN_EXPORT void saveWaylandWindowSession();
    QVariant takeWaylandWindowSession(const QString &appId, const QString &title);

public Q_SLOTS: // DBus API
    bool closeWaylandWindows();
    void quit();

private:
    void updateWaylandCancelNotification();

    QList<XdgToplevelWindow *> m_pendingWindows;
    QTimer m_closeTimer;
    QTimer m_logoutAnywayTimer;
    std::unique_ptr<QObject> m_closingWindowsGuard;
    QPointer<KNotification> m_cancelNotification;
    std::unique_ptr<XdgSessionStorageV1> m_waylandSessionStorage;
    QStringList m_restoreAppIds;
};

} // namespace KWin
