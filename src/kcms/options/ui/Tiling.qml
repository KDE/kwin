/*
    SPDX-FileCopyrightText: 2026 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

import QtQuick
import QtQuick.Controls as QQC2

import org.kde.kcmutils as KCM
import org.kde.kirigami as Kirigami
import org.kde.kquickcontrols as KQuickControls

import org.kde.plasma.kcm.kwinoptions

Kirigami.Form {
    Kirigami.FormGroup {
        title: i18ndc("kcmkwm", "@title:group", "Quick tiling")
        Kirigami.FormEntry {
            contentItem: QQC2.CheckBox {
                Kirigami.FormData.label: i18nd("kcmkwm", "&Quick tile:")
                text: i18nd("kcmkwm", "Windows dragged to left or right screen edge")

                checked: kcm.kwinSettings.electricBorderTiling
                onCheckedChanged: kcm.kwinSettings.electricBorderTiling = checked

                KCM.SettingStateBinding {
                    configObject: kcm.kwinSettings
                    settingName: "ElectricBorderTiling"
                }
            }
        }

        Kirigami.FormEntry {
            contentItem: QQC2.SpinBox {
                readonly property string label: i18nd("kcmkwm", "Quarter quick tiling area size:")
                Kirigami.FormData.label: label
                Accessible.name: label

                from: 0
                to: 50

                textFromValue: (value, locale) => {
                    return value === 0 ? i18nd("kcmkwm", "None") : i18ndc("kcmkwm", "percent value", "%1%", value)
                }

                valueFromText: (text, locale) => {
                    return Number.fromLocaleString(locale, text.replace(i18ndc("kcmkwm", "percent symbol", "%"), ""))
                }

                value: Math.round(kcm.kwinSettings.electricBorderCornerRatio * 100)
                onValueModified: kcm.kwinSettings.electricBorderCornerRatio = value / 100

                KCM.SettingStateBinding {
                    configObject: kcm.kwinSettings
                    settingName: "ElectricBorderCornerRatio"
                    extraEnabledConditions: kcm.kwinSettings.electricBorderTiling
                }
            }
        }
    }

    Kirigami.FormGroup {
        title: i18ndc("kcmkwm", "@title:group", "Custom tiling")
        Kirigami.FormEntry {
            subtitle: xi18nc("@info", "Hold <shortcut>Shift</shortcut> while moving a window to trigger the custom tiling mode.")
            contentItem: QQC2.CheckBox {
                Kirigami.FormData.label: i18nd("kcmkwm", "&Split tiles:")
                text: i18nd("kcmkwm", "While moving a window")

                checked: kcm.kwinSettings.interactiveTileSplitting
                onCheckedChanged: kcm.kwinSettings.interactiveTileSplitting = checked

                KCM.SettingStateBinding {
                    configObject: kcm.kwinSettings
                    settingName: "InteractiveTileSplitting"
                }
            }
        }
    }
}
