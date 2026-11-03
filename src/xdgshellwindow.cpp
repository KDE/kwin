/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2018 David Edmundson <davidedmundson@kde.org>
    SPDX-FileCopyrightText: 2019 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "xdgshellwindow.h"
#include "core/output.h"
#include "effect/globals.h"
#include "utils/common.h"
#if KWIN_BUILD_ACTIVITIES
#include "activities.h"
#endif
#include "core/pixelgrid.h"
#include "decorations/decorationbridge.h"
#include "input.h"
#include "killprompt.h"
#include "placement.h"
#include "tiles/tile.h"
#include "virtualdesktops.h"
#include "wayland/appmenu.h"
#include "wayland/clientconnection.h"
#include "wayland/output.h"
#include "wayland/plasmashell.h"
#include "wayland/seat.h"
#include "wayland/server_decoration.h"
#include "wayland/server_decoration_palette.h"
#include "wayland/surface.h"
#include "wayland/tablet_v2.h"
#include "wayland/xdgdecoration_v1.h"
#include "wayland/xdgdialog_v1.h"
#include "wayland/xdgsession_v1.h"
#include "wayland/xx_cutouts_v1.h"
#include "wayland_server.h"
#include "workspace.h"

#include <KDecoration3/DecoratedWindow>
#include <KDecoration3/Decoration>

