/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "effect/effect.h"

namespace KWin
{

class VirtualDesktop;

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
    void desktopChanged(KWin::VirtualDesktop *old, KWin::VirtualDesktop *current, KWin::EffectWindow *with, KWin::LogicalOutput *output);

private:
    bool m_announceVirtualDesktopChanges;
};

inline bool AccessibilityEffect::announceVirtualDesktopChanges() const
{
    return m_announceVirtualDesktopChanges;;
}

} // namespace KWin