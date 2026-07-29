/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "blur.h"

namespace KWin
{

KWIN_EFFECT_FACTORY_ENABLED(BlurEffect,
                            "metadata.json.stripped",
                            return BlurEffect::enabledByDefault();)

} // namespace KWin

#include "main.moc"
