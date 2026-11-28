// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Makine Çeviri

import QtQuick
import MakineLauncher 1.0
import "../../components"
pragma ComponentBehavior: Bound

/**
 * ColorSwatches — a row of colour dots and an "Özel" field for any #RRGGBB.
 * The current colour is ringed; one not among the dots shows in the field.
 */
Row {
    id: swatches

    // [{ value: "#RRGGBB", name }]
    property var model: []
    property string currentValue: ""
    signal picked(string value)

    readonly property string _current: String(currentValue).toLowerCase()
    readonly property bool _custom: {
        for (let i = 0; i < model.length; ++i)
            if (String(model[i].value).toLowerCase() === _current) return false
        return _current !== ""
    }

    spacing: 6

    Repeater {
        model: swatches.model

        Rectangle {
            id: dot
            required property var modelData
            readonly property bool selected: String(modelData.value).toLowerCase() === swatches._current
            anchors.verticalCenter: parent.verticalCenter
            width: 22
            height: 22
            radius: 11
            color: modelData.value
            border.width: selected ? 2 : 1
            border.color: selected ? Theme.primary : Theme.separatorStrong

            Rectangle {   // the ring's gap, so a dark swatch still shows it is picked
                visible: dot.selected
                anchors.fill: parent
                anchors.margins: 2
                radius: width / 2
                color: "transparent"
                border.width: 1
                border.color: Theme.bgPrimary
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: swatches.picked(dot.modelData.value)
            }
            StyledToolTip {
                visible: hover.hovered
                text: dot.modelData.name
            }
            HoverHandler { id: hover }
            Accessible.role: Accessible.Button
            Accessible.name: dot.modelData.name
        }
    }

    // Any colour: #RRGGBB, applied on Enter or when the field is left
    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        width: 92
        height: 26
        radius: 13
        color: Theme.fillTertiary
        border.width: swatches._custom ? 2 : 1
        border.color: swatches._custom ? Theme.primary : Theme.separator

        Rectangle {
            id: chip
            x: 5
            anchors.verticalCenter: parent.verticalCenter
            width: 16
            height: 16
            radius: 8
            color: /^#[0-9a-fA-F]{6}$/.test(hex.text) ? hex.text : "transparent"
            border.width: 1
            border.color: Theme.separatorStrong
        }
        TextInput {
            id: hex
            anchors.left: chip.right
            anchors.leftMargin: 6
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            text: swatches._custom ? swatches.currentValue : ""
            maximumLength: 7
            font.family: Dimensions.fontText
            font.pixelSize: Dimensions.fontBody
            color: Theme.textPrimary
            selectByMouse: true
            validator: RegularExpressionValidator { regularExpression: /#?[0-9a-fA-F]{0,6}/ }
            function apply() {
                const v = (text.startsWith("#") ? text : "#" + text).toLowerCase()
                if (/^#[0-9a-f]{6}$/.test(v) && v !== swatches._current) swatches.picked(v)
            }
            onAccepted: apply()
            onEditingFinished: apply()

            Text {
                visible: hex.text === "" && !hex.activeFocus
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("Özel")
                font: hex.font
                color: Theme.textMuted
            }
        }
    }
}
