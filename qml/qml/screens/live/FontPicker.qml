// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (c) 2026 Makine Çeviri

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import MakineLauncher 1.0
import "../../components"
pragma ComponentBehavior: Bound

/**
 * FontPicker — every typeface the subtitle can use, each written in itself:
 * Makine's own, the ones the player added from a file (overlayfonts.h), a few
 * that read well over a game, then everything installed in Windows. Symbol and
 * icon faces are left out. "Dosyadan ekle" copies a .ttf/.otf into the launcher
 * and picks it.
 *
 * The subtitle is drawn by the launcher, so any face here works in the game;
 * Makine TV and the phone / OBS pages fall back to their own when they lack it.
 */
ColumnLayout {
    id: picker

    property string current: "Inter Display"
    signal picked(string family)

    spacing: 10

    readonly property var _own: ["Inter Display", "Inter"]
    // Windows' own faces that hold up over a moving game (all carry Turkish letters)
    readonly property var _suggested: ["Segoe UI", "Segoe UI Semibold", "Bahnschrift", "Arial", "Verdana", "Tahoma",
                                       "Trebuchet MS", "Calibri", "Georgia", "Segoe Print", "Comic Sans MS", "Impact"]
    readonly property var _symbol: /symbol|wingdings|webdings|marlett|mt extra|makine|mdl2|fluent icons|hololens|emoji|bookshelf|^@/i

    property var _added: []
    property string _error: ""
    function _reload() { _added = typeof PluginManager !== "undefined" && PluginManager ? PluginManager.overlayUserFonts() : [] }
    Component.onCompleted: _reload()

    readonly property var _rows: {
        const query = search.text.trim().toLocaleLowerCase()
        const installed = Qt.fontFamilies()
        const has = new Set(installed)
        const taken = new Set()
        const rows = []
        const add = (family, group) => {
            if (taken.has(family) || picker._symbol.test(family)) return
            if (query !== "" && family.toLocaleLowerCase().indexOf(query) < 0) return
            taken.add(family)
            rows.push({ family: family, group: group })
        }
        for (const f of picker._own) add(f, qsTr("Makine"))
        for (const f of picker._added) add(f, qsTr("Eklediğin"))
        for (const f of picker._suggested) if (has.has(f)) add(f, qsTr("Önerilen"))
        for (const f of installed) add(f, qsTr("Bilgisayarındaki"))
        return rows
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        SearchField {
            id: search
            Layout.fillWidth: true
            placeholder: qsTr("Yazı tipi ara")
        }
        AppButton {
            style: "gray"
            icon: Icons.plus
            text: qsTr("Dosyadan ekle")
            onClicked: fontDialog.open()
        }
    }

    Text {
        visible: picker._error !== ""
        Layout.fillWidth: true
        text: picker._error
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.pixelSize: Dimensions.footnote
        color: Theme.error
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 280
        radius: Dimensions.radiusLG
        color: Theme.fillQuaternary
        clip: true

        ListView {
            id: list
            anchors.fill: parent
            anchors.margins: 4
            clip: true
            model: picker._rows
            boundsBehavior: Flickable.StopAtBounds
            section.property: "group"
            section.delegate: Text {
                required property string section
                width: ListView.view ? ListView.view.width : 0
                leftPadding: 10
                topPadding: 8
                bottomPadding: 4
                text: section
                textFormat: Text.PlainText
                font.pixelSize: Dimensions.footnote
                font.weight: Font.DemiBold
                color: Theme.textMuted
            }
            delegate: Rectangle {
                id: fontRow
                required property var modelData
                readonly property bool selected: modelData.family === picker.current
                width: ListView.view ? ListView.view.width : 0
                height: 40
                radius: 8
                color: selected ? Theme.fillSecondary : rowHover.hovered ? Theme.fillTertiary : "transparent"

                Text {
                    anchors.left: parent.left
                    anchors.leftMargin: 10
                    anchors.right: tick.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    // In its own face, with the letters Turkish needs
                    text: fontRow.modelData.family + "  ·  Çığlık şöyle ağır"
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: fontRow.modelData.family
                    font.pixelSize: 17
                    color: Theme.textPrimary
                }
                Icon {
                    id: tick
                    visible: fontRow.selected
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: Icons.check
                    size: 16
                    color: Theme.primary
                }
                HoverHandler { id: rowHover }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: picker.picked(fontRow.modelData.family)
                }
                Accessible.role: Accessible.Button
                Accessible.name: fontRow.modelData.family
            }
            ScrollBar.vertical: StyledScrollBar {}
        }

        Text {
            visible: picker._rows.length === 0
            anchors.centerIn: parent
            text: qsTr("Bu adla bir yazı tipi yok.")
            textFormat: Text.PlainText
            font.pixelSize: Dimensions.footnote
            color: Theme.textMuted
        }
    }

    FileDialog {
        id: fontDialog
        title: qsTr("Yazı tipi dosyası seç")
        nameFilters: [qsTr("Yazı tipi (*.ttf *.otf *.ttc)")]
        onAccepted: {
            const r = PluginManager.importOverlayFont(selectedFile)
            picker._error = r.error || ""
            if (r.family) {
                picker._reload()
                picker.picked(r.family)
            }
        }
    }
}
