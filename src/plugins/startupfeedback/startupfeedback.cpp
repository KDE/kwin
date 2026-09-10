/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2010 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 David Redondo <kde@david-redondo.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "startupfeedback.h"
// Qt
#include <QApplication>
#include <QDBusConnectionInterface>
#include <QDBusServiceWatcher>
#include <QFile>
#include <QSize>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
// KDE
#include <KConfigGroup>
#include <KSharedConfig>
// KWin
#include "core/output.h"
#include "core/pixelgrid.h"
#include "core/rendertarget.h"
#include "core/renderviewport.h"
#include "cursor.h"
#include "cursorsource.h"
#include "effect/effecthandler.h"
#include "pointer_input.h"
#include "scene/imageitem.h"
#include "scene/workspacescene.h"
#include "workspace.h"

// based on StartupId in KRunner by Lubos Lunak
// SPDX-FileCopyrightText: 2001 Lubos Lunak <l.lunak@kde.org>

Q_LOGGING_CATEGORY(KWIN_STARTUPFEEDBACK, "kwin_effect_startupfeedback", QtWarningMsg)

namespace KWin
{

using namespace std::chrono_literals;

// duration of one bounce animation
static const std::chrono::nanoseconds BOUNCE_DURATION = 500ms;
static const int s_startupDefaultTimeout = 5;

StartupFeedbackEffect::StartupFeedbackEffect()
    : m_spinnerActive(false)
    , m_bounceSizesRatio(1.0)
    , m_elapsed(0)
    , m_type(BouncingFeedback)
    , m_cursorSize(24)
    , m_configWatcher(KConfigWatcher::create(KSharedConfig::openConfig("klaunchrc", KConfig::NoGlobals)))
    , m_splashVisible(false)
{
    connect(effects, &EffectsHandler::startupAdded, this, &StartupFeedbackEffect::gotNewStartup);
    connect(effects, &EffectsHandler::startupRemoved, this, &StartupFeedbackEffect::gotRemoveStartup);
    connect(effects, &EffectsHandler::startupChanged, this, &StartupFeedbackEffect::gotStartupChange);

    connect(m_configWatcher.data(), &KConfigWatcher::configChanged, this, [this]() {
        reconfigure(ReconfigureAll);
    });
    reconfigure(ReconfigureAll);

    m_splashVisible = QDBusConnection::sessionBus().interface()->isServiceRegistered(QStringLiteral("org.kde.KSplash"));
    auto serviceWatcher = new QDBusServiceWatcher(QStringLiteral("org.kde.KSplash"), QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(serviceWatcher, &QDBusServiceWatcher::serviceRegistered, this, [this] {
        m_splashVisible = true;
        stop();
    });
    connect(serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        m_splashVisible = false;
        gotRemoveStartup({}); // Start the next feedback
    });
}

StartupFeedbackEffect::~StartupFeedbackEffect()
{
    stop();
}

bool StartupFeedbackEffect::supported()
{
    return effects->animationsSupported();
}

void StartupFeedbackEffect::reconfigure(Effect::ReconfigureFlags flags)
{
    KConfigGroup c = m_configWatcher->config()->group(QStringLiteral("FeedbackStyle"));
    const bool busyCursor = c.readEntry("BusyCursor", true);

    c = m_configWatcher->config()->group(QStringLiteral("BusyCursorSettings"));
    m_timeout = std::chrono::seconds(c.readEntry("Timeout", s_startupDefaultTimeout));

    const bool busyBouncing = c.readEntry("Bouncing", true);
    const bool busySpinner = c.readEntry("Spinner", false);
    if (!busyCursor) {
        m_type = NoFeedback;
    } else if (busySpinner) {
        m_type = SpinnerFeedback;
    } else if (busyBouncing) {
        m_type = BouncingFeedback;
    } else {
        m_type = PassiveFeedback;
    }
    if (m_item || m_spinnerActive) {
        stop();
        start(m_startups[m_currentStartup]);
    }
}

void StartupFeedbackEffect::prePaintScreen(ScreenPrePaintData &data)
{
    const auto time = m_clock.tick(data.view);

    if (m_item && effects->isCursorHidden()) {
        stop();
    }
    if (m_item) {
        if (m_type == BouncingFeedback) {
            m_elapsed = (m_elapsed + time) % BOUNCE_DURATION;
            const qreal t = progressRatio(m_elapsed, BOUNCE_DURATION);
            const qreal squeeze = std::pow(std::cos((t - 0.25) * M_PI), 2) * 24 - 12;
            const QSize bounceSize = QSize(64 + squeeze, 64 - squeeze);
            QTransform transform;
            transform.scale(bounceSize.width() / 64.0, bounceSize.height() / 64.0);
            transform.translate(-bounceSize.width() / 16.0, -bounceSize.height() / 16.0);
            m_item->setTransform(transform);
        }
        m_item->setPosition(feedbackOffset());
    }
    effects->prePaintScreen(data);
}

void StartupFeedbackEffect::postPaintScreen()
{
    if (m_item) {
        m_item->scheduleFrame();
    }
    effects->postPaintScreen();
}

void StartupFeedbackEffect::gotNewStartup(const QString &id, const QIcon &icon)
{
    if (Cursors::self()->isCursorHidden()) {
        return;
    }

    const Cursor *mouse = Cursors::self()->mouse();
    if (mouse->source() && mouse->source()->isBlank()) {
        return;
    }

    Startup &startup = m_startups[id];
    startup.icon = icon;

    startup.expiredTimer = std::make_unique<QTimer>();
    // Stop the animation if the startup doesn't finish within reasonable interval.
    connect(startup.expiredTimer.get(), &QTimer::timeout, this, [this, id]() {
        gotRemoveStartup(id);
    });
    startup.expiredTimer->setSingleShot(true);
    startup.expiredTimer->start(m_timeout);

    m_currentStartup = id;
    start(startup);
}

void StartupFeedbackEffect::gotRemoveStartup(const QString &id)
{
    if (!m_startups.remove(id)) {
        return;
    }
    if (m_startups.isEmpty()) {
        m_currentStartup.clear();
        stop();
        return;
    }
    m_currentStartup = m_startups.begin().key();
    start(m_startups[m_currentStartup]);
}

void StartupFeedbackEffect::gotStartupChange(const QString &id, const QIcon &icon)
{
    if (m_currentStartup == id) {
        Startup &currentStartup = m_startups[m_currentStartup];
        if (!icon.isNull() && icon.name() != currentStartup.icon.name()) {
            currentStartup.icon = icon;
            start(currentStartup);
        }
    }
}

void StartupFeedbackEffect::start(const Startup &startup)
{
    if (m_type == NoFeedback || m_splashVisible || effects->isCursorHidden()) {
        return;
    }

    if (m_type == SpinnerFeedback) {
        if (!m_spinnerActive) {
            input()->pointer()->addBusyCursor();
            m_spinnerActive = true;
        }
        return;
    }

    const LogicalOutput *output = effects->screenAt(effects->cursorPos().toPoint());
    if (!output) {
        return;
    }

    // read details about the mouse-cursor theme define per default
    KConfigGroup mousecfg(effects->inputConfig(), QStringLiteral("Mouse"));
    m_cursorSize = mousecfg.readEntry("cursorSize", 24);

    int iconSize = m_cursorSize / 1.5;
    if (!iconSize) {
        iconSize = QApplication::style()->pixelMetric(QStyle::PM_SmallIconSize);
    }
    // get ratio for bouncing cursor so we don't need to manually calculate the sizes for each icon size
    switch (m_type) {
    case BouncingFeedback:
    case PassiveFeedback:
        m_bounceSizesRatio = iconSize / 16.0;
        break;
    case NoFeedback:
    case SpinnerFeedback:
        Q_UNREACHABLE();
    }

    m_item = std::make_unique<ImageItem>(effects->scene()->cursorItem());
    m_item->setPosition(feedbackOffset());
    m_item->setImage(startup.icon.pixmap(QSize(iconSize, iconSize), output->scale()).toImage());
    m_item->setSize(feedbackIconSize());
}

void StartupFeedbackEffect::stop()
{
    if (m_spinnerActive) {
        input()->pointer()->removeBusyCursor();
        m_spinnerActive = false;
    }
    if (!m_item) {
        return;
    }
    m_clock.reset();
    m_item.reset();
}

QSize StartupFeedbackEffect::feedbackIconSize() const
{
    return QSize(16, 16) * m_bounceSizesRatio;
}

QPointF StartupFeedbackEffect::feedbackOffset() const
{
    int offset;
    if (m_cursorSize <= 16) {
        offset = 8 + 7;
    } else if (m_cursorSize <= 32) {
        offset = 16 + 7;
    } else if (m_cursorSize <= 48) {
        offset = 24 + 7;
    } else {
        offset = 32 + 7;
    }

    QPointF offsetPoint = QPoint(offset, offset);

    // Bound the effect within output with quarter-offset margins
    const QPointF cursorPoint = cursorPos();
    const QSize size = feedbackIconSize();

    const RectF outputGeometry = workspace()->outputAt(cursorPoint)->geometryF();
    const RectF feedbackRect = RectF(cursorPoint.x() + offset, cursorPoint.y() + offset, size.width(), size.height());
    const qreal margin = offset / 4.0;

    if (feedbackRect.right() > outputGeometry.right() - margin) {
        offsetPoint.setX(offsetPoint.x() + (outputGeometry.right() - margin - feedbackRect.right()));
    } else if (feedbackRect.left() < outputGeometry.left() + margin) {
        offsetPoint.setX(offsetPoint.x() + (outputGeometry.left() + margin - feedbackRect.left()));
    }

    if (feedbackRect.bottom() > outputGeometry.bottom() - margin) {
        offsetPoint.setY(offsetPoint.y() + (outputGeometry.bottom() - margin - feedbackRect.bottom()));
    } else if (feedbackRect.top() < outputGeometry.top() + margin) {
        offsetPoint.setY(offsetPoint.y() + (outputGeometry.top() + margin - feedbackRect.top()));
    }

    // Add bounce
    int yBounceOffset = 0;
    if (m_type == BouncingFeedback) {
        yBounceOffset = std::sin((progressRatio(m_elapsed, BOUNCE_DURATION) + 1) * M_PI) * 24 + 8;
    }

    offsetPoint.setY(offsetPoint.y() + yBounceOffset);
    return offsetPoint;
}

bool StartupFeedbackEffect::isActive() const
{
    return bool(m_item);
}

} // namespace

#include "moc_startupfeedback.cpp"
