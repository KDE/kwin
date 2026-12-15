# KWin - the KDE window manager
# This file is part of the KDE project.
#
# SPDX-FileCopyrightText: 2026 Ritchie Frodomar <ritchie@kde.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

#######################################
# Effect

set(accessibility_SOURCES
        main.cpp
        accessibility.cpp
)

kconfig_add_kcfg_files(accessibility_SOURCES
        accessibilityconfig.kcfgc
)

kwin_add_builtin_effect(accessibility ${accessibility_SOURCES})
target_link_libraries(accessibility PRIVATE
        kwin

        KF6::ConfigGui
        KF6::I18n
)