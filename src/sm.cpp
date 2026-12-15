/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 1999, 2000 Matthias Ettrich <ettrich@kde.org>
    SPDX-FileCopyrightText: 2003 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "sm.h"

#include "sessionadaptor.h"
#include "wayland/surface.h"
#include "wayland/xdgsession_v1.h"
#include "workspace.h"
#include "xdgshellwindow.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>

#include <algorithm>

#if KWIN_BUILD_NOTIFICATIONS
#include <KLocalizedString>
#include <KNotification>
#include <KService>
#endif

using namespace Qt::StringLiterals;

namespace KWin
{

static const QString s_waylandSessionIndex = QStringLiteral("index");
static const QString s_waylandSessionApps = QStringLiteral("applications");

static QString waylandApplicationSessionId(const QString &appId)
{
    return QStringLiteral("app:") + appId;
}

SessionManager::SessionManager(QObject *parent)
    : QObject(parent)
    , m_waylandSessionStorage(std::make_unique<XdgSessionStorageV1>(QStringLiteral("kwin-implicit-session"), 5 * 1024 * 1024, 512))
{
    XdgSessionDataV1 index(m_waylandSessionStorage.get(), s_waylandSessionIndex);
    m_restoreAppIds = index.read(s_waylandSessionApps).toStringList();
    new SessionAdaptor(this);
    QDBusConnection::sessionBus().registerObject(QStringLiteral("/Session"), this);
}

SessionManager::~SessionManager() = default;

void SessionManager::saveWaylandWindowSession()
{
    // Collect the entire snapshot before sending close requests, which can destroy windows.
    QHash<QString, QHash<QString, QVariantList>> applications;
    for (Window *window : workspace()->windows()) {
        auto toplevel = qobject_cast<XdgToplevelWindow *>(window);
        if (!toplevel || !toplevel->surface()->isMapped()) {
            continue;
        }
        const QString appId = toplevel->shellSurface()->appId();
        if (!appId.isEmpty()) {
            applications[appId][toplevel->shellSurface()->title()].append(XdgToplevelSessionData::save(toplevel));
        }
    }

    XdgSessionDataV1 index(m_waylandSessionStorage.get(), s_waylandSessionIndex);
    const QStringList previousApps = index.read(s_waylandSessionApps).toStringList();
    for (const QString &appId : previousApps) {
        XdgSessionDataV1 data(m_waylandSessionStorage.get(), waylandApplicationSessionId(appId));
        data.remove();
    }
    for (auto app = applications.cbegin(); app != applications.cend(); ++app) {
        XdgSessionDataV1 data(m_waylandSessionStorage.get(), waylandApplicationSessionId(app.key()));
        data.remove();
        for (auto window = app->cbegin(); window != app->cend(); ++window) {
            data.write(window.key(), window.value());
        }
    }
    index.write(s_waylandSessionApps, applications.keys());
    // This snapshot is for the next startup, not windows opened during logout.
    m_restoreAppIds.clear();
}

QVariant SessionManager::takeWaylandWindowSession(const QString &appId, const QString &title)
{
    if (appId.isEmpty() || !m_restoreAppIds.contains(appId)) {
        return {};
    }

    XdgSessionDataV1 data(m_waylandSessionStorage.get(), waylandApplicationSessionId(appId));
    QVariantList windows = data.read(title).toList();
    if (windows.isEmpty()) {
        return {};
    }
    const QVariant result = windows.takeFirst();
    if (windows.isEmpty()) {
        data.remove(title);
    } else {
        data.write(title, windows);
    }
    return result;
}

bool SessionManager::closeWaylandWindows()
{
    Q_ASSERT(calledFromDBus());

    if (m_closingWindowsGuard) {
        sendErrorReply(QDBusError::Failed, u"Operation already in progress"_s);
        return false;
    }

    m_closingWindowsGuard = std::make_unique<QObject>();
    qCDebug(KWIN_CORE) << "Closing windows";

    saveWaylandWindowSession();

    auto dbusMessage = message();
    setDelayedReply(true);

    const auto windows = workspace()->windows();
    m_pendingWindows.clear();
    m_pendingWindows.reserve(windows.size());
    for (const auto window : windows) {
        if (auto toplevelWindow = qobject_cast<XdgToplevelWindow *>(window)) {
            connect(toplevelWindow, &XdgToplevelWindow::closed, m_closingWindowsGuard.get(), [this, toplevelWindow, dbusMessage] {
                m_pendingWindows.removeOne(toplevelWindow);
                if (m_pendingWindows.empty()) {
#if KWIN_BUILD_NOTIFICATIONS
                    if (m_cancelNotification) {
                        m_cancelNotification->close();
                        m_cancelNotification = nullptr;
                    }
#endif
                    m_closeTimer.stop();
                    m_logoutAnywayTimer.stop();
                    m_closingWindowsGuard.reset();
                    QDBusConnection::sessionBus().send(dbusMessage.createReply(true));
                } else {
                    updateWaylandCancelNotification();
                }
            });
            m_pendingWindows.push_back(toplevelWindow);
            toplevelWindow->closeWindow();
        }
    }

    if (m_pendingWindows.empty()) {
        m_closingWindowsGuard.reset();
        QDBusConnection::sessionBus().send(dbusMessage.createReply(true));
        return true;
    }

    m_closeTimer.start(std::chrono::seconds(10));
    m_closeTimer.setSingleShot(true);
    connect(&m_closeTimer, &QTimer::timeout, m_closingWindowsGuard.get(), [this, dbusMessage] {
#if KWIN_BUILD_NOTIFICATIONS
        m_cancelNotification = new KNotification("cancellogout", KNotification::DefaultEvent | KNotification::Persistent);
        updateWaylandCancelNotification();
        auto cancel = m_cancelNotification->addAction(i18nc("@action:button", "Cancel Logout"));
        auto quit = m_cancelNotification->addAction(i18nc("@action::button", "Log Out Anyway"));
        connect(cancel, &KNotificationAction::activated, m_closingWindowsGuard.get(), [dbusMessage, this] {
            m_closingWindowsGuard.reset();
            QDBusConnection::sessionBus().send(dbusMessage.createReply(false));
        });
        connect(quit, &KNotificationAction::activated, m_closingWindowsGuard.get(), [dbusMessage, this] {
            m_closingWindowsGuard.reset();
            QDBusConnection::sessionBus().send(dbusMessage.createReply(true));
        });
        connect(m_cancelNotification, &KNotification::closed, m_closingWindowsGuard.get(), [dbusMessage, this] {
            m_closingWindowsGuard.reset();
            QDBusConnection::sessionBus().send(dbusMessage.createReply(false));
        });
        m_cancelNotification->sendEvent();
#else
        m_closingWindowsGuard.reset();
        QDBusConnection::sessionBus().send(dbusMessage.createReply(false));
#endif
    });

    m_logoutAnywayTimer.start(std::chrono::minutes(2));
    m_logoutAnywayTimer.setSingleShot(true);
    connect(&m_logoutAnywayTimer, &QTimer::timeout, m_closingWindowsGuard.get(), [this, dbusMessage] {
        qCInfo(KWIN_CORE) << "Not all windows have closed, logging out anyway";
        m_closingWindowsGuard.reset();
        QDBusConnection::sessionBus().send(dbusMessage.createReply(true));
    });
    return true;
}

void SessionManager::updateWaylandCancelNotification()
{
#if KWIN_BUILD_NOTIFICATIONS
    if (!m_cancelNotification) {
        return;
    }

    QStringList apps;
    apps.reserve(m_pendingWindows.size());
    std::transform(m_pendingWindows.cbegin(), m_pendingWindows.cend(), std::back_inserter(apps), [](const XdgToplevelWindow *window) -> QString {
        const auto service = KService::serviceByDesktopName(window->desktopFileName());
        return QStringLiteral("• ") + (service ? service->name() : window->caption());
    });
    apps.removeDuplicates();

    qCDebug(KWIN_CORE) << "Not closed windows" << apps;
    m_cancelNotification->setText(i18n("The following applications did not close:\n%1\nLogging out anyway in 2 minutes.", apps.join('\n')));
#endif
}

void SessionManager::quit()
{
    qApp->quit();
}

} // namespace KWin

#include "moc_sm.cpp"
