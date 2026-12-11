/*
    SPDX-FileCopyrightText: 2026 Kai Uwe Broulik <kde@broulik.de>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "desktopbackgrounditem.h"

namespace KWin
{

class LogicalOutput;
class VirtualDesktop;

/*!
 * \qmltype DesktopIcons
 * \inqmlmodule org.kde.kwin
 * \brief The DesktopIconsItem type represents a desktop icons window.
 *
 * The DesktopBackgroundItem type is a convenience helper that represents the desktop
 * icons and widgets on the specified screen, virtual desktop, and activity.
 */
class DesktopIconsItem : public DesktopBackgroundItem
{
    Q_OBJECT
    QML_NAMED_ELEMENT(DesktopIcons)

public:
    explicit DesktopIconsItem(QQuickItem *parent = nullptr);

protected:
    void updateWindow() override;
};

} // namespace KWin