namespace KWin
{

XdgSurfaceWindow::XdgSurfaceWindow(XdgSurfaceInterface *shellSurface)
    : WaylandWindow(shellSurface->surface())
    , m_xdgSurface(shellSurface)
    , m_configureTimer(new QTimer(this))
{
    connect(shellSurface, &XdgSurfaceInterface::configureAcknowledged,
            this, &XdgSurfaceWindow::handleConfigureAcknowledged);
    connect(shellSurface, &XdgSurfaceInterface::resetOccurred,
            this, &XdgSurfaceWindow::destroyWindow);
    connect(shellSurface->surface(), &SurfaceInterface::committed,
            this, &XdgSurfaceWindow::handleCommit);
    connect(shellSurface, &XdgSurfaceInterface::aboutToBeDestroyed,
            this, &XdgSurfaceWindow::destroyWindow);
    connect(shellSurface->surface(), &SurfaceInterface::aboutToBeDestroyed,
            this, &XdgSurfaceWindow::destroyWindow);

    // Configure events are not sent immediately, but rather scheduled to be sent when the event
    // loop is about to be idle. By doing this, we can avoid sending configure events that do
    // nothing, and implementation-wise, it's simpler.

    m_configureTimer->setSingleShot(true);
    connect(m_configureTimer, &QTimer::timeout, this, &XdgSurfaceWindow::sendConfigure);
}

XdgSurfaceWindow::~XdgSurfaceWindow()
{
}

WindowType XdgSurfaceWindow::windowType() const
{
    return m_windowType;
}

XdgSurfaceConfigure *XdgSurfaceWindow::lastAcknowledgedConfigure() const
{
    return m_lastAcknowledgedConfigure.get();
}

void XdgSurfaceWindow::scheduleConfigure()
{
    if (!isDeleted()) {
        m_configureTimer->start();
    }
}

void XdgSurfaceWindow::sendConfigure()
{
    m_configureEvents.append(sendRoleConfigure());
}

void XdgSurfaceWindow::handleConfigureAcknowledged(quint32 serial)
{
    m_lastAcknowledgedConfigureSerial = serial;
}

void XdgSurfaceWindow::handleCommit()
{
    if (!m_xdgSurface->isConfigured()) {
        return;
    }

    if (!surface()->buffer()) {
        return;
    }

    if (m_lastAcknowledgedConfigureSerial.has_value()) {
        const quint32 serial = m_lastAcknowledgedConfigureSerial.value();
        while (!m_configureEvents.isEmpty()) {
            if (serial < m_configureEvents.constFirst()->serial) {
                break;
            }
            m_lastAcknowledgedConfigure.reset(m_configureEvents.takeFirst());
        }
    }

    if (const XdgSurfaceConfigure *configureEvent = lastAcknowledgedConfigure()) {
        setTargetScale(configureEvent->scale);
    }

    handleRoleCommit();
    m_lastAcknowledgedConfigure.reset();
    m_lastAcknowledgedConfigureSerial.reset();

    markAsMapped();
}

void XdgSurfaceWindow::handleRoleCommit()
{
}

void XdgSurfaceWindow::moveResizeInternal(const RectF &rect, MoveResizeMode mode)
{
    Q_EMIT frameGeometryAboutToChange();

    if (mode != MoveResizeMode::Move) {
        // xdg-shell doesn't support fractional sizes, so the requested
        // and current client sizes have to be rounded to integers
        const QSizeF requestedFrameSize = snapToPixels(rect.size(), nextTargetScale());
        const QSizeF requestedClientSize = nextFrameSizeToClientSize(requestedFrameSize);
        const QSizeF roundedRequestedClientSize = surface()->snappedSize(requestedClientSize);

        const QSizeF roundedCommittedClientSize = surface()->snappedSize(clientSize());

        auto anyResizeSinceCommit = [this]() -> bool {
            const QSizeF committedFrameSize = frameGeometry().size();
            for (const auto &configureEvent : m_configureEvents) {
                if (configureEvent->bounds.size() != committedFrameSize) {
                    return true;
                }
            }
            return false;
        };

        if (roundedRequestedClientSize == roundedCommittedClientSize && !anyResizeSinceCommit()) {
            const RectF snappedRect = RectF(rect.topLeft(), nextClientSizeToFrameSize(snapToPixels(roundedCommittedClientSize, nextTargetScale())));
            updateGeometry(m_configureGravity.apply(snappedRect, rect));
        } else {
            scheduleConfigure();
        }
    } else {
        // If the window is moved, cancel any queued window position updates.
        for (XdgSurfaceConfigure *configureEvent : std::as_const(m_configureEvents)) {
            configureEvent->bounds.moveTopLeft(rect.topLeft());
            configureEvent->gravity = Gravity::BottomRight;
        }
        updateGeometry(RectF(rect.topLeft(), size()));
    }
}

RectF XdgSurfaceWindow::frameRectToBufferRect(const RectF &rect) const
{
    const qreal left = rect.left() + borderLeft() - m_windowGeometry.left();
    qreal top = rect.top() - m_windowGeometry.top();
    if (decoration() && decoration()->style() == KDecoration3::Style::Titled) {
        top += borderTop();
    }
    return RectF(QPointF(left, top), snapToPixels(surface()->size(), m_targetScale));
}

void XdgSurfaceWindow::handleRoleDestroyed()
{
    m_xdgSurface->disconnect(this);
    m_xdgSurface->surface()->disconnect(this);
}

void XdgSurfaceWindow::destroyWindow()
{
    handleRoleDestroyed();
    markAsDeleted();
    Q_EMIT closed();

    stopDelayedInteractiveMoveResize();
    if (isInteractiveMoveResize()) {
        leaveInteractiveMoveResize();
        Q_EMIT interactiveMoveResizeFinished();
    }
    m_configureTimer->stop();
    qDeleteAll(m_configureEvents);
    m_configureEvents.clear();
    StackingUpdatesBlocker blocker(workspace());
    workspace()->rulebook()->discardUsed(this, true);
    waylandServer()->removeWindow(this);
    cleanGrouping();

    unref();
}

std::optional<XdgToplevelSessionData> XdgToplevelSessionData::parse(const QVariant &variant)
{
    if (variant.isNull()) {
        return std::nullopt;
    }

    XdgToplevelSessionData data;

    const QVariantHash vardict = variant.toHash();
    for (const auto &[key, value] : vardict.asKeyValueRange()) {
        if (key == QStringLiteral("position")) {
            data.position = value.toPointF();
        } else if (key == QStringLiteral("outputLayoutId")) {
            data.outputLayoutId = value.toString();
        } else if (key == QStringLiteral("size")) {
            data.size = value.toSizeF();
        } else if (key == QStringLiteral("keepAbove")) {
            data.keepAbove = value.toBool();
        } else if (key == QStringLiteral("keepBelow")) {
            data.keepBelow = value.toBool();
        } else if (key == QStringLiteral("skipSwitcher")) {
            data.skipSwitcher = value.toBool();
        } else if (key == QStringLiteral("skipPager")) {
            data.skipPager = value.toBool();
        } else if (key == QStringLiteral("skipTaskbar")) {
            data.skipTaskbar = value.toBool();
        } else if (key == QStringLiteral("maximizeMode")) {
            data.maximizeMode = MaximizeMode(value.toUInt());
        } else if (key == QStringLiteral("fullscreenMode")) {
            data.fullscreen = value.toBool();
        } else if (key == QStringLiteral("minimizeMode")) {
            data.minimized = value.toBool();
        } else if (key == QStringLiteral("desktops")) {
            data.desktops = value.toStringList();
        } else if (key == QStringLiteral("activities")) {
            data.activities = value.toStringList();
        } else if (key == QStringLiteral("decorationPolicy")) {
            data.decorationPolicy = DecorationPolicy(value.toUInt());
        } else if (key == QStringLiteral("shortcut")) {
            data.shortcut = value.toString();
        } else if (key == QStringLiteral("excludeFromCapture")) {
            data.excludeFromCapture = value.toBool();
        }
    }

    return data;
}

QVariant XdgToplevelSessionData::save(const Window *window)
{
    return QVariantHash{
        {QStringLiteral("position"), window->moveResizeGeometry().topLeft()},
        {QStringLiteral("outputLayoutId"), workspace()->outputLayoutId()},
        {QStringLiteral("size"), window->moveResizeGeometry().size()},
        {QStringLiteral("keepAbove"), window->keepAbove()},
        {QStringLiteral("keepBelow"), window->keepBelow()},
        {QStringLiteral("skipSwitcher"), window->skipSwitcher()},
        {QStringLiteral("skipPager"), window->skipPager()},
        {QStringLiteral("skipTaskbar"), window->skipTaskbar()},
        {QStringLiteral("maximizeMode"), uint(window->requestedMaximizeMode())},
        {QStringLiteral("fullscreenMode"), window->isRequestedFullScreen()},
        {QStringLiteral("minimizeMode"), window->isMinimized()},
        {QStringLiteral("desktops"), window->desktopIds()},
        {QStringLiteral("activities"), window->activities()},
        {QStringLiteral("decorationPolicy"), uint(window->decorationPolicy())},
        {QStringLiteral("shortcut"), window->shortcut().toString()},
        {QStringLiteral("excludeFromCapture"), window->excludeFromCapture()},
    };
}

XdgToplevelWindow::XdgToplevelWindow(XdgToplevelInterface *shellSurface)
    : XdgSurfaceWindow(shellSurface->xdgSurface())
    , m_shellSurface(shellSurface)
{
    setOutput(workspace()->activeOutput());
    setMoveResizeOutput(workspace()->activeOutput());
    setDesktops({VirtualDesktopManager::self()->currentDesktop()});
#if KWIN_BUILD_ACTIVITIES
    if (auto a = Workspace::self()->activities()) {
        setOnActivities({a->current()});
    }
#endif
    move(workspace()->activeOutput()->geometry().center());

    m_spontaneousGravity = preferredSpontaneousGravity();
    m_configureGravity = preferredConfigureGravity();

    connect(shellSurface, &XdgToplevelInterface::titleChanged,
            this, &XdgToplevelWindow::handleWindowTitleChanged);
    connect(shellSurface, &XdgToplevelInterface::appIdChanged,
            this, &XdgToplevelWindow::handleAppIdChanged);
    connect(shellSurface, &XdgToplevelInterface::windowMenuRequested,
            this, &XdgToplevelWindow::handleWindowMenuRequested);
    connect(shellSurface, &XdgToplevelInterface::moveRequested,
            this, &XdgToplevelWindow::handleMoveRequested);
    connect(shellSurface, &XdgToplevelInterface::resizeRequested,
            this, &XdgToplevelWindow::handleResizeRequested);
    connect(shellSurface, &XdgToplevelInterface::maximizeRequested,
            this, &XdgToplevelWindow::handleMaximizeRequested);
    connect(shellSurface, &XdgToplevelInterface::unmaximizeRequested,
            this, &XdgToplevelWindow::handleUnmaximizeRequested);
    connect(shellSurface, &XdgToplevelInterface::fullscreenRequested,
            this, &XdgToplevelWindow::handleFullscreenRequested);
    connect(shellSurface, &XdgToplevelInterface::unfullscreenRequested,
            this, &XdgToplevelWindow::handleUnfullscreenRequested);
    connect(shellSurface, &XdgToplevelInterface::minimizeRequested,
            this, &XdgToplevelWindow::handleMinimizeRequested);
    connect(shellSurface, &XdgToplevelInterface::parentXdgToplevelChanged,
            this, &XdgToplevelWindow::handleTransientForChanged);
    connect(shellSurface, &XdgToplevelInterface::initializeRequested,
            this, &XdgToplevelWindow::initialize);
    connect(shellSurface, &XdgToplevelInterface::aboutToBeDestroyed,
            this, &XdgToplevelWindow::destroyWindow);
    connect(shellSurface, &XdgToplevelInterface::maximumSizeChanged,
            this, &XdgToplevelWindow::handleMaximumSizeChanged);
    connect(shellSurface, &XdgToplevelInterface::minimumSizeChanged,
            this, &XdgToplevelWindow::handleMinimumSizeChanged);
    connect(shellSurface->shell(), &XdgShellInterface::pingTimeout,
            this, &XdgToplevelWindow::handlePingTimeout);
    connect(shellSurface->shell(), &XdgShellInterface::pingDelayed,
            this, &XdgToplevelWindow::handlePingDelayed);
    connect(shellSurface->shell(), &XdgShellInterface::pongReceived,
            this, &XdgToplevelWindow::handlePongReceived);

    connect(waylandServer(), &WaylandServer::foreignTransientChanged,
            this, &XdgToplevelWindow::handleForeignTransientForChanged);

    connect(shellSurface, &XdgToplevelInterface::customIconChanged, this, &XdgToplevelWindow::updateIcon);
    connect(this, &XdgToplevelWindow::desktopFileNameChanged, this, &XdgToplevelWindow::updateIcon);

    connect(shellSurface, &XdgToplevelInterface::tagChanged, this, [this]() {
        if (m_tag == m_shellSurface->tag()) {
            return;
        }
        m_tag = m_shellSurface->tag();
        Q_EMIT tagChanged();
        if (m_isInitialized) {
            evaluateWindowRules();
        }
    });
    connect(shellSurface, &XdgToplevelInterface::descriptionChanged, this, [this]() {
        setDescription(m_shellSurface->description());
    });

    connect(surface(), &SurfaceInterface::cutoutsCreated,
            this, &XdgToplevelWindow::handleCutoutsCreated);
    connect(this, &Window::borderRadiusChanged,
            this, &XdgToplevelWindow::updateCutouts);
    connect(this, &Window::bufferGeometryChanged,
            this, &XdgToplevelWindow::updateCutouts);
    connect(this, &Window::frameGeometryChanged,
            this, &XdgToplevelWindow::updateCutouts);
    connect(this, &Window::decorationChanged,
            this, &XdgToplevelWindow::handleDecorationChanged);
}

XdgToplevelWindow::~XdgToplevelWindow()
{
    if (m_killPrompt) {
        m_killPrompt->quit();
    }
}

void XdgToplevelWindow::handleRoleDestroyed()
{
    if (XdgToplevelSessionV1Interface *session = m_shellSurface->session()) {
        session->write(XdgToplevelSessionData::save(this));
    }

    destroyWindowManagementInterface();

    if (m_appMenuInterface) {
        m_appMenuInterface->disconnect(this);
    }
    if (m_paletteInterface) {
        m_paletteInterface->disconnect(this);
    }
    if (m_xdgDecoration) {
        m_xdgDecoration->disconnect(this);
    }
    if (m_serverDecoration) {
        m_serverDecoration->disconnect(this);
    }
    if (m_xdgDialog) {
        m_xdgDialog->disconnect(this);
    }
    if (m_plasmaShellSurface) {
        m_plasmaShellSurface->disconnect(this);
    }

    m_shellSurface->disconnect(this);

    disconnect(waylandServer(), &WaylandServer::foreignTransientChanged,
               this, &XdgToplevelWindow::handleForeignTransientForChanged);

    XdgSurfaceWindow::handleRoleDestroyed();
}

XdgToplevelInterface *XdgToplevelWindow::shellSurface() const
{
    return m_shellSurface;
}

MaximizeMode XdgToplevelWindow::maximizeMode() const
{
    return m_maximizeMode;
}

MaximizeMode XdgToplevelWindow::requestedMaximizeMode() const
{
    return m_requestedMaximizeMode;
}

QSizeF XdgToplevelWindow::minSize() const
{
    const int enforcedMinimum = m_nextDecoration ? 150 : 20;
    return rules()->checkMinSize(m_minimumSize).expandedTo(QSizeF(enforcedMinimum, 20));
}

QSizeF XdgToplevelWindow::maxSize() const
{
    return rules()->checkMaxSize(QSizeF(m_maximumSize.width() > 0 ? m_maximumSize.width() : INT_MAX,
                                        m_maximumSize.height() > 0 ? m_maximumSize.height() : INT_MAX))
        .expandedTo(minSize());
}

bool XdgToplevelWindow::isFullScreen() const
{
    return m_isFullScreen;
}

bool XdgToplevelWindow::isRequestedFullScreen() const
{
    return m_isRequestedFullScreen;
}

bool XdgToplevelWindow::isMovable() const
{
    if (isRequestedFullScreen()) {
        return false;
    }
    if (isSpecialWindow() && !isSplash() && !isToolbar()) {
        return false;
    }
    if (rules()->checkPosition(invalidPoint) != invalidPoint) {
        return false;
    }
    if (!options->interactiveWindowMoveEnabled()) {
        return false;
    }
    return true;
}

bool XdgToplevelWindow::isMovableAcrossScreens() const
{
    if (isSpecialWindow() && !isSplash() && !isToolbar()) {
        return false;
    }
    if (rules()->checkPosition(invalidPoint) != invalidPoint) {
        return false;
    }
    if (!options->interactiveWindowMoveEnabled()) {
        return false;
    }
    return true;
}

bool XdgToplevelWindow::isResizable() const
{
    if (isRequestedFullScreen()) {
        return false;
    }
    if (isSpecialWindow() && !isAppletPopup()) {
        return false;
    }
    if (rules()->checkSize(QSize()).isValid()) {
        return false;
    }
    const QSizeF min = minSize();
    const QSizeF max = maxSize();
    return min.width() < max.width() || min.height() < max.height();
}

bool XdgToplevelWindow::isCloseable() const
{
    return rules()->checkCloseable(!isDesktop() && !isDock());
}

bool XdgToplevelWindow::isFullScreenable() const
{
    if (!rules()->checkFullScreen(true)) {
        return false;
    }
    return !isSpecialWindow();
}

bool XdgToplevelWindow::isMaximizable() const
{
    if (!isResizable() || isAppletPopup()) {
        return false;
    }
    if (rules()->checkMaximize(MaximizeRestore) != MaximizeRestore || rules()->checkMaximize(MaximizeFull) != MaximizeFull) {
        return false;
    }
    return true;
}

bool XdgToplevelWindow::isMinimizable() const
{
    if ((isSpecialWindow() && !isTransient()) || isAppletPopup()) {
        return false;
    }
    if (!rules()->checkMinimize(true)) {
        return false;
    }
    return true;
}

bool XdgToplevelWindow::isPlaceable() const
{
    if (m_plasmaShellSurface) {
        return !m_plasmaShellSurface->isPositionSet() && !m_plasmaShellSurface->wantsOpenUnderCursor();
    }
    return true;
}

bool XdgToplevelWindow::isTransient() const
{
    return m_isTransient;
}

DecorationPolicy XdgToplevelWindow::decorationPolicy() const
{
    return m_decorationPolicy;
}

void XdgToplevelWindow::setDecorationPolicy(DecorationPolicy policy)
{
    const auto effectivePolicy = rules()->checkDecorationPolicy(policy);
    if (m_decorationPolicy == effectivePolicy) {
        return;
    }
    m_decorationPolicy = effectivePolicy;
    configureDecoration();
    updateWindowRules(Rules::DecorationPolicy);
    Q_EMIT decorationPolicyChanged();
}

KDecoration3::Decoration *XdgToplevelWindow::nextDecoration() const
{
    return m_nextDecoration.get();
}

void XdgToplevelWindow::invalidateDecoration()
{
    clearDecoration();
    configureDecoration();
}

bool XdgToplevelWindow::supportsWindowRules() const
{
    return true;
}

void XdgToplevelWindow::applyWindowRules()
{
    WaylandWindow::applyWindowRules();
    updateCapabilities();
}

void XdgToplevelWindow::closeWindow()
{
    if (isDeleted()) {
        return;
    }
    if (isCloseable()) {
        sendPing(PingReason::CloseWindow);
        m_shellSurface->sendClose();
    }
}

XdgSurfaceConfigure *XdgToplevelWindow::sendRoleConfigure()
{
    sendPreferredSurfaceState();

    QSizeF framePadding(0, 0);
    if (m_nextDecoration) {
        const auto borders = m_nextDecorationState->borders();
        framePadding.setWidth(borders.left() + borders.right());
        if (m_surface->cutouts()) {
            framePadding.setHeight(borders.bottom());
        } else {
            framePadding.setHeight(borders.top() + borders.bottom());
        }
    }

    QSizeF nextClientSize = snapToPixels(moveResizeGeometry().size(), nextTargetScale());
    if (!nextClientSize.isEmpty()) {
        nextClientSize.setWidth(std::max(1.0, nextClientSize.width() - framePadding.width()));
        nextClientSize.setHeight(std::max(1.0, nextClientSize.height() - framePadding.height()));
    }

    if (nextClientSize.isEmpty()) {
        QSizeF bounds = workspace()->clientArea(PlacementArea, this, moveResizeOutput()).size();
        bounds.setWidth(std::max(1.0, bounds.width() - framePadding.width()));
        bounds.setHeight(std::max(1.0, bounds.height() - framePadding.height()));
        m_shellSurface->sendConfigureBounds(bounds);
    }

    const quint32 serial = m_shellSurface->sendConfigure(nextClientSize, m_nextStates);

    XdgToplevelConfigure *configureEvent = new XdgToplevelConfigure();
    configureEvent->bounds = moveResizeGeometry();
    configureEvent->states = m_nextStates;
    configureEvent->decoration = m_nextDecoration;
    configureEvent->decorationState = m_nextDecorationState;
    configureEvent->serial = serial;
    configureEvent->tile = m_requestedTile;
    configureEvent->gravity = m_configureGravity;
    configureEvent->scale = m_nextTargetScale;

    if (!isInteractiveMoveResize()) {
        m_configureGravity = preferredConfigureGravity();
    }

    return configureEvent;
}

void XdgToplevelWindow::handleRoleCommit()
{
    if (auto configureEvent = static_cast<XdgToplevelConfigure *>(lastAcknowledgedConfigure())) {
        if (configureEvent->decoration) {
            configureEvent->decoration->apply(configureEvent->decorationState);
        }

        if (decoration() != configureEvent->decoration.get()) {
            setDecoration(configureEvent->decoration);
            updateShadow();
        }
    }

    const auto oldWindowGeometry = m_windowGeometry;
    m_windowGeometry = snapToPixels(m_shellSurface->xdgSurface()->windowGeometry(), targetScale());

    bool fullscreen = isFullScreen();
    if (const auto configureEvent = static_cast<XdgToplevelConfigure *>(lastAcknowledgedConfigure())) {
        fullscreen = configureEvent->states & XdgToplevelInterface::State::FullScreen;
    }

    RectF frameGeometry(pos(), clientSizeToFrameSize(m_windowGeometry.size()));
    if (fullscreen) {
        if (const XdgSurfaceConfigure *configureEvent = lastAcknowledgedConfigure()) {
            frameGeometry.moveTopLeft(configureEvent->bounds.topLeft());
        }
    } else if (isInteractiveMove()) {
        frameGeometry = nextInteractiveMoveGeometry(frameGeometry);
    } else {
        if (const XdgSurfaceConfigure *configureEvent = lastAcknowledgedConfigure()) {
            frameGeometry = configureEvent->gravity.apply(frameGeometry, configureEvent->bounds);
            if (!m_isUnrestricted) {
                if (const auto anchor = confineInteractiveMove(frameGeometry)) {
                    frameGeometry.moveTopLeft(*anchor);
                }
            }
        } else if (oldWindowGeometry != m_windowGeometry) {
            frameGeometry = m_spontaneousGravity.apply(frameGeometry, m_frameGeometry);
            if (!m_isUnrestricted) {
                if (const auto anchor = confineInteractiveMove(frameGeometry)) {
                    frameGeometry.moveTopLeft(*anchor);
                }
            }
        }
    }

    if (!m_configureTimer->isActive() && m_configureEvents.isEmpty()) {
        setMoveResizeGeometry(frameGeometry);
    }

    updateGeometry(frameGeometry);

    auto configureEvent = static_cast<XdgToplevelConfigure *>(lastAcknowledgedConfigure());
    if (configureEvent) {
        handleStatesAcknowledged(configureEvent->states);
        commitTile(configureEvent->tile);
    }
}

void XdgToplevelWindow::doMinimize()
{
    if (m_isInitialized) {
        if (isMinimized()) {
            workspace()->activateNextWindow(this);
        }
    }
    workspace()->updateMinimizedOfTransients(this);
}

void XdgToplevelWindow::doSetActive()
{
    if (isActive()) {
        m_nextStates |= XdgToplevelInterface::State::Activated;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::Activated;
    }

    scheduleConfigure();
}

void XdgToplevelWindow::doSetFullScreen()
{
    if (isRequestedFullScreen()) {
        m_nextStates |= XdgToplevelInterface::State::FullScreen;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::FullScreen;
    }

    scheduleConfigure();
}

void XdgToplevelWindow::doSetMaximized()
{
    if (requestedMaximizeMode() & MaximizeHorizontal) {
        m_nextStates |= XdgToplevelInterface::State::MaximizedHorizontal;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::MaximizedHorizontal;
    }

    if (requestedMaximizeMode() & MaximizeVertical) {
        m_nextStates |= XdgToplevelInterface::State::MaximizedVertical;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::MaximizedVertical;
    }

    scheduleConfigure();
}

void XdgToplevelWindow::doSetQuickTileMode()
{
    if (requestedTile()) {
        m_nextStates |= XdgToplevelInterface::State::TiledLeft
            | XdgToplevelInterface::State::TiledRight
            | XdgToplevelInterface::State::TiledTop
            | XdgToplevelInterface::State::TiledBottom;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::TiledLeft
            & ~XdgToplevelInterface::State::TiledRight
            & ~XdgToplevelInterface::State::TiledTop
            & ~XdgToplevelInterface::State::TiledBottom;
    }

    scheduleConfigure();
}

bool XdgToplevelWindow::doStartInteractiveMoveResize()
{
    m_isUnrestricted = isUnrestrictedInteractiveMoveResize();

    if (interactiveMoveResizeGravity() != Gravity::Center) {
        m_configureGravity = interactiveMoveResizeGravity();
        m_nextStates |= XdgToplevelInterface::State::Resizing;
        scheduleConfigure();
    }
    return true;
}

void XdgToplevelWindow::doFinishInteractiveMoveResize()
{
    if (m_nextStates & XdgToplevelInterface::State::Resizing) {
        m_nextStates &= ~XdgToplevelInterface::State::Resizing;
        scheduleConfigure();
    }
}

void XdgToplevelWindow::doSetSuspended()
{
    if (isSuspended()) {
        m_nextStates |= XdgToplevelInterface::State::Suspended;
    } else {
        m_nextStates &= ~XdgToplevelInterface::State::Suspended;
    }

    scheduleConfigure();
}

void XdgToplevelWindow::doSetNextTargetScale()
{
    if (isDeleted()) {
        return;
    }
    if (m_isInitialized) {
        scheduleConfigure();
    }
}

void XdgToplevelWindow::doSetPreferredBufferTransform()
{
    if (isDeleted()) {
        return;
    }
    if (m_isInitialized) {
        scheduleConfigure();
    }
}

void XdgToplevelWindow::doSetPreferredColorDescription()
{
    if (isDeleted()) {
        return;
    }
    if (m_isInitialized) {
        scheduleConfigure();
    }
}

void XdgToplevelWindow::takeFocus()
{
    sendPing(PingReason::FocusWindow);
}

bool XdgToplevelWindow::acceptsFocus() const
{
    const bool accepts = [this]() {
        if (m_plasmaShellSurface) {
            if (m_plasmaShellSurface->role() == PlasmaShellSurfaceInterface::Role::OnScreenDisplay || m_plasmaShellSurface->role() == PlasmaShellSurfaceInterface::Role::ToolTip) {
                return false;
            }
            switch (m_plasmaShellSurface->role()) {
            case PlasmaShellSurfaceInterface::Role::Notification:
            case PlasmaShellSurfaceInterface::Role::CriticalNotification:
            case PlasmaShellSurfaceInterface::Role::Panel:
                return m_plasmaShellSurface->panelTakesFocus();
            default:
                break;
            }
        }
        return !isDeleted() && readyForPainting();
    }();

    return rules()->checkAcceptFocus(accepts);
}

void XdgToplevelWindow::handleWindowTitleChanged()
{
    setCaption(m_shellSurface->title());
}

void XdgToplevelWindow::handleAppIdChanged()
{
    QString applicationId = m_shellSurface->appId();
    const auto sandboxAppId = m_surface->client()->securityContextAppId();
    if (!sandboxAppId.isEmpty() && !applicationId.startsWith(sandboxAppId)) {
        // If the app ID isn't the same as, or not an extension of the actual
        // app id, then the application is almost certainly buggy.
        // Override it to make at least activation work properly.
        applicationId = sandboxAppId;
    }
    setResourceClass(resourceName(), applicationId);
    if (shellSurface()->isConfigured()) {
        evaluateWindowRules();
    }
    setDesktopFileName(applicationId);
}

void XdgToplevelWindow::handleWindowMenuRequested(SeatInterface *seat, const QPointF &surfacePos, quint32 serial)
{
    performMousePressCommand(Options::MouseOperationsMenu, mapFromLocal(surfacePos));
}

void XdgToplevelWindow::handleMoveRequested(SeatInterface *seat, quint32 serial)
{
    if (isMovable()) {
        if (const auto anchor = input()->implicitGrabPositionBySerial(seat, serial)) {
            performMousePressCommand(Options::MouseMove, *anchor);
        }
    } else {
        qCDebug(KWIN_CORE) << this << "is immovable, ignoring the move request";
    }
}

void XdgToplevelWindow::handleResizeRequested(SeatInterface *seat, Gravity gravity, quint32 serial)
{
    const auto anchor = input()->implicitGrabPositionBySerial(seat, serial);
    if (!anchor) {
        return;
    }
    if (!isResizable()) {
        return;
    }
    if (isInteractiveMoveResize()) {
        finishInteractiveMoveResize(false);
    }
    setInteractiveMoveResizePointerButtonDown(true);
    setInteractiveMoveResizeAnchor(*anchor);
    setInteractiveMoveResizeModifiers(Qt::KeyboardModifiers());
    setInteractiveMoveOffset(QPointF((anchor->x() - x()) / width(), (anchor->y() - y()) / height())); // map from global
    setUnrestrictedInteractiveMoveResize(false);
    setInteractiveMoveResizeGravity(gravity);
    if (!startInteractiveMoveResize()) {
        setInteractiveMoveResizePointerButtonDown(false);
    }
    updateInteractiveMoveResizeCursor();
}

void XdgToplevelWindow::handleStatesAcknowledged(const XdgToplevelInterface::States &states)
{
    const XdgToplevelInterface::States delta = m_acknowledgedStates ^ states;

    if (delta & XdgToplevelInterface::State::Maximized) {
        MaximizeMode maximizeMode = MaximizeRestore;
        if (states & XdgToplevelInterface::State::MaximizedHorizontal) {
            maximizeMode = MaximizeMode(maximizeMode | MaximizeHorizontal);
        }
        if (states & XdgToplevelInterface::State::MaximizedVertical) {
            maximizeMode = MaximizeMode(maximizeMode | MaximizeVertical);
        }
        updateMaximizeMode(maximizeMode);
    }
    if (delta & XdgToplevelInterface::State::FullScreen) {
        updateFullScreenMode(states & XdgToplevelInterface::State::FullScreen);
    }

    m_acknowledgedStates = states;
}

void XdgToplevelWindow::handleMaximizeRequested()
{
    if (m_isInitialized) {
        maximize(MaximizeFull);
        scheduleConfigure();
    } else {
        m_initialStates |= XdgToplevelInterface::State::Maximized;
    }
}

void XdgToplevelWindow::handleUnmaximizeRequested()
{
    if (m_isInitialized) {
        maximize(MaximizeRestore);
        scheduleConfigure();
    } else {
        m_initialStates &= ~XdgToplevelInterface::State::Maximized;
    }
}

void XdgToplevelWindow::handleFullscreenRequested(OutputInterface *output)
{
    m_fullScreenRequestedOutput = output ? output->handle() : nullptr;
    if (m_isInitialized) {
        setFullScreen(true);
        scheduleConfigure();
    } else {
        m_initialStates |= XdgToplevelInterface::State::FullScreen;
    }
}

void XdgToplevelWindow::handleUnfullscreenRequested()
{
    m_fullScreenRequestedOutput.clear();
    if (m_isInitialized) {
        setFullScreen(false);
        scheduleConfigure();
    } else {
        m_initialStates &= ~XdgToplevelInterface::State::FullScreen;
    }
}

void XdgToplevelWindow::handleMinimizeRequested()
{
    setMinimized(true);
}

void XdgToplevelWindow::handleTransientForChanged()
{
    SurfaceInterface *transientForSurface = nullptr;
    if (XdgToplevelInterface *parentToplevel = m_shellSurface->parentXdgToplevel()) {
        transientForSurface = parentToplevel->surface();
    }
    if (!transientForSurface) {
        transientForSurface = waylandServer()->findForeignTransientForSurface(surface());
    }
    Window *transientForWindow = waylandServer()->findWindow(transientForSurface);
    if (transientForWindow != transientFor()) {
        if (transientFor()) {
            transientFor()->removeTransient(this);
        }
        if (transientForWindow) {
            transientForWindow->addTransient(this);
        }
        setTransientFor(transientForWindow);
    }
    m_isTransient = transientForWindow;
}

void XdgToplevelWindow::handleForeignTransientForChanged(SurfaceInterface *child)
{
    if (surface() == child) {
        handleTransientForChanged();
    }
}

void XdgToplevelWindow::handlePingTimeout(quint32 serial)
{
    auto pingIt = m_pings.find(serial);
    if (pingIt == m_pings.end()) {
        return;
    }
    if (pingIt.value() == PingReason::CloseWindow) {
        qCDebug(KWIN_CORE) << "Final ping timeout on a close attempt, asking to kill:" << caption();

        if (!m_killPrompt) {
            m_killPrompt = std::make_unique<KillPrompt>(this);
        }
        if (!m_killPrompt->isRunning()) {
            m_killPrompt->start();
        }
    }
}

void XdgToplevelWindow::handlePingDelayed(quint32 serial)
{
    auto it = m_pings.find(serial);
    if (it != m_pings.end()) {
        qCDebug(KWIN_CORE) << "First ping timeout:" << caption();
        setUnresponsive(true);
    }
}

void XdgToplevelWindow::handlePongReceived(quint32 serial)
{
    if (m_pings.remove(serial)) {
        setUnresponsive(false);
        if (m_killPrompt) {
            m_killPrompt->quit();
        }
    }
}

void XdgToplevelWindow::handleMaximumSizeChanged()
{
    m_maximumSize = m_shellSurface->maximumSize();
    updateCapabilities();
    Q_EMIT maximizeableChanged(isMaximizable());
}

void XdgToplevelWindow::handleMinimumSizeChanged()
{
    m_minimumSize = m_shellSurface->minimumSize();
    updateCapabilities();
    Q_EMIT maximizeableChanged(isMaximizable());
}

void XdgToplevelWindow::sendPing(PingReason reason)
{
    XdgShellInterface *shell = m_shellSurface->shell();
    XdgSurfaceInterface *surface = m_shellSurface->xdgSurface();

    const quint32 serial = shell->ping(surface);
    m_pings.insert(serial, reason);
}

std::optional<QPointF> XdgToplevelWindow::initialPosition(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (session->position && workspace()->outputLayoutId() == session->outputLayoutId) {
            return session->position.value();
        }
    }
    return std::nullopt;
}

