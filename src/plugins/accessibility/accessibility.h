/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QAccessibleInterface>

#include "effect/effect.h"

namespace KWin
{

class VirtualDesktop;
class AccessibilityEffect;

class AccessiblePluginInterface : public QAccessibleInterface
{
public:
    AccessiblePluginInterface(AccessibilityEffect* effect, KWin::LogicalOutput* output);

public:
    void announce(const QString& message, const QAccessible::AnnouncementPoliteness& politeness);
    bool isValid() const override;
    QObject *object() const override;
    QWindow *window() const override;
    QAccessibleInterface *childAt(int x, int y) const override;
    QAccessibleInterface *parent() const override;
    QAccessibleInterface *child(int index) const override;
    int childCount() const override;
    int indexOfChild(const QAccessibleInterface *) const override;
    QString text(QAccessible::Text t) const override;
    void setText(QAccessible::Text t, const QString &text) override;
    QRect rect() const override;
    QAccessible::Role role() const override;
    QAccessible::State state() const override;

private:
    KWin::LogicalOutput* m_output;
    AccessibilityEffect* m_effect;
    QAccessible::State m_state;
};

class AccessibilityEffect : public Effect
{
    Q_OBJECT
    Q_PROPERTY(bool announceVirtualDesktopChanges READ announceVirtualDesktopChanges)

public:
    AccessibilityEffect();
    ~AccessibilityEffect() override;

    void reconfigure(ReconfigureFlags) override;

    bool isActive() const override;

    static bool supported();

    bool announceVirtualDesktopChanges() const;

private Q_SLOTS:
    void outputAdded(KWin::LogicalOutput* output);
    void outputRemoved(KWin::LogicalOutput* output);
    void desktopChanged(KWin::VirtualDesktop *old, KWin::VirtualDesktop *current, KWin::EffectWindow *with, KWin::LogicalOutput *output);

private:
    QMap<QString, AccessiblePluginInterface*> m_outputs;
    bool m_announceVirtualDesktopChanges;
};

inline bool AccessibilityEffect::announceVirtualDesktopChanges() const
{
    return m_announceVirtualDesktopChanges;;
}

} // namespace KWin