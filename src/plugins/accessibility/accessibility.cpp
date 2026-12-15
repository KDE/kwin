/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/


#include <QAccessible>
#include <QAccessibleInterface>
#include <QAccessibleEvent>
#include <KLocalizedString>

#include "virtualdesktops.h"
#include "effect/effecthandler.h"
#include "accessibilityconfig.h"
#include "accessibility.h"

#include "workspace.h"

namespace KWin
{

AccessiblePluginInterface::AccessiblePluginInterface(AccessibilityEffect* effect, KWin::LogicalOutput* output)
    : m_output(output),
      m_effect(effect)
{

}

void AccessiblePluginInterface::announce(const QString& message, const QAccessible::AnnouncementPoliteness& politeness)
{
    auto announcement = new QAccessibleAnnouncementEvent(this, message);
    announcement->setPoliteness(politeness);
    QAccessible::updateAccessibility(announcement);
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
    return m_output->geometry();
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
    AccessibilityConfig::instance(effects->config());
    reconfigure(ReconfigureAll);

    connect(effects, &EffectsHandler::desktopChanged, this, &AccessibilityEffect::desktopChanged);
    connect(Workspace::self(), &Workspace::outputAdded, this, &AccessibilityEffect::outputAdded);
    connect(Workspace::self(), &Workspace::outputRemoved, this, &AccessibilityEffect::outputRemoved);
    
    for (LogicalOutput* output : Workspace::self()->outputs()) {
        this->outputAdded(output);
    }
}

AccessibilityEffect::~AccessibilityEffect()
{

}

void AccessibilityEffect::reconfigure(ReconfigureFlags flags)
{
    m_announceVirtualDesktopChanges = AccessibilityConfig::announceVirtualDesktopChanges();
    Effect::reconfigure(flags);
}

void AccessibilityEffect::outputAdded(KWin::LogicalOutput* output)
{
    auto outputInterface = new AccessiblePluginInterface(this, output);
    m_outputs[output->uuid()] = outputInterface;
}

void AccessibilityEffect::outputRemoved(KWin::LogicalOutput* output)
{
    m_outputs.remove(output->uuid());
}


void AccessibilityEffect::desktopChanged(KWin::VirtualDesktop *old, KWin::VirtualDesktop *current, KWin::EffectWindow *with, KWin::LogicalOutput *output)
{
    if (!m_announceVirtualDesktopChanges || !QAccessible::isActive()) {
        return;
    }

    auto outputInterface = this->m_outputs.find(output->uuid());
    if (outputInterface == this->m_outputs.end()) {
        return;
    }

    outputInterface.value()->announce(i18nc("@info Read by screen reader when switching between virtual desktops, %1 is the name of the new virtual desktop", "Switched to %1", current->name()), QAccessible::AnnouncementPoliteness::Assertive);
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