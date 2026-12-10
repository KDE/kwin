/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/


#include <QAccessible>
#include <QAccessibleEvent>

#include "virtualdesktops.h"
#include "effect/effecthandler.h"
#include "accessibilityconfig.h"
#include "accessibility.h"

namespace KWin
{

AccessibilityEffect::AccessibilityEffect()
{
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

    QAccessibleAnnouncementEvent* e = new QAccessibleAnnouncementEvent(this, "Switched to new desktop");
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