/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/


#include <QAccessible>
#include <QAccessibleInterface>
#include <QAccessibleEvent>

#include "virtualdesktops.h"
#include "effect/effecthandler.h"
#include "accessibilityconfig.h"
#include "accessibility.h"

namespace KWin
{

AccessiblePluginInterface::AccessiblePluginInterface(AccessibilityEffect* effect)
    : m_effect(effect)
{

}

bool AccessiblePluginInterface::isValid() const
{
    return true;
}

QObject *AccessiblePluginInterface::object() const
{
    return m_effect;
}

QWindow *AccessiblePluginInterface::window() const
{
    return nullptr;
}

QAccessibleInterface *AccessiblePluginInterface::childAt(int x, int y) const
{
    return nullptr;
}

QAccessibleInterface *AccessiblePluginInterface::parent() const
{
    return nullptr;
}

QAccessibleInterface *AccessiblePluginInterface::child(int index) const
{
    return nullptr;
}

int AccessiblePluginInterface::childCount() const
{
    return 0;
}

int AccessiblePluginInterface::indexOfChild(const QAccessibleInterface *) const
{
    return -1;
}

QString AccessiblePluginInterface::text(QAccessible::Text t) const
{
    return QStringLiteral("KWin");
}

void AccessiblePluginInterface::setText(QAccessible::Text t, const QString &text)
{
}

QRect AccessiblePluginInterface::rect() const
{
    return QRect(0, 0, 3840, 2160);
}

QAccessible::Role AccessiblePluginInterface::role() const
{
    return QAccessible::Role::Client;
}

QAccessible::State AccessiblePluginInterface::state() const
{
    return m_state;
}


AccessibilityEffect::AccessibilityEffect()
{
    m_accessibleInterface = new AccessiblePluginInterface(this);

    AccessibilityConfig::instance(effects->config());
    reconfigure(ReconfigureAll);

    connect(effects, &EffectsHandler::desktopChanged, this, &AccessibilityEffect::desktopChanged);
}

AccessibilityEffect::~AccessibilityEffect()
{

}

void AccessibilityEffect::reconfigure(ReconfigureFlags flags)
{
    m_announceVirtualDesktopChanges = AccessibilityConfig::announceVirtualDesktopChanges();
    Effect::reconfigure(flags);
}

void AccessibilityEffect::desktopChanged(KWin::VirtualDesktop *old, KWin::VirtualDesktop *current, KWin::EffectWindow *with, KWin::LogicalOutput *output)
{
    if (!m_announceVirtualDesktopChanges || !QAccessible::isActive()) {
        return;
    }

    QAccessibleAnnouncementEvent* e = new QAccessibleAnnouncementEvent(m_accessibleInterface, "Switched to new desktop");
    e->setPoliteness(QAccessible::AnnouncementPoliteness::Assertive);
    QAccessible::updateAccessibility(e);
}

bool AccessibilityEffect::isActive() const
{
    return true;
}

bool AccessibilityEffect::supported()
{
    return true;
}

} // namespace KWin

#include "accessibility.moc"