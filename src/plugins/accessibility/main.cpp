/*
    SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "accessibility.h"

namespace KWin
{

KWIN_EFFECT_FACTORY_SUPPORTED(AccessibilityEffect,
                              "metadata.json.stripped",
                              return AccessibilityEffect::supported();)

} // namespace KWin

#include "main.moc"