QSizeF XdgToplevelWindow::initialSize(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto size = session->size) {
            return size.value();
        }
    }
    return QSizeF();
}

bool XdgToplevelWindow::initialKeepAbove(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto keepAbove = session->keepAbove) {
            return keepAbove.value();
        }
    }
    return keepAbove();
}

bool XdgToplevelWindow::initialKeepBelow(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto keepBelow = session->keepBelow) {
            return keepBelow.value();
        }
    }
    return keepBelow();
}

bool XdgToplevelWindow::initialSkipSwitcher(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto skipSwitcher = session->skipSwitcher) {
            return skipSwitcher.value();
        }
    }
    return skipSwitcher();
}

bool XdgToplevelWindow::initialSkipPager(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto skipPager = session->skipPager) {
            return skipPager.value();
        }
    }
    return skipPager();
}

bool XdgToplevelWindow::initialSkipTaskbar(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto skipTaskbar = session->skipTaskbar) {
            return skipTaskbar.value();
        }
    }
    return skipTaskbar();
}

MaximizeMode XdgToplevelWindow::initialMaximizeMode(const std::optional<XdgToplevelSessionData> &session) const
{
    // We prefer set_maximized() requests over maximized state stored in the session.
    if (m_initialStates & XdgToplevelInterface::State::Maximized) {
        MaximizeMode maximizeMode = MaximizeRestore;
        if (m_initialStates & XdgToplevelInterface::State::MaximizedHorizontal) {
            maximizeMode = MaximizeMode(maximizeMode | MaximizeHorizontal);
        }
        if (m_initialStates & XdgToplevelInterface::State::MaximizedVertical) {
            maximizeMode = MaximizeMode(maximizeMode | MaximizeVertical);
        }
        return maximizeMode;
    }
    if (session) {
        if (const auto maximizeMode = session->maximizeMode) {
            return maximizeMode.value();
        }
    }
    if (isPlaceable()) {
        const RectF area = workspace()->clientArea(PlacementArea, this, workspace()->activeOutput());
        if (const auto placement = workspace()->placement()->place(this, area)) {
            if (const auto maximizeMode = std::get_if<MaximizeMode>(&*placement)) {
                return *maximizeMode;
            }
        }
    }
    return MaximizeRestore;
}

