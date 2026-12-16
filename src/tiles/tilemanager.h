/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2022 Marco Martin <mart@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <kwin_export.h>

#include "effect/globals.h"

#include <QJsonValue>
#include <QObject>
#include <qqmlintegration.h>

class QTimer;

namespace KWin
{

class LogicalOutput;
class RectF;
class RootTile;
class QuickRootTile;
class VirtualDesktop;
class Tile;
class Window;

/**
 * Custom tiling zones management per output.
 */
class KWIN_EXPORT TileManager : public QObject
{
    Q_OBJECT
    QML_ANONYMOUS

    Q_PROPERTY(KWin::Tile *rootTile READ rootTile NOTIFY rootTileChanged)

public:
    explicit TileManager(LogicalOutput *parent = nullptr);

    LogicalOutput *output() const;

    void addDesktop(VirtualDesktop *desktop);
    void removeDesktop(VirtualDesktop *desktop);

    Q_INVOKABLE KWin::Tile *bestTileForPosition(qreal x, qreal y); // For scripting
    RootTile *rootTile(VirtualDesktop *desktop) const;
    RootTile *rootTile() const;
    QuickRootTile *quickRootTile(VirtualDesktop *desktop) const;
    QuickRootTile *quickRootTile() const;
    KWin::Tile *quickTile(QuickTileMode mode) const;

    Tile *tileForWindow(Window *window, VirtualDesktop *desktop);
    void forgetWindow(Window *window, VirtualDesktop *desktop);

Q_SIGNALS:
    void rootTileChanged(KWin::Tile *rootTile);

private:
    void readSettings(RootTile *rootTile);
    void saveSettings();
    QJsonObject tileToJSon(Tile *parentTile);
    Tile *parseTilingJSon(const QJsonValue &val, const RectF &availableArea, Tile *parentTile);

    Q_DISABLE_COPY(TileManager)

    LogicalOutput *m_output = nullptr;
    std::unique_ptr<QTimer> m_saveTimer;

    QHash<VirtualDesktop *, RootTile *> m_rootTiles;
    QHash<VirtualDesktop *, QuickRootTile *> m_quickRootTiles;
};

KWIN_EXPORT QDebug operator<<(QDebug debug, const TileManager *tileManager);

} // namespace KWin
