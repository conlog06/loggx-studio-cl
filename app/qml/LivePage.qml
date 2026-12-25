import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import LoggX
import LoggXStyle

// Live-Modus: Szenen, Quellen, Mischpult, Streaming (wie OBS)
Item {
    id: root
    property bool active: false
    signal editRequested(url file)
    onActiveChanged: live.active = active
    Component.onCompleted: if (active) live.active = true

    readonly property var fmt: live.settings
    readonly property bool outputOn: live.streaming || live.recording || live.replay
    function time(s) {
        s = Math.floor(s || 0)
        const p = function (n) { return (n < 10 ? "0" : "") + n }
        return Math.floor(s / 3600) + ":" + p(Math.floor(s / 60) % 60) + ":" + p(s % 60)
    }
    readonly property var icons: ({ screen: "film", window: "layers", camera: "record", image: "image", video: "play", text: "text", color: "palette", chat: "keyboard" })

    // Tasten 1–9 Szenen
    Repeater {
        model: 9
        Item {
            required property int index
            Shortcut { sequence: String(index + 1); enabled: root.active; onActivated: live.selectScene(index) }
        }
    }
    Shortcut { sequences: ["Delete", "Backspace"]; enabled: root.active && live.selected !== ""; onActivated: live.removeSource(live.selected) }
    Shortcut { sequence: "Return"; enabled: root.active && live.studioMode; onActivated: live.takeToProgram() }

    DropArea {
        anchors.fill: parent
        enabled: root.active
        onDropped: function (d) { if (d.hasUrls) live.addFiles(d.urls) }
    }

    component Monitor: Item {
        id: mon
        property bool edit: true       // Quellen anfassen
        property bool preview: false
        property string label
        property color labelColor: Theme.dim
        readonly property real ratio: (root.fmt.width || 16) / (root.fmt.height || 9)
        Rectangle {
            id: frame
            anchors.centerIn: parent
            width: Math.min(mon.width, (mon.height - 22) * mon.ratio)
            height: width / mon.ratio
            color: "black"
            border.color: mon.labelColor
            border.width: mon.label !== "" ? 1 : 0
            LivePreview { anchors.fill: parent; studio: live; preview: mon.preview }
            Label { anchors.left: parent.left; anchors.bottom: parent.top; anchors.bottomMargin: 3; text: mon.label; color: mon.labelColor; font.pixelSize: 11; font.bold: true }
            Label {
                anchors.centerIn: parent
                visible: mon.edit && live.sources.length === 0
                horizontalAlignment: Text.AlignHCenter
                color: Theme.dim
                text: qsTr("Diese Szene ist leer.\nFüge unten eine Quelle hinzu oder zieh Bilder und Videos hierher.")
            }
            MouseArea {
                id: grab
                anchors.fill: parent
                enabled: mon.edit
                property string id
                property real sx; property real sy; property var start
                onPressed: function (m) {
                    const hit = live.sourceAt(m.x / width, m.y / height)
                    live.selected = hit
                    id = hit
                    if (hit === "") return
                    sx = m.x; sy = m.y
                    start = live.source
                }
                onPositionChanged: function (m) {
                    if (id === "" || !pressed) return
                    let x = start.x + (m.x - sx) / width, y = start.y + (m.y - sy) / height
                    const snap = 0.012   // Ränder und Mitte rasten ein (Alt = frei)
                    if (!(m.modifiers & Qt.AltModifier)) {
                        for (const e of [0, 1 - start.w, 0.5 - start.w / 2]) if (Math.abs(x - e) < snap) x = e
                        for (const e of [0, 1 - start.h, 0.5 - start.h / 2]) if (Math.abs(y - e) < snap) y = e
                    }
                    live.changeSource(id, { x: x, y: y })
                }
                onReleased: id = ""
            }
            // Auswahl mit Griffen
            Rectangle {
                id: sel
                readonly property var s: live.source
                visible: mon.edit && live.selected !== "" && s.w !== undefined && s.locked !== true
                x: (s.x || 0) * frame.width
                y: (s.y || 0) * frame.height
                width: (s.w || 0) * frame.width
                height: (s.h || 0) * frame.height
                color: "transparent"
                border.color: Theme.danger
                border.width: 2
                Repeater {
                    model: [[0, 0], [1, 0], [0, 1], [1, 1], [0.5, 0], [0.5, 1], [0, 0.5], [1, 0.5]]
                    Rectangle {
                        id: handle
                        required property var modelData
                        x: modelData[0] * sel.width - 5
                        y: modelData[1] * sel.height - 5
                        width: 10; height: 10
                        color: Theme.danger
                        MouseArea {
                            anchors.fill: parent
                            anchors.margins: -4
                            cursorShape: handle.modelData[0] === 0.5 ? Qt.SizeVerCursor : handle.modelData[1] === 0.5 ? Qt.SizeHorCursor : handle.modelData[0] === handle.modelData[1] ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor
                            property var start
                            property point from
                            onPressed: function (m) { start = live.source; from = mapToItem(frame, m.x, m.y) }
                            onPositionChanged: function (m) {
                                const p = mapToItem(frame, m.x, m.y)
                                const dx = (p.x - from.x) / frame.width, dy = (p.y - from.y) / frame.height
                                const hx = handle.modelData[0], hy = handle.modelData[1]
                                let w = Math.max(0.03, start.w + (hx === 1 ? dx : hx === 0 ? -dx : 0))
                                let h = Math.max(0.03, start.h + (hy === 1 ? dy : hy === 0 ? -dy : 0))
                                if (hx !== 0.5 && hy !== 0.5 && !(m.modifiers & Qt.ShiftModifier)) h = w * start.h / start.w   // Ecke: Seitenverhältnis bleibt
                                live.changeSource(live.selected, { x: hx === 0 ? start.x + start.w - w : start.x, y: hy === 0 ? start.y + start.h - h : start.y, w: w, h: h })
                            }
                        }
                    }
                }
            }
        }
    }

    component Panel: Rectangle {
        property string title
        default property alias content: inner.data
        property alias actions: acts.data
        color: Theme.panel
        border.color: Theme.border
        radius: Theme.radius
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 8
            spacing: 6
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 24
                spacing: 0
                Label { text: parent.parent.parent.title; font.pixelSize: 11; font.bold: true; font.capitalization: Font.AllUppercase; color: Theme.dim }
                Item { Layout.fillWidth: true }
                Row { id: acts }
            }
            Item { id: inner; Layout.fillWidth: true; Layout.fillHeight: true }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 8

        // -------------------------------------------- Bild, Eigenschaften, Chat
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            Monitor {
                Layout.fillWidth: true
                Layout.fillHeight: true
                preview: live.studioMode && live.currentScene !== live.programScene
                label: live.studioMode ? qsTr("VORSCHAU") : ""
                labelColor: live.studioMode ? Theme.ok : Theme.dim
            }
            ColumnLayout {
                visible: live.studioMode
                Layout.fillWidth: false
                Layout.alignment: Qt.AlignVCenter
                Button { Layout.preferredWidth: 104; text: qsTr("Auf Sendung"); highlighted: true; enabled: live.currentScene !== live.programScene; onClicked: live.takeToProgram() }
                Label { Layout.alignment: Qt.AlignHCenter; text: qsTr("Eingabetaste"); color: Theme.faint; font.pixelSize: Theme.smallFont }
            }
            Monitor {
                visible: live.studioMode
                Layout.fillWidth: true
                Layout.fillHeight: true
                edit: false
                label: qsTr("AUF SENDUNG")
                labelColor: Theme.danger
            }
            Panel {
                Layout.preferredWidth: 280
                Layout.fillHeight: true
                title: props.visible ? qsTr("Eigenschaften") : qsTr("Chat")
                actions: IconButton { visible: props.visible; iconName: "close"; tip: qsTr("Auswahl aufheben"); onClicked: live.selected = "" }
                ScrollView {
                    id: props
                    anchors.fill: parent
                    visible: live.selected !== ""
                    contentWidth: availableWidth
                    clip: true
                    readonly property var s: live.source
                    function set(k, v) { const o = {}; o[k] = v; live.changeSource(live.selected, o) }
                    ColumnLayout {
                        width: props.availableWidth
                        spacing: 8
                        TextField { Layout.fillWidth: true; text: props.s.name || ""; onEditingFinished: props.set("name", text) }
                        TextArea {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 70
                            visible: props.s.type === "text"
                            wrapMode: TextEdit.Wrap
                            text: props.s.text || ""
                            onTextChanged: if (activeFocus && text !== props.s.text) props.set("text", text)
                        }
                        Label { visible: props.s.type === "text"; Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; font.pixelSize: Theme.smallFont
                                text: qsTr("Platzhalter: {uhr} {datum} {live} {song} und {bis 20:15} als Countdown") }
                        ComboBox {
                            id: devBox
                            Layout.fillWidth: true
                            visible: ["screen", "window", "camera"].indexOf(props.s.type) >= 0
                            textRole: "name"
                            property var list: visible ? live.devices(props.s.type) : []
                            model: list
                            currentIndex: { for (let i = 0; i < list.length; ++i) if (list[i].id === props.s.device) return i; return -1 }
                            displayText: currentIndex >= 0 ? currentText : (props.s.device || "")
                            onActivated: function (i) { props.set("device", list[i].id) }
                        }
                        GridLayout {
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: 8
                            rowSpacing: 6
                            readonly property bool picture: ["text", "chat", "color"].indexOf(props.s.type) < 0
                            readonly property bool writing: props.s.type === "text" || props.s.type === "chat"
                            id: grid
                            Label { visible: grid.picture; text: qsTr("Einpassen") }
                            ComboBox { visible: grid.picture; Layout.fillWidth: true; model: [qsTr("Ganz zeigen"), qsTr("Rahmen füllen"), qsTr("Strecken")]; currentIndex: props.s.fit || 0; onActivated: function (i) { props.set("fit", i) } }
                            Label { text: qsTr("Deckkraft") }
                            Slider { Layout.fillWidth: true; value: props.s.opacity === undefined ? 1 : props.s.opacity; onMoved: props.set("opacity", value) }
                            Label { visible: !grid.writing; text: qsTr("Ecken rund") }
                            Slider { visible: !grid.writing; Layout.fillWidth: true; value: props.s.round || 0; onMoved: props.set("round", value) }
                            Label { visible: grid.writing; text: qsTr("Schriftgröße") }
                            Slider { visible: grid.writing; Layout.fillWidth: true; from: 0.015; to: 0.2; value: props.s.fontSize || 0.06; onMoved: props.set("fontSize", value) }
                            Label { visible: props.s.type === "text"; text: qsTr("Ausrichtung") }
                            ComboBox { visible: props.s.type === "text"; Layout.fillWidth: true; model: [qsTr("Links"), qsTr("Mitte"), qsTr("Rechts")]; currentIndex: props.s.align || 0; onActivated: function (i) { props.set("align", i) } }
                            Label { visible: !grid.picture; text: qsTr("Farbe") }
                            Rectangle { visible: !grid.picture; Layout.preferredWidth: 48; Layout.preferredHeight: 22; radius: 4; color: props.s.color || "white"; border.color: Theme.borderStrong
                                        MouseArea { anchors.fill: parent; onClicked: { colorDialog.what = "color"; colorDialog.selectedColor = props.s.color; colorDialog.open() } } }
                            Label { visible: grid.writing; text: qsTr("Kasten dahinter") }
                            CheckBox { visible: grid.writing; checked: (props.s.background || "#00").substr(1, 2) !== "00"; onToggled: props.set("background", checked ? "#b0101218" : "#00000000") }
                            Label { visible: props.s.type === "camera" || props.s.type === "screen"; text: qsTr("Spiegeln") }
                            CheckBox { visible: props.s.type === "camera" || props.s.type === "screen"; checked: props.s.mirror === true; onToggled: props.set("mirror", checked) }
                            Label { visible: props.s.type === "video"; text: qsTr("Wiederholen") }
                            CheckBox { visible: props.s.type === "video"; checked: props.s.loop === true; onToggled: props.set("loop", checked) }
                            Label { visible: grid.picture; text: qsTr("Greenscreen") }
                            RowLayout {
                                visible: grid.picture
                                CheckBox { checked: props.s.chroma === true; onToggled: props.set("chroma", checked) }
                                Rectangle { visible: props.s.chroma === true; Layout.preferredWidth: 32; Layout.preferredHeight: 20; radius: 4; color: props.s.key || "green"; border.color: Theme.borderStrong
                                            MouseArea { anchors.fill: parent; onClicked: { colorDialog.what = "key"; colorDialog.selectedColor = props.s.key; colorDialog.open() } } }
                                Slider { visible: props.s.chroma === true; Layout.fillWidth: true; from: 0.05; to: 0.9; value: props.s.chromaRange || 0.35; onMoved: props.set("chromaRange", value) }
                            }
                            Label { visible: grid.picture; text: qsTr("Beschneiden"); Layout.alignment: Qt.AlignTop }
                            GridLayout {
                                visible: grid.picture
                                Layout.fillWidth: true
                                columns: 2
                                Slider { Layout.fillWidth: true; to: 0.9; value: props.s.cropL || 0; onMoved: props.set("cropL", value); ToolTip.visible: hovered; ToolTip.text: qsTr("Links") }
                                Slider { Layout.fillWidth: true; to: 0.9; value: props.s.cropR || 0; onMoved: props.set("cropR", value); ToolTip.visible: hovered; ToolTip.text: qsTr("Rechts") }
                                Slider { Layout.fillWidth: true; to: 0.9; value: props.s.cropT || 0; onMoved: props.set("cropT", value); ToolTip.visible: hovered; ToolTip.text: qsTr("Oben") }
                                Slider { Layout.fillWidth: true; to: 0.9; value: props.s.cropB || 0; onMoved: props.set("cropB", value); ToolTip.visible: hovered; ToolTip.text: qsTr("Unten") }
                            }
                        }
                        Label { text: qsTr("Lage"); color: Theme.dim }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 4
                            Repeater {
                                model: [[0, qsTr("Vollbild")], [1, "↖"], [2, "↗"], [3, "↙"], [4, "↘"], [5, qsTr("Mitte")]]
                                Button { required property var modelData; text: modelData[1]; onClicked: live.placeSource(live.selected, modelData[0]) }
                            }
                        }
                    }
                }
                ColumnLayout {
                    anchors.fill: parent
                    visible: !props.visible
                    RowLayout {
                        TextField { id: chatField; Layout.fillWidth: true; placeholderText: qsTr("Twitch-Kanal"); text: root.fmt.chatChannel || ""; onAccepted: live.joinChat(text) }
                        Button { text: (root.fmt.chatChannel || "") !== "" && chatField.text === root.fmt.chatChannel ? qsTr("Trennen") : qsTr("Mitlesen")
                                 onClicked: live.joinChat((root.fmt.chatChannel || "") !== "" && chatField.text === root.fmt.chatChannel ? "" : chatField.text) }
                    }
                    ListView {
                        id: chatList
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 4
                        model: live.chat
                        onCountChanged: positionViewAtEnd()
                        delegate: Text {
                            required property var modelData
                            width: chatList.width
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                            color: Theme.text
                            font.pixelSize: 12
                            text: modelData.name + ": " + modelData.text
                        }
                        Label {
                            anchors.centerIn: parent
                            width: parent.width - 20
                            visible: chatList.count === 0
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            color: Theme.faint
                            text: (root.fmt.chatChannel || "") === "" ? qsTr("Twitch-Chat mitlesen, ohne Anmeldung. Als Quelle „Chat“ kommt er auch ins Bild.")
                                                                      : live.chatConnected ? qsTr("Verbunden – noch keine Nachrichten") : qsTr("Verbinde …")
                        }
                    }
                }
            }
        }

        // -------------------------------------------- Szenen, Quellen, Ton, Ausgabe
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 236
            Layout.maximumHeight: 236
            spacing: 8
            Panel {
                Layout.preferredWidth: 190
                Layout.fillHeight: true
                title: qsTr("Szenen")
                actions: [
                    IconButton { iconName: "sparkles"; tip: qsTr("Fertige Szenen anlegen (Start, Spiel, Webcam, Pause, Ende)"); onClicked: presetDialog.open() },
                    IconButton { iconName: "plus"; tip: qsTr("Neue Szene"); onClicked: live.addScene() }
                ]
                ListView {
                    id: sceneList
                    anchors.fill: parent
                    clip: true
                    model: live.scenes
                    spacing: 2
                    delegate: Rectangle {
                        required property var modelData
                        required property int index
                        width: sceneList.width
                        height: 30
                        radius: 5
                        color: modelData.current ? Theme.alpha(Theme.accent, 0.25) : sceneMouse.containsMouse ? Theme.hover : "transparent"
                        Rectangle { x: 6; anchors.verticalCenter: parent.verticalCenter; width: 7; height: 7; radius: 4; color: modelData.onAir ? Theme.danger : "transparent" }
                        Label { x: 20; width: parent.width - 46; anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideRight; text: modelData.name }
                        Label { anchors.right: parent.right; anchors.rightMargin: 8; anchors.verticalCenter: parent.verticalCenter; text: index < 9 ? index + 1 : ""; color: Theme.faint; font.pixelSize: 11 }
                        MouseArea {
                            id: sceneMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            onClicked: function (m) {
                                if (m.button === Qt.RightButton) { sceneMenu.scene = modelData; sceneMenu.popup() } else live.currentScene = modelData.id
                            }
                            onDoubleClicked: { renameDialog.scene = modelData; renameDialog.open() }
                        }
                    }
                }
            }
            Panel {
                Layout.preferredWidth: 250
                Layout.fillHeight: true
                title: qsTr("Quellen")
                actions: IconButton { iconName: "plus"; tip: qsTr("Quelle hinzufügen"); onClicked: addMenu.popup() }
                ListView {
                    id: sourceList
                    anchors.fill: parent
                    clip: true
                    model: live.sources
                    spacing: 2
                    delegate: Rectangle {
                        id: srcRow
                        required property var modelData
                        width: sourceList.width
                        height: modelData.error ? 42 : 30
                        radius: 5
                        color: live.selected === modelData.id ? Theme.alpha(Theme.accent, 0.25) : srcMouse.containsMouse ? Theme.hover : "transparent"
                        MouseArea { id: srcMouse; anchors.fill: parent; hoverEnabled: true; onClicked: live.selected = srcRow.modelData.id }
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 6
                            spacing: 2
                            Icon { Layout.preferredWidth: 14; Layout.preferredHeight: 14; name: root.icons[srcRow.modelData.type] || "file"; color: srcRow.modelData.visible ? Theme.text : Theme.faint }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.leftMargin: 4
                                spacing: 0
                                Label { Layout.fillWidth: true; elide: Text.ElideRight; text: srcRow.modelData.name; color: srcRow.modelData.visible ? Theme.text : Theme.faint }
                                Label { Layout.fillWidth: true; visible: !!srcRow.modelData.error; elide: Text.ElideRight; text: srcRow.modelData.error || ""; color: Theme.warn; font.pixelSize: 10 }
                            }
                            ToolButton { text: "▲"; font.pixelSize: 9; implicitWidth: 20; visible: srcMouse.containsMouse || hovered || live.selected === srcRow.modelData.id; onClicked: live.moveSource(srcRow.modelData.id, 1) }
                            ToolButton { text: "▼"; font.pixelSize: 9; implicitWidth: 20; visible: srcMouse.containsMouse || hovered || live.selected === srcRow.modelData.id; onClicked: live.moveSource(srcRow.modelData.id, -1) }
                            CheckBox { checked: srcRow.modelData.visible; onToggled: live.changeSource(srcRow.modelData.id, { visible: checked }); ToolTip.visible: hovered; ToolTip.text: qsTr("Sichtbar") }
                            IconButton { iconName: "trash"; implicitWidth: 24; tip: qsTr("Entfernen"); onClicked: live.removeSource(srcRow.modelData.id) }
                        }
                    }
                }
            }
            Panel {
                Layout.fillWidth: true
                Layout.fillHeight: true
                title: qsTr("Ton")
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 4
                    Repeater {
                        model: live.audio.length
                        RowLayout {
                            id: ch
                            required property int index
                            readonly property var a: live.audio[index]
                            Layout.fillWidth: true
                            spacing: 6
                            Label { Layout.preferredWidth: 92; text: ch.a.name; elide: Text.ElideRight }
                            Button { Layout.preferredWidth: 30; text: "M"; highlighted: ch.a.mute; onClicked: live.setAudio(ch.index, { mute: !ch.a.mute }); ToolTip.visible: hovered; ToolTip.text: qsTr("Stumm") }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                Slider { Layout.fillWidth: true; Layout.preferredHeight: 18; from: -60; to: 12; value: ch.a.db; onMoved: live.setAudio(ch.index, { db: value }) }
                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 5
                                    radius: 2
                                    color: Theme.bg
                                    Rectangle {
                                        readonly property real db: 20 * Math.log(Math.max(1e-4, live.levels[ch.index] || 0)) / Math.LN10
                                        height: parent.height
                                        radius: 2
                                        width: parent.width * Math.max(0, Math.min(1, (db + 60) / 60))
                                        color: db > -3 ? Theme.danger : db > -12 ? Theme.warn : Theme.ok
                                    }
                                }
                            }
                            Label { Layout.preferredWidth: 48; horizontalAlignment: Text.AlignRight; text: ch.a.db <= -60 ? "−∞" : ch.a.db.toFixed(1) + " dB"; color: Theme.dim; font.pixelSize: 11 }
                            IconButton { iconName: "settings"; tip: qsTr("Gerät, Rauschsperre, Verzögerung"); onClicked: { audioDialog.channel = ch.index; audioDialog.open() } }
                        }
                    }
                    Item { Layout.fillHeight: true }
                }
            }
            Panel {
                Layout.preferredWidth: 290
                Layout.fillHeight: true
                title: qsTr("Ausgabe")
                actions: [
                    IconButton { iconName: "settings"; tip: qsTr("Bild, Bitrate, Übergang, Tasten"); onClicked: formatDialog.open() }
                ]
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 6
                    RowLayout {
                        Layout.fillWidth: true
                        Button {
                            Layout.fillWidth: true
                            highlighted: !live.streaming
                            text: live.streaming ? qsTr("Stream beenden · %1").arg(root.time(live.stats.live)) : qsTr("Live gehen")
                            icon.name: live.streaming ? "stop" : "record"
                            onClicked: live.streaming ? stopDialog.open() : live.targets.length === 0 ? targetDialog.show(-1) : live.startStreaming()
                        }
                        Button { text: qsTr("Ziele"); onClicked: targetsDialog.open() }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Button {
                            Layout.fillWidth: true
                            text: live.recording ? qsTr("Stopp · %1").arg(root.time(live.stats.record)) : qsTr("Aufnehmen")
                            icon.name: live.recording ? "stop" : "record"
                            onClicked: live.recording ? live.stopRecording() : live.startRecording()
                        }
                        Button { text: qsTr("Replay"); highlighted: live.replay; onClicked: live.setReplay(!live.replay); ToolTip.visible: hovered; ToolTip.text: qsTr("Hält die letzten %1 Sekunden bereit").arg(root.fmt.replaySeconds) }
                        Button { text: qsTr("Sichern"); visible: live.replay; onClicked: live.saveReplay() }
                    }
                    CheckBox { text: qsTr("Studio-Modus"); ToolTip.visible: hovered; ToolTip.text: qsTr("Szene erst in der Vorschau vorbereiten, dann auf Sendung geben"); checked: live.studioMode; onToggled: live.studioMode = checked }
                    Repeater {
                        model: live.streaming ? live.targets : []
                        Label {
                            required property var modelData
                            visible: modelData.enabled
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font.pixelSize: 11
                            color: modelData.phase === "live" ? Theme.ok : modelData.phase === "failed" ? Theme.danger : Theme.warn
                            text: modelData.name + ": " + (modelData.phase === "live" ? qsTr("live, %1 kbit/s").arg(modelData.kbps) : modelData.phase === "connecting" ? qsTr("verbindet …")
                                  : modelData.phase === "reconnecting" ? qsTr("verbindet neu – %1").arg(modelData.error) : modelData.error)
                        }
                    }
                    Item { Layout.fillHeight: true }
                    Button { Layout.fillWidth: true; visible: live.lastFile.toString() !== "" && !live.recording; text: qsTr("Letzte Aufnahme im Schnitt öffnen"); icon.name: "scissors"; onClicked: root.editRequested(live.lastFile) }
                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        color: (live.stats.skipped || 0) + (live.stats.lagged || 0) + (live.stats.dropped || 0) > 30 ? Theme.warn : Theme.faint
                        font.pixelSize: 10
                        text: qsTr("%1 fps · %2 ms/Bild · verloren: %3 Rechner, %4 Netz%5").arg(Math.round(live.stats.fps || 0)).arg((live.stats.renderMs || 0).toFixed(1))
                              .arg((live.stats.skipped || 0) + (live.stats.lagged || 0)).arg(live.stats.dropped || 0).arg(live.stats.encoder ? " · " + live.stats.encoder : "")
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------ Menüs und Dialoge
    Menu {
        id: addMenu
        MenuItem { text: qsTr("Bildschirm"); onTriggered: deviceDialog.show("screen") }
        MenuItem { text: qsTr("Fenster oder Spiel"); onTriggered: deviceDialog.show("window") }
        MenuItem { text: qsTr("Webcam"); onTriggered: deviceDialog.show("camera") }
        MenuItem { text: qsTr("Bild oder Video …"); onTriggered: fileDialog.open() }
        MenuItem { text: qsTr("Text"); onTriggered: live.addSource({ type: "text" }) }
        MenuItem { text: qsTr("Farbfläche"); onTriggered: live.addSource({ type: "color" }) }
        MenuItem { text: qsTr("Twitch-Chat"); onTriggered: live.addSource({ type: "chat" }) }
    }
    Menu {
        id: sceneMenu
        property var scene: ({})
        MenuItem { text: qsTr("Umbenennen …"); onTriggered: { renameDialog.scene = sceneMenu.scene; renameDialog.open() } }
        MenuItem { text: qsTr("Duplizieren"); onTriggered: live.duplicateScene(sceneMenu.scene.id) }
        MenuItem { text: qsTr("Nach oben"); onTriggered: live.moveScene(sceneMenu.scene.id, -1) }
        MenuItem { text: qsTr("Nach unten"); onTriggered: live.moveScene(sceneMenu.scene.id, 1) }
        MenuItem { text: qsTr("Löschen"); enabled: live.scenes.length > 1; onTriggered: live.removeScene(sceneMenu.scene.id) }
    }
    FileDialog { id: fileDialog; fileMode: FileDialog.OpenFiles; nameFilters: [qsTr("Bilder und Videos (*.png *.jpg *.jpeg *.webp *.gif *.bmp *.mp4 *.mov *.mkv *.webm *.avi)"), qsTr("Alle Dateien (*)")]; onAccepted: live.addFiles(selectedFiles) }
    ColorDialog { id: colorDialog; property string what: "color"; onAccepted: { const o = {}; o[what] = selectedColor.toString(); live.changeSource(live.selected, o) } }

    component Box: Dialog {
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 460
    }
    Box {
        id: renameDialog
        property var scene: ({})
        title: qsTr("Szene umbenennen")
        onAboutToShow: { sceneName.text = scene.name || ""; sceneName.selectAll(); sceneName.forceActiveFocus() }
        onAccepted: live.renameScene(scene.id, sceneName.text)
        standardButtons: Dialog.Ok | Dialog.Cancel
        contentItem: TextField { id: sceneName; onAccepted: renameDialog.accept() }
    }
    Box {
        id: deviceDialog
        property string kind
        property var list: []
        title: kind === "screen" ? qsTr("Bildschirm wählen") : kind === "window" ? qsTr("Fenster wählen") : qsTr("Webcam wählen")
        function show(k) { kind = k; list = live.devices(k); if (list.length === 1 && k !== "window") live.addSource({ type: k, device: list[0].id, fit: k === "camera" ? 1 : 0 }); else open() }
        footer: DialogButtonBox { Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } }
        contentItem: ColumnLayout {
            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(320, Math.max(40, count * 32))
                clip: true
                model: deviceDialog.list
                delegate: ItemDelegate { required property var modelData; width: ListView.view.width; text: modelData.name; onClicked: { live.addSource({ type: deviceDialog.kind, device: modelData.id, fit: deviceDialog.kind === "camera" ? 1 : 0 }); deviceDialog.close() } }
            }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; visible: deviceDialog.list.length === 0; text: qsTr("Nichts gefunden. Webcam angeschlossen? Unter Linux braucht die Bildschirmaufnahme eine neuere Qt-Version.") }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; font.pixelSize: Theme.smallFont; visible: deviceDialog.kind === "window"; text: qsTr("Bleibt ein Spiel schwarz, stell es auf „Randloses Fenster“ oder nimm den ganzen Bildschirm.") }
        }
    }
    Box {
        id: presetDialog
        title: qsTr("Fertige Szenen")
        onAboutToShow: { presetScreen.model = [qsTr("Kein Bildschirm")].concat(live.devices("screen").map(function (d) { return d.name })); presetCam.model = [qsTr("Keine Webcam")].concat(live.devices("camera").map(function (d) { return d.name }))
                         presetScreen.currentIndex = Math.min(1, presetScreen.count - 1); presetCam.currentIndex = Math.min(1, presetCam.count - 1) }
        footer: DialogButtonBox { Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } Button { text: qsTr("Anlegen"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        onAccepted: live.setupGaming(presetScreen.currentIndex - 1, presetCam.currentIndex - 1)
        contentItem: ColumnLayout {
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: qsTr("Legt an: „Gleich geht's los“, Spiel mit Webcam in der Ecke, Nur Webcam, Pause und Ende. Alles lässt sich danach ändern.") }
            ComboBox { id: presetScreen; Layout.fillWidth: true }
            ComboBox { id: presetCam; Layout.fillWidth: true }
        }
    }
    Box {
        id: audioDialog
        property int channel: 0
        readonly property var a: live.audio[channel]
        property var list: []
        title: a.name
        onAboutToShow: list = live.audioInputs()
        footer: DialogButtonBox { Button { text: qsTr("Fertig"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        contentItem: ColumnLayout {
            spacing: 10
            ComboBox {
                id: inBox
                Layout.fillWidth: true
                visible: audioDialog.a.hasDevice
                readonly property bool desk: audioDialog.channel === 1
                readonly property var ids: ["", "-"].concat(audioDialog.list.map(function (d) { return d.id }))
                model: [desk ? (live.desktopAudioBuiltIn() ? qsTr("Alles, was der PC abspielt") : qsTr("Nicht gewählt")) : qsTr("Standard-Mikrofon"), qsTr("Aus")].concat(audioDialog.list.map(function (d) { return d.name }))
                currentIndex: Math.max(0, ids.indexOf(audioDialog.a.device))
                onActivated: function (i) { live.setAudio(audioDialog.channel, { device: ids[i] }) }
            }
            Label { visible: inBox.visible && inBox.desk && !live.desktopAudioBuiltIn(); Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint
                    text: qsTr("Mac: kostenloses Programm „BlackHole“ installieren und hier auswählen. Linux: den „Monitor“ der Ausgabe wählen.") }
            Label { visible: audioDialog.channel === 2; Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint
                    text: qsTr("Der DJ-Modus direkt ins Mischpult. Unter Windows stumm lassen, wenn der Computer-Ton an ist, sonst ist er doppelt zu hören.") }
            CheckBox { text: qsTr("Rauschsperre: leise Geräusche ausblenden"); checked: audioDialog.a.gate; onToggled: live.setAudio(audioDialog.channel, { gate: checked }) }
            RowLayout {
                enabled: audioDialog.a.gate
                Label { text: qsTr("Schwelle"); Layout.preferredWidth: 90 }
                Slider { Layout.fillWidth: true; from: -70; to: -15; value: audioDialog.a.gateDb; onMoved: live.setAudio(audioDialog.channel, { gateDb: value }) }
                Label { text: Math.round(audioDialog.a.gateDb) + " dB"; Layout.preferredWidth: 50 }
            }
            RowLayout {
                Label { text: qsTr("Verzögerung"); Layout.preferredWidth: 90 }
                Slider { Layout.fillWidth: true; from: 0; to: 500; stepSize: 10; value: audioDialog.a.delay; onMoved: live.setAudio(audioDialog.channel, { delay: value }) }
                Label { text: Math.round(audioDialog.a.delay) + " ms"; Layout.preferredWidth: 50 }
            }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; font.pixelSize: Theme.smallFont; text: qsTr("Kommt der Ton früher als das Webcam-Bild, hier etwas verzögern.") }
        }
    }
    Box {
        id: targetsDialog
        width: 560
        title: qsTr("Wohin streamen?")
        footer: DialogButtonBox { Button { text: qsTr("Ziel hinzufügen"); onClicked: targetDialog.show(-1) } Button { text: qsTr("Fertig"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        contentItem: ColumnLayout {
            Repeater {
                model: live.targets
                RowLayout {
                    required property var modelData
                    required property int index
                    Layout.fillWidth: true
                    CheckBox { checked: modelData.enabled; enabled: !live.streaming; onToggled: live.setTarget(index, { enabled: checked }) }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        Label { text: modelData.name; font.bold: true }
                        Label { Layout.fillWidth: true; elide: Text.ElideRight; font.pixelSize: 11; color: modelData.error ? Theme.warn : modelData.ready ? Theme.ok : Theme.warn; text: modelData.error ? modelData.error : modelData.ready ? qsTr("bereit") : qsTr("Schlüssel oder Server fehlt") }
                    }
                    Button { text: qsTr("Bearbeiten"); enabled: !live.streaming; onClicked: targetDialog.show(index) }
                    IconButton { iconName: "trash"; tip: qsTr("Entfernen"); enabled: !live.streaming; onClicked: live.removeTarget(index) }
                }
            }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint
                    text: live.targets.length === 0 ? qsTr("Noch kein Ziel. Du kannst mehrere anlegen und auf allen zugleich live sein.")
                                                    : qsTr("Jedes Ziel braucht die volle Bitrate im Upload: Bei %1 kbit/s und zwei Zielen sind das rund %2 Mbit/s.").arg(root.fmt.videoKbps).arg((root.fmt.videoKbps * 2 / 1000 * 1.1).toFixed(0)) }
        }
    }
    Box {
        id: targetDialog
        property int index: -1
        readonly property var list: live.platforms()
        readonly property var p: list[Math.max(0, tPlatform.currentIndex)]
        title: index < 0 ? qsTr("Ziel hinzufügen") : qsTr("Ziel bearbeiten")
        width: 520
        function show(i) {
            index = i
            const t = i >= 0 ? live.targets[i] : ({ platform: "twitch", server: "", remember: false })
            let k = 0
            for (let n = 0; n < list.length; ++n) if (list[n].id === t.platform) k = n
            tPlatform.currentIndex = k
            tServer.text = t.server || list[k].server
            tKey.text = ""
            tKey.placeholderText = i >= 0 && t.hasKey ? qsTr("gespeichert – leer lassen zum Behalten") : qsTr("aus dem Dashboard der Plattform")
            tRemember.checked = t.remember === true
            open()
        }
        footer: DialogButtonBox { Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } Button { text: qsTr("Speichern"); highlighted: true; enabled: tServer.text.trim() !== ""; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        onAccepted: { live.setTarget(index, { platform: p.id, name: p.name, server: tServer.text, key: tKey.text, remember: tRemember.checked }); tKey.text = "" }
        contentItem: ColumnLayout {
            spacing: 8
            ComboBox { id: tPlatform; Layout.fillWidth: true; textRole: "name"; model: targetDialog.list; onActivated: function (i) { tServer.text = targetDialog.list[i].server } }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.dim; text: targetDialog.p.help }
            TextField { id: tServer; Layout.fillWidth: true; placeholderText: qsTr("Server, z. B. rtmps://…") }
            TextField { id: tKey; Layout.fillWidth: true; echoMode: TextInput.Password }
            CheckBox { id: tRemember; text: qsTr("Schlüssel auf diesem Rechner merken (unverschlüsselt)") }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; font.pixelSize: Theme.smallFont; text: qsTr("Gib den Schlüssel niemandem: Wer ihn hat, kann auf deinem Kanal streamen.") }
        }
    }
    Box {
        id: stopDialog
        title: qsTr("Stream beenden?")
        footer: DialogButtonBox { Button { text: qsTr("Weiter streamen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } Button { text: qsTr("Beenden"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        onAccepted: live.stopStreaming()
        contentItem: Label { text: qsTr("Du bist seit %1 live.").arg(root.time(live.stats.live)) }
    }
    Box {
        id: formatDialog
        title: qsTr("Bild und Ausgabe")
        width: 500
        readonly property var formats: [[1280, 720, 30, 3000, "720p, 30 fps"], [1280, 720, 60, 4500, "720p, 60 fps"], [1920, 1080, 30, 4500, "1080p, 30 fps"], [1920, 1080, 60, 6000, "1080p, 60 fps"],
                                        [2560, 1440, 60, 12000, qsTr("1440p, 60 fps (YouTube)")], [1080, 1920, 30, 4500, qsTr("Hochformat 1080×1920 (TikTok, Shorts)")]]
        footer: DialogButtonBox { Button { text: qsTr("Fertig"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole } }
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8
            Label { text: qsTr("Format") }
            ComboBox {
                Layout.fillWidth: true
                enabled: !root.outputOn
                model: formatDialog.formats.map(function (f) { return f[4] })
                currentIndex: { for (let i = 0; i < formatDialog.formats.length; ++i) { const f = formatDialog.formats[i]; if (f[0] === root.fmt.width && f[1] === root.fmt.height && f[2] === root.fmt.fps) return i } return -1 }
                onActivated: function (i) { const f = formatDialog.formats[i]; live.changeSettings({ width: f[0], height: f[1], fps: f[2], videoKbps: f[3] }) }
            }
            Label { text: qsTr("Bitrate") }
            RowLayout {
                enabled: !root.outputOn
                Slider { id: rate; Layout.fillWidth: true; from: 1000; to: 20000; stepSize: 500; value: root.fmt.videoKbps; onMoved: live.changeSettings({ videoKbps: Math.round(value) }) }
                Label { Layout.preferredWidth: 90; text: root.fmt.videoKbps + " kbit/s"; color: root.fmt.videoKbps > 6000 ? Theme.warn : Theme.text }
            }
            Label { text: qsTr("Encoder") }
            ComboBox { Layout.fillWidth: true; enabled: !root.outputOn; model: [qsTr("Grafikkarte, wenn möglich"), qsTr("Prozessor")]; currentIndex: root.fmt.software ? 1 : 0; onActivated: function (i) { live.changeSettings({ software: i === 1 }) } }
            Label { text: qsTr("Übergang") }
            RowLayout {
                ComboBox { Layout.fillWidth: true; model: [qsTr("Schnitt"), qsTr("Überblenden"), qsTr("Schieben"), qsTr("Wischen")]; currentIndex: root.fmt.transition; onActivated: function (i) { live.changeSettings({ transition: i }) } }
                SpinBox { from: 100; to: 3000; stepSize: 100; value: root.fmt.transitionMs; onValueModified: live.changeSettings({ transitionMs: value }) }
                Label { text: "ms" }
            }
            Label { text: qsTr("Replay-Länge") }
            RowLayout { SpinBox { from: 10; to: 300; stepSize: 10; value: root.fmt.replaySeconds; onValueModified: live.changeSettings({ replaySeconds: value }) } Label { text: qsTr("Sekunden") } }
            CheckBox { Layout.columnSpan: 2; text: qsTr("Beim Streamen gleich mit aufnehmen"); checked: root.fmt.recordWithStream === true; onToggled: live.changeSettings({ recordWithStream: checked }) }
            CheckBox { Layout.columnSpan: 2; visible: Qt.platform.os === "windows"; text: qsTr("Tasten auch im Spiel: Strg+Alt+1–9 Szene, +M Mikrofon, +R Replay, +A Aufnahme"); checked: root.fmt.globalKeys === true; onToggled: live.changeSettings({ globalKeys: checked }) }
            Label { Layout.columnSpan: 2; Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.faint; font.pixelSize: Theme.smallFont; text: qsTr("Twitch nimmt höchstens 6000 kbit/s an. Dein Upload sollte mindestens das Anderthalbfache schaffen.") }
        }
    }
    Timer {
        running: typeof showDialog !== "undefined"; interval: 700
        onTriggered: { if (showDialog === "live-target") targetDialog.show(-1); else if (showDialog === "live-format") formatDialog.open(); else if (showDialog === "live-audio") audioDialog.open(); else if (showDialog === "live-props") { live.selected = live.sources[1].id } else if (showDialog === "live-studio") { live.studioMode = true; live.selectScene(1); live.selected = live.sources[0].id } }
    }
}