bool XdgToplevelWindow::initialFullScreenMode(const std::optional<XdgToplevelSessionData> &session) const
{
    // We prefer set_fullscreen() requests over fullscreen state stored in the session.
    if (m_initialStates & XdgToplevelInterface::State::FullScreen) {
        return m_initialStates & XdgToplevelInterface::State::FullScreen;
    }
    if (session) {
        if (const auto fullscreen = session->fullscreen) {
            return fullscreen.value();
        }
    }
    return false;
}

bool XdgToplevelWindow::initialMinimizeMode(const std::optional<XdgToplevelSessionData> &session) const
{
    if (isMinimized()) {
        return true;
    }
    if (session) {
        if (const auto minimized = session->minimized) {
            return minimized.value();
        }
    }
    return false;
}

QVector<VirtualDesktop *> XdgToplevelWindow::initialDesktops(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto desktopIds = session->desktops) {
            QVector<VirtualDesktop *> desktops;
            desktops.reserve(desktopIds->size());
            for (const QString &desktopId : *desktopIds) {
                if (VirtualDesktop *desktop = VirtualDesktopManager::self()->desktopForId(desktopId)) {
                    desktops.append(desktop);
                }
            }
            if (desktopIds->isEmpty() == desktops.isEmpty()) {
                return desktops;
            }
        }
    }

    // XdgToplevelWindow is first assigned to the current virtual desktop on the active output by the constructor.
    // However, the application can request that the window is fullscreened on a particular output, which may have a different
    // desktop. This caused the desktop to change on that output. This happened for Spectacle.
    // On the other hand there's also installPlasmaShellSurface(), which can reassign it to all desktops before initialize().
    if (moveResizeOutput() != output() && !desktops().isEmpty()) {
        return {VirtualDesktopManager::self()->currentDesktop(moveResizeOutput())};
    }

    return desktops();
}

