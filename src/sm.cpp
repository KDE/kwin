/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 1999, 2000 Matthias Ettrich <ettrich@kde.org>
    SPDX-FileCopyrightText: 2003 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "sm.h"

#include <cstdlib>
#include <kconfig.h>
#include <pwd.h>
#include <unistd.h>

#include "virtualdesktops.h"
#include "wayland/clientconnection.h"
#include "wayland/surface.h"
#include "wayland/xdgsession_v1.h"
#include "wayland_server.h"
#include "workspace.h"
#include "xdgshellwindow.h"
#include <KSharedConfig>
#include <QDebug>
#include <QRegularExpression>
#include <QSet>
#if KWIN_BUILD_X11
#include "x11window.h"
#endif

#include <QMetaEnum>
#include <QSessionManager>
#if KWIN_BUILD_NOTIFICATIONS
#include <KLocalizedString>
#include <KNotification>
#include <KService>
#endif

#include "sessionadaptor.h"

using namespace Qt::StringLiterals;

namespace KWin
{

static KConfig *sessionConfig(QString id, QString key)
{
    static KConfig *config = nullptr;
    static QString lastId;
    static QString lastKey;
    static QString pattern = QString(QLatin1StringView("session/%1_%2_%3")).arg(qApp->applicationName());
    if (id != lastId || key != lastKey) {
        delete config;
        config = nullptr;
    }
    lastId = id;
    lastKey = key;
    if (!config) {
        config = new KConfig(pattern.arg(id, key), KConfig::SimpleConfig);
    }
    return config;
}

static const char *const window_type_names[] = {
    "Unknown", "Normal", "Desktop", "Dock", "Toolbar", "Menu", "Dialog",
    "Override", "TopMenu", "Utility", "Splash"};
// change also the two functions below when adding new entries

#if KWIN_BUILD_X11
static const char *windowTypeToTxt(WindowType type)
{
    if (type >= WindowType::Unknown && type <= WindowType::Splash) {
        return window_type_names[int(type) + 1]; // +1 (unknown==-1)
    }
    if (type == WindowType::Undefined) { // undefined (not really part of WindowType)
        return "Undefined";
    }
    qFatal("Unknown Window Type");
    return nullptr;
}
#endif

static WindowType txtToWindowType(const char *txt)
{
    for (int i = int(WindowType::Unknown); i <= int(WindowType::Splash); ++i) {
        if (qstrcmp(txt, window_type_names[i + 1]) == 0) { // +1
            return static_cast<WindowType>(i);
        }
    }
    return WindowType::Undefined;
}

/**
 * Stores the current session in the config file
 *
 * @see loadSessionInfo
 */
void SessionManager::storeSession(const QString &sessionName, SMSavePhase phase)
{
    qCDebug(KWIN_CORE) << "storing session" << sessionName << "in phase" << phase;
    KConfig *config = sessionConfig(sessionName, QString());

    KConfigGroup cg(config, QStringLiteral("Session"));
    int count = 0;
    int active_client = -1;

#if KWIN_BUILD_X11
    const QList<Window *> windows = workspace()->windows();
    for (auto it = windows.begin(); it != windows.end(); ++it) {
        X11Window *c = qobject_cast<X11Window *>(*it);
        if (!c || c->isUnmanaged()) {
            continue;
        }
        if (c->windowType() > WindowType::Splash) {
            // window types outside this are not tooltips/menus/OSDs
            // typically these will be unmanaged and not in this list anyway, but that is not enforced
            continue;
        }
        QByteArray sessionId = c->sessionId();
        QString wmCommand = c->wmCommand();
        if (sessionId.isEmpty()) {
            // remember also applications that are not XSMP capable
            // and use the obsolete WM_COMMAND / WM_SAVE_YOURSELF
            if (wmCommand.isEmpty()) {
                continue;
            }
        }
        count++;
        if (c->isActive()) {
            active_client = count;
        }
        if (phase == SMSavePhase2 || phase == SMSavePhase2Full) {
            storeClient(cg, count, c);
        }
    }
#endif
    if (phase == SMSavePhase0) {
        // it would be much simpler to save these values to the config file,
        // but both Qt and KDE treat phase1 and phase2 separately,
        // which results in different sessionkey and different config file :(
        m_sessionActiveClient = active_client;
        m_sessionDesktop = VirtualDesktopManager::self()->current();
    } else if (phase == SMSavePhase2) {
        cg.writeEntry("count", count);
        cg.writeEntry("active", m_sessionActiveClient);
        cg.writeEntry("desktop", m_sessionDesktop);
    } else { // SMSavePhase2Full
        cg.writeEntry("count", count);
        cg.writeEntry("active", m_sessionActiveClient);
    }
    config->sync(); // it previously did some "revert to defaults" stuff for phase1 I think
}

#if KWIN_BUILD_X11
void SessionManager::storeClient(KConfigGroup &cg, int num, X11Window *c)
{
    c->setSessionActivityOverride(false); // make sure we get the real values
    QString n = QString::number(num);
    cg.writeEntry(QLatin1StringView("sessionId") + n, c->sessionId().constData());
    cg.writeEntry(QLatin1StringView("windowRole") + n, c->windowRole());
    cg.writeEntry(QLatin1StringView("wmCommand") + n, c->wmCommand());
    cg.writeEntry(QLatin1StringView("resourceName") + n, c->resourceName());
    cg.writeEntry(QLatin1StringView("resourceClass") + n, c->resourceClass());
    cg.writeEntry(QLatin1StringView("geometry") + n, QRectF(c->calculateGravitation(true), c->clientSize()).toRect()); // FRAME
    cg.writeEntry(QLatin1StringView("restore") + n, QRectF(c->geometryRestore()));
    cg.writeEntry(QLatin1StringView("fsrestore") + n, QRectF(c->fullscreenGeometryRestore()));
    cg.writeEntry(QLatin1StringView("maximize") + n, (int)c->maximizeMode());
    cg.writeEntry(QLatin1StringView("fullscreen") + n, (int)c->fullScreenMode());
    cg.writeEntry(QLatin1StringView("desktop") + n, c->desktopId());
    // the config entry is called "iconified" for back. comp. reasons
    // (kconf_update script for updating session files would be too complicated)
    cg.writeEntry(QLatin1StringView("iconified") + n, c->isMinimized());
    cg.writeEntry(QLatin1StringView("opacity") + n, c->opacity());
    // the config entry is called "sticky" for back. comp. reasons
    cg.writeEntry(QLatin1StringView("sticky") + n, c->isOnAllDesktops());
    // the config entry is called "staysOnTop" for back. comp. reasons
    cg.writeEntry(QLatin1StringView("staysOnTop") + n, c->keepAbove());
    cg.writeEntry(QLatin1StringView("keepBelow") + n, c->keepBelow());
    cg.writeEntry(QLatin1StringView("skipTaskbar") + n, c->originalSkipTaskbar());
    cg.writeEntry(QLatin1StringView("skipPager") + n, c->skipPager());
    cg.writeEntry(QLatin1StringView("skipSwitcher") + n, c->skipSwitcher());
    cg.writeEntry(QLatin1StringView("decorationPolicy") + n, uint(c->decorationPolicy()));
    cg.writeEntry(QLatin1StringView("windowType") + n, windowTypeToTxt(c->windowType()));
    cg.writeEntry(QLatin1StringView("shortcut") + n, c->shortcut().toString());
    cg.writeEntry(QLatin1StringView("stackingOrder") + n, workspace()->unconstrainedStackingOrder().indexOf(c));
    cg.writeEntry(QLatin1StringView("activities") + n, c->activities());
}
#endif

/**
 * Loads the session information from the config file.
 *
 * @see storeSession
 */
void SessionManager::loadSession(const QString &sessionName)
{
    session.clear();
    KConfigGroup cg(sessionConfig(sessionName, QString()), QStringLiteral("Session"));
    Q_EMIT loadSessionRequested(sessionName);
    addSessionInfo(cg);
}

void SessionManager::addSessionInfo(KConfigGroup &cg)
{
    int count = cg.readEntry("count", 0);
    int active_client = cg.readEntry("active", 0);
    for (int i = 1; i <= count; i++) {
        QString n = QString::number(i);
        SessionInfo info;
        info.sessionId = cg.readEntry(QLatin1StringView("sessionId") + n, QString()).toLatin1();
        info.windowRole = cg.readEntry(QLatin1StringView("windowRole") + n, QString());
        info.wmCommand = cg.readEntry(QLatin1StringView("wmCommand") + n, QString()).toLatin1();
        info.resourceName = cg.readEntry(QLatin1StringView("resourceName") + n, QString());
        info.resourceClass = cg.readEntry(QLatin1StringView("resourceClass") + n, QString()).toLower();
        info.geometry = cg.readEntry(QLatin1StringView("geometry") + n, QRectF());
        info.restore = cg.readEntry(QLatin1StringView("restore") + n, QRectF());
        info.fsrestore = cg.readEntry(QLatin1StringView("fsrestore") + n, QRectF());
        info.maximized = cg.readEntry(QLatin1StringView("maximize") + n, 0);
        info.fullscreen = cg.readEntry(QLatin1StringView("fullscreen") + n, 0);
        info.desktop = cg.readEntry(QLatin1StringView("desktop") + n, 0);
        info.minimized = cg.readEntry(QLatin1StringView("iconified") + n, false);
        info.opacity = cg.readEntry(QLatin1StringView("opacity") + n, 1.0);
        info.onAllDesktops = cg.readEntry(QLatin1StringView("sticky") + n, false);
        info.keepAbove = cg.readEntry(QLatin1StringView("staysOnTop") + n, false);
        info.keepBelow = cg.readEntry(QLatin1StringView("keepBelow") + n, false);
        info.skipTaskbar = cg.readEntry(QLatin1StringView("skipTaskbar") + n, false);
        info.skipPager = cg.readEntry(QLatin1StringView("skipPager") + n, false);
        info.skipSwitcher = cg.readEntry(QLatin1StringView("skipSwitcher") + n, false);
        info.decorationPolicy = DecorationPolicy(cg.readEntry(QLatin1StringView("decorationPolicy") + n, uint(DecorationPolicy::ClientPreference)));
        info.windowType = txtToWindowType(cg.readEntry(QLatin1StringView("windowType") + n, QString()).toLatin1().constData());
        info.shortcut = cg.readEntry(QLatin1StringView("shortcut") + n, QString());
        info.active = (active_client == i);
        info.stackingOrder = cg.readEntry(QLatin1StringView("stackingOrder") + n, -1);
        info.activities = cg.readEntry(QLatin1StringView("activities") + n, QStringList());
        session.append(info);
    }
}

#if KWIN_BUILD_X11
static bool sessionInfoWindowTypeMatch(X11Window *c, const SessionInfo &info)
{
    if (int(info.windowType) == -2) {
        // undefined (not really part of NET::WindowType)
        return !c->isSpecialWindow();
    }
    return info.windowType == c->windowType();
}

/**
 * Returns a SessionInfo for client \a c. The returned session
 * info is removed from the storage. It's up to the caller to delete it.
 *
 * This function is called when a new window is mapped and must be managed.
 * We try to find a matching entry in the session.
 *
 * May return 0 if there's no session info for the client.
 */
std::optional<SessionInfo> SessionManager::takeSessionInfo(X11Window *c)
{
    std::optional<SessionInfo> realInfo;
    QByteArray sessionId = c->sessionId();
    QString windowRole = c->windowRole();
    QString wmCommand = c->wmCommand();
    QString resourceName = c->resourceName();
    QString resourceClass = c->resourceClass();

    // First search ``session''
    if (!sessionId.isEmpty()) {
        // look for a real session managed client (algorithm suggested by ICCCM)
        for (const SessionInfo &info : std::as_const(session)) {
            if (realInfo) {
                break;
            }
            if (info.sessionId == sessionId && sessionInfoWindowTypeMatch(c, info)) {
                if (!windowRole.isEmpty()) {
                    if (info.windowRole == windowRole) {
                        realInfo = info;
                        session.removeAll(info);
                    }
                } else {
                    if (info.windowRole.isEmpty()
                        && info.resourceName == resourceName
                        && info.resourceClass == resourceClass) {
                        realInfo = info;
                        session.removeAll(info);
                    }
                }
            }
        }
    } else {
        // look for a sessioninfo with matching features.
        for (const SessionInfo &info : std::as_const(session)) {
            if (realInfo) {
                break;
            }
            if (info.resourceName == resourceName
                && info.resourceClass == resourceClass
                && sessionInfoWindowTypeMatch(c, info)) {
                if (wmCommand.isEmpty() || info.wmCommand == wmCommand) {
                    realInfo = info;
                    session.removeAll(info);
                }
            }
        }
    }
    return realInfo;
}
#endif

SessionManager::SessionManager(QObject *parent)
    : QObject(parent)
{
    new SessionAdaptor(this);
    QDBusConnection::sessionBus().registerObject(QStringLiteral("/Session"), this);
}

SessionState SessionManager::state() const
{
    return m_sessionState;
}

void SessionManager::setState(uint state)
{
    auto metaEnum = QMetaEnum::fromType<SessionState>();
    if (Q_UNLIKELY(!metaEnum.valueToKey(state))) {
        sendErrorReply(QDBusError::InvalidArgs);
        return;
    }
    setState(static_cast<SessionState>(state));
}

// TODO should we rethink this now that we have dedicated start end end save methods?
void SessionManager::setState(SessionState state)
{
    if (state == m_sessionState) {
        return;
    }
    // If we're starting to save a session
    if (state == SessionState::Saving) {
        workspace()->rulebook()->setUpdatesDisabled(true);
    }
    // If we're ending a save session due to either completion or cancellation
    if (m_sessionState == SessionState::Saving) {
        workspace()->rulebook()->setUpdatesDisabled(false);
#if KWIN_BUILD_X11
        Workspace::self()->forEachClient([](X11Window *client) {
            client->setSessionActivityOverride(false);
        });
#endif
    }

    m_sessionState = state;
    Q_EMIT stateChanged();
}

void SessionManager::aboutToSaveSession(const QString &name)
{
    Q_EMIT prepareSessionSaveRequested(name);
    storeSession(name, SMSavePhase0);
}

void SessionManager::finishSaveSession(const QString &name)
{
    Q_EMIT finishSessionSaveRequested(name);
    storeSession(name, SMSavePhase2);
}

void SessionManager::saveRestoreInformation()
{
    const KSharedConfig::Ptr config = KSharedConfig::openStateConfig(u"plasmasessionrestorestaterc"_s);
    const QStringList groupList = config->groupList();
    for (const QString &group : groupList) {
        config->deleteGroup(group);
    }

    static const QStringList excludeApps = [] {
        const KSharedConfig::Ptr config = KSharedConfig::openConfig(u"ksmserverrc"_s);
        const KConfigGroup generalGroup(config, u"General"_s);
        return generalGroup.readEntry("excludeApps").split(QRegularExpression(u"[,:]"_s), Qt::SkipEmptyParts);
    }();

    QSet<QString> seenWindows;
    int groupIndex = 0;
    for (Window *window : workspace()->windows()) {
        auto toplevel = qobject_cast<XdgToplevelWindow *>(window);
        if (!toplevel) {
            continue;
        }

        QString appId = toplevel->desktopFileName();
        const QString securityContextAppId = toplevel->shellSurface()->surface()->client()->securityContextAppId();
        if (!securityContextAppId.isEmpty()) {
            appId = securityContextAppId;
        }
        if (appId.isEmpty()) {
            qCDebug(KWIN_CORE) << "Skipping restore information due to no appId";
            continue;
        }
        if (excludeApps.contains(appId)) {
            continue;
        }

        QString sessionId;
        if (const auto toplevelSession = toplevel->shellSurface()->session()) {
            sessionId = toplevelSession->applicationSessionId();
        }

        const QString deduplicationKey = appId + QChar(u'\0') + sessionId;
        if (seenWindows.contains(deduplicationKey)) {
            qCDebug(KWIN_CORE) << "Skipping duplicate restore information" << appId << sessionId;
            continue;
        }

        KConfigGroup group = config->group(QString::number(groupIndex++));
        qCDebug(KWIN_CORE) << "Saving restore information" << group.name() << appId << sessionId;
        group.writeEntry("appId", appId);
        group.writeEntry("sessionId", sessionId);
        seenWindows.insert(deduplicationKey);
    }

    config->syncNow();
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

} // namespace

#include "moc_sm.cpp"
