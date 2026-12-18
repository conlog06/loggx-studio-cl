import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import LoggXStyle

// Schneiden per Text: Wörter markieren (Klick, Umschalt+Klick) und mit Entf rausschneiden.
ColumnLayout {
    id: tp
    spacing: 8
    property var words: []
    property var items: []      // Wörter + Absatz-Umbrüche für die Anzeige
    property int selA: -1
    property int selB: -1
    property int cur: -1
    readonly property int selFirst: Math.min(selA, selB)
    readonly property int selLast: Math.max(selA, selB)
    readonly property int fillerCount: words.filter(w => w.filler).length

    function refresh() {
        words = app.textWords()
        const list = []
        for (const w of words) {
            if (w.para) list.push({ br: true })
            list.push(w)
        }
        items = list
        selA = selB = -1
        updateCur()
    }
    function updateCur() {
        // Wort unter dem Abspielkopf (binäre Suche)
        const t = app.position
        let lo = 0, hi = words.length - 1, found = -1
        while (lo <= hi) {
            const mid = (lo + hi) >> 1
            if (words[mid].start <= t) { found = mid; lo = mid + 1 } else hi = mid - 1
        }
        cur = found >= 0 && t <= words[found].end + 0.25 ? found : -1
    }
    function cutSelection() {
        if (selA < 0) return
        app.cutTextWords(selFirst, selLast)
    }

    Connections {
        target: app
        function onProjectChanged() { tp.refresh() }
        function onPositionChanged() { tp.updateCur() }
    }
    Component.onCompleted: refresh()

    // Noch kein Text: erkennen
    ColumnLayout {
        visible: tp.words.length === 0
        Layout.fillWidth: true
        spacing: 8
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: Theme.dim
            text: qsTr("Schneide wie in einem Textdokument: Der Ton wird erkannt, dann Wörter oder Sätze markieren und löschen – Bild und Ton werden mitgeschnitten.")
        }
        ComboBox {
            id: textQuality
            Layout.fillWidth: true
            model: app.subtitleModels.map((m, i) => [qsTr("Schnell"), qsTr("Genau (empfohlen)"), qsTr("Beste Qualität")][i]
                                         + (m.ready ? "" : qsTr(" – einmalig %1 MB laden").arg(m.mb)))
            currentIndex: 1
        }
        ComboBox {
            id: textLang
            Layout.fillWidth: true
            model: [qsTr("Sprache automatisch"), "Deutsch", "English", "Türkçe", "Español", "Français", "Italiano", "Polski"]
        }
        Button {
            Layout.fillWidth: true
            text: qsTr("Text erkennen")
            highlighted: true
            enabled: !app.working && app.subtitlesAvailable
            onClicked: app.transcribeForText(textQuality.currentIndex, ["", "de", "en", "tr", "es", "fr", "it", "pl"][textLang.currentIndex])
        }
        Item { Layout.fillHeight: true }
    }

    // Text
    RowLayout {
        visible: tp.words.length > 0
        Layout.fillWidth: true
        spacing: 4
        Button {
            text: tp.selA < 0 ? qsTr("Ausschneiden") : qsTr("Ausschneiden (%1)").arg(tp.selLast - tp.selFirst + 1)
            icon.name: "scissors"
            enabled: tp.selA >= 0 && !app.working
            onClicked: tp.cutSelection()
        }
        Button {
            text: qsTr("Füllwörter (%1)").arg(tp.fillerCount)
            flat: true
            enabled: tp.fillerCount > 0 && !app.working
            onClicked: app.cutFillerWords()
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Alle „äh“, „ähm“ … auf einmal rausschneiden")
        }
        Item { Layout.fillWidth: true }
        IconButton { iconName: "trash"; tip: qsTr("Text verwerfen (danach neu erkennen)"); onClicked: app.clearTranscript() }
    }
    Flickable {
        id: flick
        visible: tp.words.length > 0
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        contentHeight: flow.height
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        focus: true
        Keys.onPressed: function (e) {
            if (e.key === Qt.Key_Delete || e.key === Qt.Key_Backspace) { tp.cutSelection(); e.accepted = true }
            else if (e.key === Qt.Key_Escape) { tp.selA = tp.selB = -1; e.accepted = true }
        }
        Flow {
            id: flow
            width: flick.width - 10
            spacing: 2
            Repeater {
                model: tp.items
                delegate: Loader {
                    required property var modelData
                    sourceComponent: modelData.br ? brComp : wordComp
                    Component {
                        id: brComp
                        Item { width: flow.width; height: 6 }
                    }
                    Component {
                        id: wordComp
                        Rectangle {
                            readonly property int i: modelData.i
                            readonly property bool selected: tp.selA >= 0 && i >= tp.selFirst && i <= tp.selLast
                            width: wordText.implicitWidth + 6
                            height: wordText.implicitHeight + 4
                            radius: 3
                            color: selected ? Theme.accent : i === tp.cur ? Theme.hover : "transparent"
                            Text {
                                id: wordText
                                anchors.centerIn: parent
                                text: modelData.text
                                font.pixelSize: 14
                                color: parent.selected ? "white" : modelData.filler ? Theme.warn : Theme.text
                                font.strikeout: parent.selected
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.IBeamCursor
                                onClicked: function (m) {
                                    flick.forceActiveFocus()
                                    if ((m.modifiers & Qt.ShiftModifier) && tp.selA >= 0) tp.selB = parent.i
                                    else { tp.selA = parent.i; tp.selB = parent.i }
                                    app.seek(modelData.start)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    Label {
        visible: tp.words.length > 0
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Theme.faint
        font.pixelSize: 11
        text: qsTr("Klick = Wort wählen und hinspringen · Umschalt+Klick = bis hier · Entf = rausschneiden · Strg+Z = zurück")
    }
}