QStringList XdgToplevelWindow::initialActivities(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto activities = session->activities) {
            return activities.value();
        }
    }
    return activities();
}

DecorationPolicy XdgToplevelWindow::initialDecorationPolicy(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto decorationPolicy = session->decorationPolicy) {
            return decorationPolicy.value();
        }
    }
    return decorationPolicy();
}

QString XdgToplevelWindow::initialShortcut(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto shortcut = session->shortcut) {
            return shortcut.value();
        }
    }
    return shortcut().toString();
}

bool XdgToplevelWindow::initialExcludeFromCapture(const std::optional<XdgToplevelSessionData> &session) const
{
    if (session) {
        if (const auto exclude = session->excludeFromCapture) {
            return exclude.value();
        }
    }
    return excludeFromCapture();
}

void XdgToplevelWindow::initialize()
{
    setupWindowRules();

    LogicalOutput *initialOutput = rules()->checkOutput(moveResizeOutput(), true);
    setOutput(initialOutput);
    setMoveResizeOutput(initialOutput);
    std::optional<XdgToplevelSessionData> sessionData;
    if (m_shellSurface->session()) {
        sessionData = XdgToplevelSessionData::parse(m_shellSurface->session()->read());
    }

    // Since we don't have a good way to track which processes got auto-started,
    // and we need some cutoff either way, consider every window opened before the
    // user started interacting with it as session restored (or auto-started, which
    // should also get the same treatment).
    const bool sessionRestore = sessionData && input()->lastInteractionSerial() == 0;

    // Move or resize the window only if enforced by a window rule.
    auto position = rules()->checkPositionSafe(true).or_else([&]() {
        return initialPosition(sessionRestore ? sessionData : std::nullopt);
    });
    if (position) {
        place(*position);
    }
    const QSizeF forcedSize = rules()->checkSize(initialSize(sessionData), true);
    if (forcedSize.isValid()) {
        resize(forcedSize);
    }

    setOpacity(rules()->checkOpacityInactive(opacity()));
    maximize(rules()->checkMaximize(initialMaximizeMode(sessionData), true));
    setFullScreen(rules()->checkFullScreen(initialFullScreenMode(sessionData), true));
    setOnActivities(rules()->checkActivity(initialActivities(sessionRestore ? sessionData : std::nullopt), true));
    setDesktops(rules()->checkDesktops(initialDesktops(sessionRestore ? sessionData : std::nullopt), true));
    setDesktopFileName(rules()->checkDesktopFile(desktopFileName(), true).toUtf8());
    setMinimized(rules()->checkMinimize(initialMinimizeMode(sessionData), true));
    setSkipTaskbar(rules()->checkSkipTaskbar(initialSkipTaskbar(sessionData), true));
    setSkipPager(rules()->checkSkipPager(initialSkipPager(sessionData), true));
    setSkipSwitcher(rules()->checkSkipSwitcher(initialSkipSwitcher(sessionData), true));
    setKeepAbove(rules()->checkKeepAbove(initialKeepAbove(sessionData), true));
    setKeepBelow(rules()->checkKeepBelow(initialKeepBelow(sessionData), true));
    setShortcut(rules()->checkShortcut(initialShortcut(sessionData), true));
    setDecorationPolicy(rules()->checkDecorationPolicy(initialDecorationPolicy(sessionData), true));
    setExcludeFromCapture(rules()->checkExcludeFromCapture(initialExcludeFromCapture(sessionData), true));

    workspace()->rulebook()->discardUsed(this, false); // Remove Apply Now rules.
    updateWindowRules(Rules::All);

    if (sessionData) {
        m_shellSurface->session()->sendRestored();
    }

    configureDecoration();
    scheduleConfigure();
    updateColorScheme();
    updateCapabilities();
    updateIcon();
    setupWindowManagementInterface();

    m_isInitialized = true;
}

void XdgToplevelWindow::updateMaximizeMode(MaximizeMode maximizeMode)
{
    if (m_maximizeMode == maximizeMode) {
        return;
    }
    m_maximizeMode = maximizeMode;
    updateWindowRules(Rules::MaximizeVert | Rules::MaximizeHoriz);
    Q_EMIT maximizedChanged();
}

void XdgToplevelWindow::updateFullScreenMode(bool set)
{
    if (m_isFullScreen == set) {
        return;
    }
    StackingUpdatesBlocker blocker1(workspace());
    m_isFullScreen = set;
    updateLayer();
    updateWindowRules(Rules::Fullscreen);
    Q_EMIT fullScreenChanged();
}

