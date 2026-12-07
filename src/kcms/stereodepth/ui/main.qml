/*
    SPDX-FileCopyrightText: 2026 Daniel Campos Ramos <Capitain_Jack@yahoo.com>

    SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import org.kde.kcmutils as KCM
import org.kde.kwin.kwinstereodepthsettings

KCM.SimpleKCM {
    id: root

    implicitWidth: Kirigami.Units.gridUnit * 40
    implicitHeight: Kirigami.Units.gridUnit * 24

    Kirigami.FormLayout {
        QQC2.Label {
            Kirigami.FormData.isSection: true
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            text: i18n("How far the desktop's windows and menus reach behind and in front of the screen on a display in one of its 3D modes. The values are the distance between what the two eyes see, in pixels on a screen 1920 pixels wide, and grow and shrink with the screen. Zero switches that side off.")
        }

        RowLayout {
            Kirigami.FormData.label: i18nc("@label:slider", "Background depth:")
            QQC2.Slider {
                id: sunkSlider
                from: 0
                to: 30
                stepSize: 1
                snapMode: QQC2.Slider.SnapAlways
                value: kcm.settings.sunkLimit
                onMoved: kcm.settings.sunkLimit = value
                KCM.SettingStateBinding {
                    configObject: kcm.settings
                    settingName: "SunkLimit"
                }
            }
            QQC2.Label {
                Layout.minimumWidth: Kirigami.Units.gridUnit * 4
                text: sunkSlider.value === 0 ? i18nc("@label no depth", "Off") : i18ncp("@label pixels", "%1 pixel", "%1 pixels", sunkSlider.value)
            }
        }
        QQC2.Label {
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            font: Kirigami.Theme.smallFont
            text: i18n("Inactive windows and the wallpaper sink behind the screen by up to this much. More depth: the background drifts further apart.")
        }
        QQC2.Label {
            // what the wallpaper loses on each screen in a 3D mode, in KWin's own numbers; the
            // screens are named when there are several
            readonly property var lost: kcm.wallpaperCuts.filter(screen => screen.cut > 0)
            visible: lost.length > 0
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            font: Kirigami.Theme.smallFont
            text: lost.map(screen => kcm.wallpaperCuts.length > 1
                           ? i18ncp("@info %1 is a number of pixels, %2 how many of them at each side, %3 a screen's name",
                                    "%3: %1 pixel of the wallpaper's width will be lost to the sunk effect, %2 at each side.",
                                    "%3: %1 pixels of the wallpaper's width will be lost to the sunk effect, %2 at each side.",
                                    2 * screen.cut, screen.cut, screen.name)
                           : i18ncp("@info %1 is a number of pixels, %2 how many of them at each side",
                                    "%1 pixel of the wallpaper's width will be lost to the sunk effect, %2 at each side.",
                                    "%1 pixels of the wallpaper's width will be lost to the sunk effect, %2 at each side.",
                                    2 * screen.cut, screen.cut)).join("\n")
                  + "\n" + i18nc("@info", "Videos with pop effects are not expected to be comfortable with widgets or other things over it.")
        }

        RowLayout {
            Kirigami.FormData.label: i18nc("@label:slider", "Pop-out:")
            QQC2.Slider {
                id: poppedSlider
                from: 0
                to: 12
                stepSize: 1
                snapMode: QQC2.Slider.SnapAlways
                value: kcm.settings.poppedLimit
                onMoved: kcm.settings.poppedLimit = value
                KCM.SettingStateBinding {
                    configObject: kcm.settings
                    settingName: "PoppedLimit"
                }
            }
            QQC2.Label {
                Layout.minimumWidth: Kirigami.Units.gridUnit * 4
                text: poppedSlider.value === 0 ? i18nc("@label no pop-out", "Off") : i18ncp("@label pixels", "%1 pixel", "%1 pixels", poppedSlider.value)
            }
        }
        QQC2.Label {
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            font: Kirigami.Theme.smallFont
            text: i18n("Menus, dialogs and tooltips of the active window come forward by up to this much. More pop-out: things near the screen's edges and long reading get harder.")
        }

        QQC2.TextField {
            id: elementLimitField
            objectName: "elementLimitField"
            Kirigami.FormData.label: i18nc("@label:textbox", "Element limit:")
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            validator: DoubleValidator {
                bottom: 0
                notation: DoubleValidator.StandardNotation
            }
            Binding on text {
                when: !elementLimitField.activeFocus
                value: Number(kcm.settings.elementLimit).toLocaleString(Qt.locale(), "g", 12)
                restoreMode: Binding.RestoreNone
            }
            onTextEdited: {
                if (acceptableInput) {
                    kcm.settings.elementLimit = Number.fromLocaleString(Qt.locale(), text)
                }
            }
            KCM.SettingStateBinding {
                configObject: kcm.settings
                settingName: "ElementLimit"
            }
        }
        QQC2.Label {
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            font: Kirigami.Theme.smallFont
            text: i18n("Sets how far parts inside a window move in depth, for example a page over its desk or a button over its panel. Zero keeps them flat.")
        }

        RowLayout {
            Kirigami.FormData.label: i18nc("@label:slider", "Popup border:")
            QQC2.Slider {
                id: popupBorderSlider
                from: 0
                to: 60
                stepSize: 1
                snapMode: QQC2.Slider.SnapAlways
                value: kcm.settings.popupBorder
                onMoved: kcm.settings.popupBorder = value
                KCM.SettingStateBinding {
                    configObject: kcm.settings
                    settingName: "PopupBorder"
                }
            }
            QQC2.Label {
                Layout.minimumWidth: Kirigami.Units.gridUnit * 4
                text: popupBorderSlider.value === 0 ? i18nc("@label no border", "Off") : i18ncp("@label pixels", "%1 pixel", "%1 pixels", popupBorderSlider.value)
            }
        }
        QQC2.Label {
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            font: Kirigami.Theme.smallFont
            text: i18n("Menus, tooltips and notifications on a screen that shows 3D keep at least this far from the screen's edges, so a popped-out menu is never cut by the edge.")
        }

        QQC2.Label {
            Kirigami.FormData.isSection: true
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 30
            wrapMode: Text.Wrap
            text: i18n("How far the desktop's effects reach while they play, in the same pixels. Effects may be bolder than where the windows sit, so these are separate. Zero keeps an effect flat on that side.")
        }

        RowLayout {
            Kirigami.FormData.label: i18nc("@label:slider", "Effects, behind the screen:")
            QQC2.Slider {
                id: effectSunkSlider
                from: 0
                to: 120
                stepSize: 1
                snapMode: QQC2.Slider.SnapAlways
                value: kcm.settings.effectSunkLimit
                onMoved: kcm.settings.effectSunkLimit = value
                KCM.SettingStateBinding {
                    configObject: kcm.settings
                    settingName: "EffectSunkLimit"
                }
            }
            QQC2.Label {
                Layout.minimumWidth: Kirigami.Units.gridUnit * 4
                text: effectSunkSlider.value === 0 ? i18nc("@label no depth", "Off") : i18ncp("@label pixels", "%1 pixel", "%1 pixels", effectSunkSlider.value)
            }
        }

        RowLayout {
            Kirigami.FormData.label: i18nc("@label:slider", "Effects, in front of the screen:")
            QQC2.Slider {
                id: effectPoppedSlider
                from: 0
                to: 120
                stepSize: 1
                snapMode: QQC2.Slider.SnapAlways
                value: kcm.settings.effectPoppedLimit
                onMoved: kcm.settings.effectPoppedLimit = value
                KCM.SettingStateBinding {
                    configObject: kcm.settings
                    settingName: "EffectPoppedLimit"
                }
            }
            QQC2.Label {
                Layout.minimumWidth: Kirigami.Units.gridUnit * 4
                text: effectPoppedSlider.value === 0 ? i18nc("@label no pop-out", "Off") : i18ncp("@label pixels", "%1 pixel", "%1 pixels", effectPoppedSlider.value)
            }
        }
    }
}
