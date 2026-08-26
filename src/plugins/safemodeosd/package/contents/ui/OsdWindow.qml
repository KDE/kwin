/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2012, 2013 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2026 Jakob Petsovits <jpetso@petsovits.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
import QtQuick
import QtQuick.Window as QuickWindow
import QtQuick.Layouts
import org.kde.plasma.components as PlasmaComponents
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.extras as PlasmaExtras
import org.kde.kirigami as Kirigami
import org.kde.kwin

PlasmaCore.Window {
    id: backgroundWindow
    flags: Qt.BypassWindowManagerHint | Qt.SplashScreen | Qt.FramelessWindowHint | /*Qt.WindowStaysOnTopHint | */Qt.WindowDoesNotAcceptFocus

    required property var screen
    property rect screenGeometry: Workspace.clientArea(KWin.MaximizeArea, screen, Workspace.currentDesktopForScreen(screen));
    property bool atBottom: false

    width: textWindow.width
    height: textWindow.height
    x: textWindow.x
    y: textWindow.y
    opacity: 0.5

    Component.onCompleted: {
        backgroundWindow.show();
        textWindow.show();
    }

    Item {
    }

    QuickWindow.Window {
        id: textWindow
        width: Math.ceil(textElements.implicitWidth) + 2 * Kirigami.Units.largeSpacing
        height: textElements.implicitHeight + 2 * Kirigami.Units.largeSpacing
        x: screenGeometry.x + screenGeometry.width - dialogItem.implicitWidth - 6 * Kirigami.Units.largeSpacing
        y: screenGeometry.y + screenGeometry.height - dialogItem.implicitHeight - 6 * Kirigami.Units.largeSpacing

        flags: Qt.BypassWindowManagerHint | Qt.SplashScreen | Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
        color: "transparent"

        Item {
            id: dialogItem

            implicitWidth: Math.ceil(textElements.implicitWidth) + 2 * Kirigami.Units.largeSpacing
            implicitHeight: textElements.implicitHeight + 2 * Kirigami.Units.largeSpacing

            ColumnLayout {
                id: textElements
                anchors.fill: parent

                spacing: 0

                Kirigami.Heading {
                    id: title
                    text: i18nc("@title OSD text to remind the user that they are in a Safe Mode session", "Safe Mode")
                    // Emulate the size of a level 1 heading
                    font.pointSize: Math.round(Kirigami.Theme.defaultFont.pointSize * 1.35)

                    Layout.alignment: Qt.AlignHCenter
                    wrapMode: Text.NoWrap
                    elide: Text.ElideRight
                }

                PlasmaComponents.Label {
                    id: subtitle
                    text: i18nc("@info OSD subtitle to remind the user that they are in a Safe Mode session", "Desktop and application settings are temporary.\nAny changes will be lost after logout.")
                    Layout.alignment: Qt.AlignHCenter
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.NoWrap
                    elide: Text.ElideRight
                }

                DragHandler {
                    target: null
                    cursorShape: Qt.DragMoveCursor
                    onActiveChanged: {
                        if (active) {
                            textWindow.startSystemMove();
                        }
                    }
                }
            }
        }
    }
}