void XdgToplevelWindow::updateCapabilities()
{
    XdgToplevelInterface::Capabilities caps = XdgToplevelInterface::Capability::WindowMenu;

    if (isMaximizable()) {
        caps.setFlag(XdgToplevelInterface::Capability::Maximize);
    }
    if (isFullScreenable()) {
        caps.setFlag(XdgToplevelInterface::Capability::FullScreen);
    }
    if (isMinimizable()) {
        caps.setFlag(XdgToplevelInterface::Capability::Minimize);
    }

    if (m_capabilities != caps) {
        m_capabilities = caps;
        m_shellSurface->sendWmCapabilities(caps);
    }
}

void XdgToplevelWindow::updateIcon()
{
    if (!m_shellSurface->customIcon().isNull()) {
        setIcon(m_shellSurface->customIcon());
        return;
    }
    const QString waylandIconName = QStringLiteral("wayland");
    const QString dfIconName = iconFromDesktopFile();
    const QString iconName = dfIconName.isEmpty() ? waylandIconName : dfIconName;
    if (iconName == icon().name()) {
        return;
    }
    setIcon(QIcon::fromTheme(iconName));
}

QString XdgToplevelWindow::preferredColorScheme() const
{
    if (m_paletteInterface) {
        return rules()->checkDecoColor(m_paletteInterface->palette());
    }
    return rules()->checkDecoColor(QString());
}

void XdgToplevelWindow::installAppMenu(AppMenuInterface *appMenu)
{
    m_appMenuInterface = appMenu;

    auto updateMenu = [this](const AppMenuInterface::InterfaceAddress &address) {
        updateApplicationMenuServiceName(address.serviceName);
        updateApplicationMenuObjectPath(address.objectPath);
    };
    connect(m_appMenuInterface, &AppMenuInterface::addressChanged, this, updateMenu);
    updateMenu(appMenu->address());
}

Gravity XdgToplevelWindow::preferredConfigureGravity() const
{
    return Gravity::BottomRight;
}

Gravity XdgToplevelWindow::preferredSpontaneousGravity() const
{
    if (m_plasmaShellSurface && m_plasmaShellSurface->isPositionSet()) {
        return Gravity::BottomRight;
    } else {
        return Gravity::Center;
    }
}

DecorationMode XdgToplevelWindow::preferredDecorationMode() const
{
    if (!Decoration::DecorationBridge::hasPlugin()) {
        return DecorationMode::Client;
    } else if (isRequestedFullScreen()) {
        return DecorationMode::None;
    }

    DecorationMode serverStyle = DecorationMode::Server;
    if (handlesCutouts() && Decoration::DecorationBridge::supportedStyles().contains(KDecoration3::Style::SimplifiedOverlay)) {
        serverStyle = DecorationMode::SimplifiedOverlay;
    }

    switch (m_decorationPolicy) {
    case DecorationPolicy::None:
        return DecorationMode::None;
    case DecorationPolicy::Server:
        return serverStyle;
    case DecorationPolicy::Shadow:
        if (Decoration::DecorationBridge::supportedStyles().contains(KDecoration3::Style::Shadow)) {
            return DecorationMode::Shadow;
        } else {
            return DecorationMode::Client;
        }
    case DecorationPolicy::ClientPreference:
        if (m_xdgDecoration) {
            switch (m_xdgDecoration->preferredMode()) {
            case XdgToplevelDecorationV1Interface::Mode::Undefined:
                return serverStyle;
            case XdgToplevelDecorationV1Interface::Mode::None:
                return DecorationMode::None;
            case XdgToplevelDecorationV1Interface::Mode::Client:
                return DecorationMode::Client;
            case XdgToplevelDecorationV1Interface::Mode::Server:
                return serverStyle;
            case XdgToplevelDecorationV1Interface::Mode::ServerSideBorder:
                return DecorationMode::Shadow;
            case XdgToplevelDecorationV1Interface::Mode::Overlay:
                if (!handlesCutouts()) {
                    return DecorationMode::Server;
                }
                if (Decoration::DecorationBridge::supportedStyles().contains(KDecoration3::Style::SimplifiedOverlay)) {
                    return DecorationMode::SimplifiedOverlay;
                } else if (Decoration::DecorationBridge::supportedStyles().contains(KDecoration3::Style::Overlay)) {
                    return DecorationMode::Overlay;
                } else {
                    return DecorationMode::Server;
                }
            }
        }

        if (m_serverDecoration) {
            switch (m_serverDecoration->preferredMode()) {
            case ServerSideDecorationManagerInterface::Mode::None:
                return DecorationMode::None;
            case ServerSideDecorationManagerInterface::Mode::Client:
                return DecorationMode::Client;
            case ServerSideDecorationManagerInterface::Mode::Server:
                return serverStyle;
            }
        }

        break;
    }

    return DecorationMode::Client;
}

void XdgToplevelWindow::clearDecoration()
{
    if (m_nextDecoration) {
        disconnect(m_nextDecoration.get(), &KDecoration3::Decoration::nextStateChanged, this, &XdgToplevelWindow::processDecorationState);
    }

    m_nextDecoration = nullptr;
    m_nextDecorationState = nullptr;
}

void XdgToplevelWindow::configureDecoration()
{
    DecorationMode decorationMode = preferredDecorationMode();
    switch (decorationMode) {
    case DecorationMode::None:
    case DecorationMode::Client:
        clearDecoration();
        break;
    case DecorationMode::Server:
    case DecorationMode::Shadow:
    case DecorationMode::Overlay:
    case DecorationMode::SimplifiedOverlay: {
        KDecoration3::Style style = KDecoration3::Style::Titled;
        if (decorationMode == DecorationMode::Shadow) {
            style = KDecoration3::Style::Shadow;
        } else if (decorationMode == DecorationMode::Overlay) {
            style = KDecoration3::Style::Overlay;
        } else if (decorationMode == DecorationMode::SimplifiedOverlay) {
            style = KDecoration3::Style::SimplifiedOverlay;
        }

        if (!m_nextDecoration || m_nextDecoration->style() != style) {
            m_nextDecoration.reset(Workspace::self()->decorationBridge()->createDecoration(this, style));
            if (m_nextDecoration) {
                connect(m_nextDecoration.get(), &KDecoration3::Decoration::nextStateChanged, this, &XdgToplevelWindow::processDecorationState);
                m_nextDecorationState = m_nextDecoration->nextState()->clone();
            }
        }
        if (!m_nextDecoration) {
            qCDebug(KWIN_CORE) << "Failed to create decoration for" << this << "falling back to client-side decoration";
            decorationMode = DecorationMode::Client;
        }
        break;
    }
    }

    // All decoration updates are synchronized to toplevel configure events.
    if (m_xdgDecoration) {
        configureXdgDecoration(decorationMode);
    } else if (m_serverDecoration) {
        configureServerDecoration(decorationMode);
    }
    scheduleConfigure();
}

void XdgToplevelWindow::processDecorationState(std::shared_ptr<KDecoration3::DecorationState> state)
{
    if (isDeleted()) {
        return;
    }

    m_nextDecorationState = state->clone();
    if (m_shellSurface->isConfigured()) {
        scheduleConfigure();
    }
}

void XdgToplevelWindow::configureXdgDecoration(DecorationMode decorationMode)
{
    switch (decorationMode) {
    case DecorationMode::None: // Faked as server side mode under the hood.
        m_xdgDecoration->sendConfigure(XdgToplevelDecorationV1Interface::Mode::None);
        break;
    case DecorationMode::Client:
        m_xdgDecoration->sendConfigure(XdgToplevelDecorationV1Interface::Mode::Client);
        break;
    case DecorationMode::Server:
    case DecorationMode::Overlay:
        m_xdgDecoration->sendConfigure(XdgToplevelDecorationV1Interface::Mode::Server);
        break;
    case DecorationMode::SimplifiedOverlay:
        m_xdgDecoration->sendConfigure(XdgToplevelDecorationV1Interface::Mode::Overlay);
        break;
    case DecorationMode::Shadow:
        m_xdgDecoration->sendConfigure(XdgToplevelDecorationV1Interface::Mode::ServerSideBorder);
        break;
    }
}

void XdgToplevelWindow::configureServerDecoration(DecorationMode decorationMode)
{
    switch (decorationMode) {
    case DecorationMode::None:
        m_serverDecoration->setMode(ServerSideDecorationManagerInterface::Mode::None);
        break;
    case DecorationMode::Client:
        m_serverDecoration->setMode(ServerSideDecorationManagerInterface::Mode::Client);
        break;
    case DecorationMode::Server:
    case DecorationMode::Shadow:
    case DecorationMode::Overlay:
    case DecorationMode::SimplifiedOverlay:
        m_serverDecoration->setMode(ServerSideDecorationManagerInterface::Mode::Server);
        break;
    }
}

void XdgToplevelWindow::installXdgDecoration(XdgToplevelDecorationV1Interface *decoration)
{
    m_xdgDecoration = decoration;

    connect(m_xdgDecoration, &XdgToplevelDecorationV1Interface::destroyed,
            this, &XdgToplevelWindow::clearDecoration);
    connect(m_xdgDecoration, &XdgToplevelDecorationV1Interface::preferredModeChanged, this, [this] {
        if (m_isInitialized) {
            configureDecoration();
        }
    });
}

void XdgToplevelWindow::installServerDecoration(ServerSideDecorationInterface *decoration)
{
    m_serverDecoration = decoration;
    if (m_isInitialized) {
        configureDecoration();
    }

    connect(m_serverDecoration, &ServerSideDecorationInterface::destroyed,
            this, &XdgToplevelWindow::clearDecoration);
    connect(m_serverDecoration, &ServerSideDecorationInterface::preferredModeChanged, this, [this]() {
        if (m_isInitialized) {
            configureDecoration();
        }
    });
}

void XdgToplevelWindow::installPalette(ServerSideDecorationPaletteInterface *palette)
{
    m_paletteInterface = palette;

    connect(m_paletteInterface, &ServerSideDecorationPaletteInterface::paletteChanged,
            this, &XdgToplevelWindow::updateColorScheme);
    connect(m_paletteInterface, &QObject::destroyed,
            this, &XdgToplevelWindow::updateColorScheme);
    updateColorScheme();
}

void XdgToplevelWindow::installXdgDialogV1(XdgDialogV1Interface *dialog)
{
    m_xdgDialog = dialog;

    connect(dialog, &XdgDialogV1Interface::modalChanged, this, &Window::setModal);
    connect(dialog, &QObject::destroyed, this, [this] {
        setModal(false);
    });
    setModal(dialog->isModal());
}

/**
 * \todo This whole plasma shell surface thing doesn't seem right. It turns xdg-toplevel into
 * something completely different! Perhaps plasmashell surfaces need to be implemented via a
 * proprietary protocol that doesn't piggyback on existing shell surface protocols. It'll lead
 * to cleaner code and will be technically correct, but I'm not sure whether this is do-able.
 */
void XdgToplevelWindow::installPlasmaShellSurface(PlasmaShellSurfaceInterface *shellSurface)
{
    m_plasmaShellSurface = shellSurface;

    auto updatePosition = [this, shellSurface] {
        if (!isInteractiveMoveResize()) {
            place(shellSurface->position());

            // Reset the gravities so the top-left corner stays locked when the window size changes.
            m_configureGravity = preferredConfigureGravity();
            m_spontaneousGravity = preferredSpontaneousGravity();
        }
    };
    auto showUnderCursor = [this] {
        // Wait for the first commit
        auto moveUnderCursor = [this] {
            if (input()->hasPointer()) {
                place(input()->globalPointer());
                moveResize(keepInArea(moveResizeGeometry(), workspace()->clientArea(PlacementArea, this, workspace()->outputAt(pos()))));
            }
        };
        connect(this, &Window::readyForPaintingChanged, this, moveUnderCursor, Qt::SingleShotConnection);
    };
    auto updateRole = [this, shellSurface] {
        WindowType type = WindowType::Unknown;
        switch (shellSurface->role()) {
        case PlasmaShellSurfaceInterface::Role::Desktop:
            type = WindowType::Desktop;
            break;
        case PlasmaShellSurfaceInterface::Role::Panel:
            type = WindowType::Dock;
            break;
        case PlasmaShellSurfaceInterface::Role::OnScreenDisplay:
            type = WindowType::OnScreenDisplay;
            break;
        case PlasmaShellSurfaceInterface::Role::Notification:
            type = WindowType::Notification;
            break;
        case PlasmaShellSurfaceInterface::Role::ToolTip:
            type = WindowType::Tooltip;
            break;
        case PlasmaShellSurfaceInterface::Role::CriticalNotification:
            type = WindowType::CriticalNotification;
            break;
        case PlasmaShellSurfaceInterface::Role::AppletPopup:
            type = WindowType::AppletPopup;
            break;
        case PlasmaShellSurfaceInterface::Role::Normal:
        default:
            type = WindowType::Normal;
            break;
        }
        if (m_windowType == type) {
            return;
        }
        m_windowType = type;
        switch (m_windowType) {
        case WindowType::Desktop:
        case WindowType::Dock:
        case WindowType::OnScreenDisplay:
        case WindowType::Notification:
        case WindowType::CriticalNotification:
        case WindowType::Tooltip:
        case WindowType::AppletPopup:
            setOnAllDesktops(true);
#if KWIN_BUILD_ACTIVITIES
            setOnAllActivities(true);
#endif
            break;
        default:
            break;
        }
    };
    connect(shellSurface, &PlasmaShellSurfaceInterface::positionChanged, this, updatePosition);
    connect(shellSurface, &PlasmaShellSurfaceInterface::openUnderCursorRequested, this, showUnderCursor);
    connect(shellSurface, &PlasmaShellSurfaceInterface::roleChanged, this, updateRole);
    connect(shellSurface, &PlasmaShellSurfaceInterface::panelTakesFocusChanged, this, [this] {
        if (m_plasmaShellSurface->panelTakesFocus()) {
            workspace()->activateWindow(this);
        }
    });
    if (shellSurface->isPositionSet()) {
        updatePosition();
    }
    if (shellSurface->wantsOpenUnderCursor()) {
        showUnderCursor();
    }
    updateRole();

    setSkipTaskbar(shellSurface->skipTaskbar());
    connect(shellSurface, &PlasmaShellSurfaceInterface::skipTaskbarChanged, this, [this] {
        setSkipTaskbar(m_plasmaShellSurface->skipTaskbar());
    });

    setSkipSwitcher(shellSurface->skipSwitcher());
    connect(shellSurface, &PlasmaShellSurfaceInterface::skipSwitcherChanged, this, [this] {
        setSkipSwitcher(m_plasmaShellSurface->skipSwitcher());
    });
}

void XdgToplevelWindow::setFullScreen(bool set)
{
    set = rules()->checkFullScreen(set);
    if (set && !isFullScreenable()) {
        return;
    }

    if (m_isRequestedFullScreen == set) {
        return;
    }

    m_isRequestedFullScreen = set;
    configureDecoration();

    if (set) {
        const LogicalOutput *output = m_fullScreenRequestedOutput ? m_fullScreenRequestedOutput.data() : moveResizeOutput();
        setFullscreenGeometryRestore(moveResizeGeometry());
        moveResize(workspace()->clientArea(FullScreenArea, this, output));
    } else {
        m_fullScreenRequestedOutput.clear();
        if (fullscreenGeometryRestore().isValid()) {
            moveResize(RectF(fullscreenGeometryRestore().topLeft(),
                             constrainFrameSize(fullscreenGeometryRestore().size())));
        } else {
            // this can happen when the window was first shown already fullscreen,
            // so let the client set the size by itself
            moveResize(RectF(workspace()->clientArea(PlacementArea, this).topLeft(), QSize(0, 0)));
        }
    }

    markAsPlaced();

    doSetFullScreen();
}

static bool changeMaximizeRecursion = false;
void XdgToplevelWindow::maximize(MaximizeMode mode, const RectF &restore)
{
    if (changeMaximizeRecursion) {
        return;
    }

    if (!isResizable() || isAppletPopup()) {
        return;
    }

    const RectF clientArea = isElectricBorderMaximizing() ? workspace()->clientArea(MaximizeArea, this, interactiveMoveResizeAnchor()) : workspace()->clientArea(MaximizeArea, this, moveResizeOutput());

    const MaximizeMode oldMode = m_requestedMaximizeMode;
    const RectF oldGeometry = moveResizeGeometry();

    mode = rules()->checkMaximize(mode);
    if (m_requestedMaximizeMode == mode) {
        return;
    }

    Q_EMIT maximizedAboutToChange(mode);
    m_requestedMaximizeMode = mode;

    // call into decoration update borders
    if (m_nextDecoration && !(options->borderlessMaximizedWindows() && m_requestedMaximizeMode == MaximizeFull)) {
        changeMaximizeRecursion = true;
        const auto c = m_nextDecoration->window();
        if ((m_requestedMaximizeMode & MaximizeVertical) != (oldMode & MaximizeVertical)) {
            Q_EMIT c->maximizedVerticallyChanged(m_requestedMaximizeMode & MaximizeVertical);
        }
        if ((m_requestedMaximizeMode & MaximizeHorizontal) != (oldMode & MaximizeHorizontal)) {
            Q_EMIT c->maximizedHorizontallyChanged(m_requestedMaximizeMode & MaximizeHorizontal);
        }
        if ((m_requestedMaximizeMode == MaximizeFull) != (oldMode == MaximizeFull)) {
            Q_EMIT c->maximizedChanged(m_requestedMaximizeMode == MaximizeFull);
        }
        changeMaximizeRecursion = false;
    }

    if (options->borderlessMaximizedWindows()) {
        setNoBorder(m_requestedMaximizeMode == MaximizeFull);
    }

    if (!restore.isNull()) {
        setGeometryRestore(restore);
    } else {
        if (requestedQuickTileMode() == QuickTileMode(QuickTileFlag::None)) {
            RectF savedGeometry = geometryRestore();
            if (!(oldMode & MaximizeVertical)) {
                savedGeometry.setTop(oldGeometry.top());
                savedGeometry.setBottom(oldGeometry.bottom());
            }
            if (!(oldMode & MaximizeHorizontal)) {
                savedGeometry.setLeft(oldGeometry.left());
                savedGeometry.setRight(oldGeometry.right());
            }
            setGeometryRestore(savedGeometry);
        }
    }

    if (m_requestedMaximizeMode != MaximizeRestore) {
        exitQuickTileMode();
    }

    RectF geometry = oldGeometry;

    if (m_requestedMaximizeMode & MaximizeHorizontal) {
        // Stretch the window vertically to fit the size of the maximize area.
        geometry.setLeft(clientArea.left());
        geometry.setRight(clientArea.right());
    } else if (oldMode & MaximizeHorizontal) {
        if (geometryRestore().isValid()) {
            // The window is no longer maximized horizontally and the saved geometry is valid.
            geometry.setWidth(std::max(geometryRestore().width(), minSize().width()));
            geometry.moveHorizontalCenter(geometryRestore().horizontalCenter());
        } else {
            // The window is no longer maximized horizontally and the saved geometry is
            // invalid. This would happen if the window had been mapped in the maximized state.
            // We ask the client to resize the window horizontally to its preferred size.
            geometry.setX(clientArea.x());
            geometry.setWidth(0);
        }
    }

    if (m_requestedMaximizeMode & MaximizeVertical) {
        // Stretch the window horizontally to fit the size of the maximize area.
        geometry.setTop(clientArea.top());
        geometry.setBottom(clientArea.bottom());
    } else if (oldMode & MaximizeVertical) {
        if (geometryRestore().isValid()) {
            // The window is no longer maximized vertically and the saved geometry is valid.
            geometry.setHeight(std::max(geometryRestore().height(), minSize().height()));
            geometry.moveVerticalCenter(geometryRestore().verticalCenter());
        } else {
            // The window is no longer maximized vertically and the saved geometry is
            // invalid. This would happen if the window had been mapped in the maximized state.
            // We ask the client to resize the window vertically to its preferred size.
            geometry.setY(clientArea.y());
            geometry.setHeight(0);
        }
    }

    moveResize(geometry);
    markAsPlaced();

    doSetMaximized();
}

void XdgToplevelWindow::handleCutoutsCreated()
{
    // might change to overlayed mode
    configureDecoration();
    updateCutouts();
}

void XdgToplevelWindow::handleDecorationChanged()
{
    if (nextDecoration()) {
        connect(nextDecoration(), &KDecoration3::Decoration::cutoutsChanged,
                this, &XdgToplevelWindow::updateCutouts, Qt::UniqueConnection);
    }
    updateCutouts();
}

void XdgToplevelWindow::updateCutouts()
{
    if (!m_surface->cutouts()) {
        if (nextDecoration() && nextDecoration()->isOverlay()) {
            configureDecoration();
        }
        return;
    }
    if (nextDecoration() && nextDecoration()->isOverlay()) {
        m_surface->cutouts()->setCutouts(nextDecoration()->cutouts() | std::ranges::to<QList<RectF>>(), m_borderRadius);
    } else {
        m_surface->cutouts()->setCutouts({}, m_borderRadius);
    }
}

XdgPopupWindow::XdgPopupWindow(XdgPopupInterface *shellSurface)
    : XdgSurfaceWindow(shellSurface->xdgSurface())
    , m_shellSurface(shellSurface)
{
    setOutput(workspace()->activeOutput());
    setMoveResizeOutput(workspace()->activeOutput());
    setSkipSwitcher(true);

    m_windowType = WindowType::Unknown;

    connect(shellSurface, &XdgPopupInterface::grabRequested,
            this, &XdgPopupWindow::handleGrabRequested);
    connect(shellSurface, &XdgPopupInterface::initializeRequested,
            this, &XdgPopupWindow::initialize);
    connect(shellSurface, &XdgPopupInterface::repositionRequested,
            this, &XdgPopupWindow::handleRepositionRequested);
    connect(shellSurface, &XdgPopupInterface::aboutToBeDestroyed,
            this, &XdgPopupWindow::destroyWindow);
}

void XdgPopupWindow::handleRoleCommit()
{
    m_windowGeometry = snapToPixels(m_shellSurface->xdgSurface()->windowGeometry(), targetScale());

    RectF frameGeometry(pos(), clientSizeToFrameSize(m_windowGeometry.size()));
    if (const XdgSurfaceConfigure *configureEvent = lastAcknowledgedConfigure()) {
        frameGeometry.moveTopLeft(configureEvent->bounds.topLeft());
    }

    updateGeometry(frameGeometry);
}

void XdgPopupWindow::handleRoleDestroyed()
{
    if (transientFor()) {
        disconnect(transientFor(), &Window::frameGeometryChanged,
                   this, &XdgPopupWindow::relayout);
        disconnect(transientFor(), &Window::closed,
                   this, &XdgPopupWindow::popupDone);
    }

    m_shellSurface->disconnect(this);

    XdgSurfaceWindow::handleRoleDestroyed();
}

void XdgPopupWindow::handleRepositionRequested(quint32 token)
{
    m_repositionToken = token;

    if (m_isInitialized) {
        updateRelativePlacement();
        relayout();
    }
}

void XdgPopupWindow::updateRelativePlacement()
{
    const QPointF parentPosition = transientFor()->nextFramePosToClientPos(transientFor()->pos());
    const RectF bounds = workspace()->clientArea(transientFor()->isFullScreen() ? FullScreenArea : PlacementArea, transientFor()).translated(-parentPosition);
    const XdgPositioner positioner = m_shellSurface->positioner();

    m_relativePlacement = positioner.placement(bounds);
}

void XdgPopupWindow::relayout()
{
    if (m_shellSurface->positioner().isReactive()) {
        updateRelativePlacement();
    }
    place(transientPlacement());
    scheduleConfigure();
}

XdgPopupWindow::~XdgPopupWindow()
{
}

bool XdgPopupWindow::hasPopupGrab() const
{
    return m_haveExplicitGrab;
}

void XdgPopupWindow::popupDone()
{
    m_shellSurface->sendPopupDone();
    destroyWindow();
}

bool XdgPopupWindow::isPopupWindow() const
{
    return true;
}

bool XdgPopupWindow::isTransient() const
{
    return true;
}

bool XdgPopupWindow::isPlaceable() const
{
    return false;
}

bool XdgPopupWindow::isResizable() const
{
    return false;
}

bool XdgPopupWindow::isMovable() const
{
    return false;
}

bool XdgPopupWindow::isMovableAcrossScreens() const
{
    return false;
}

RectF XdgPopupWindow::transientPlacement() const
{
    const QPointF parentPosition = transientFor()->nextFramePosToClientPos(transientFor()->pos());
    return m_relativePlacement.translated(parentPosition);
}

bool XdgPopupWindow::isCloseable() const
{
    return false;
}

void XdgPopupWindow::closeWindow()
{
}

bool XdgPopupWindow::acceptsFocus() const
{
    return false;
}

XdgSurfaceConfigure *XdgPopupWindow::sendRoleConfigure()
{
    sendPreferredSurfaceState();

    if (m_repositionToken) {
        m_shellSurface->sendRepositioned(*m_repositionToken);
        m_repositionToken.reset();
    }

    const quint32 serial = m_shellSurface->sendConfigure(m_relativePlacement);

    XdgSurfaceConfigure *configureEvent = new XdgSurfaceConfigure();
    configureEvent->bounds = moveResizeGeometry();
    configureEvent->serial = serial;
    configureEvent->gravity = m_configureGravity;
    configureEvent->scale = m_nextTargetScale;

    return configureEvent;
}

void XdgPopupWindow::handleGrabRequested(SeatInterface *seat, quint32 serial)
{
    m_haveExplicitGrab = true;
}

void XdgPopupWindow::initialize()
{
    Window *parent = waylandServer()->findWindow(m_shellSurface->parentSurface());
    if (!parent) {
        popupDone();
        return;
    }

    parent->addTransient(this);
    setTransientFor(parent);
    setDesktops(parent->desktops());
#if KWIN_BUILD_ACTIVITIES
    setOnActivities(parent->activities());
#endif

    updateRelativePlacement();
    connect(parent, &Window::frameGeometryChanged, this, &XdgPopupWindow::relayout);
    connect(parent, &Window::closed, this, &XdgPopupWindow::popupDone);

    place(transientPlacement());
    scheduleConfigure();

    m_isInitialized = true;
}

void XdgPopupWindow::doSetNextTargetScale()
{
    if (isDeleted()) {
        return;
    }
    if (m_shellSurface->isConfigured()) {
        scheduleConfigure();
    }
}

void XdgPopupWindow::doSetPreferredBufferTransform()
{
    if (isDeleted()) {
        return;
    }
    if (m_shellSurface->isConfigured()) {
        scheduleConfigure();
    }
}

void XdgPopupWindow::doSetPreferredColorDescription()
{
    if (isDeleted()) {
        return;
    }
    if (m_shellSurface->isConfigured()) {
        scheduleConfigure();
    }
}

} // namespace KWin

#include "moc_xdgshellwindow.cpp"
