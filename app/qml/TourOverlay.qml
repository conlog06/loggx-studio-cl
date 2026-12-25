import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import LoggXStyle

// Kurze Einführung: führt durch die Arbeitsbereiche, unten rechts eine Karte.
Item {
    id: tour
    anchors.fill: parent
    visible: false
    z: 50
    property int step: 0
    signal goTo(int page)      // 0–4 Arbeitsbereiche, 6 DJ
    signal finished()

    readonly property var steps: [
        { page: 1, title: qsTr("Willkommen bei LXStudio"), text: qsTr("Das hier ist ein fertiges Beispielprojekt. Drück die Leertaste: Es spielt ab. Alles darin darfst du ändern, Strg+Z macht jeden Schritt rückgängig.") },
        { page: 0, title: qsTr("1. Medien"), text: qsTr("Videos, Fotos und Musik einfach ins Fenster ziehen. Hier liegt alles, was du im Projekt benutzt.") },
        { page: 1, title: qsTr("2. Schnitt"), text: qsTr("Clips auf der Timeline verschieben, am Rand kürzen, mit S teilen, mit Entf löschen. Rechtsklick auf einen Clip zeigt alles, was mit ihm geht. In der Leiste darüber: Untertitel, Pausen entfernen, Shorts.") },
        { page: 2, title: qsTr("3. Farbe"), text: qsTr("Clip anklicken, dann Helligkeit, Kontrast und Looks einstellen.") },
        { page: 3, title: qsTr("4. Musik"), text: qsTr("Noten malen oder einspielen – auf der Computertastatur oder einem MIDI-Keyboard. Die Musik im Beispiel ist hier gemacht.") },
        { page: 4, title: qsTr("5. Export"), text: qsTr("Vorlage wählen (z. B. YouTube oder TikTok) und exportieren. Mehrere Videos auf einmal? „Zur Warteschlange“.") },
        { page: 6, title: qsTr("Und der DJ-Modus"), text: qsTr("Oben zwischen Studio und DJ umschalten (Strg+Tab). Songs in die Liste ziehen, auf ein Deck laden, SYNC drücken – fertig ist der erste Übergang.") }
    ]
    function start() { step = 0; visible = true; goTo(steps[0].page) }
    function show(i) {
        if (i >= steps.length) { visible = false; finished(); return }
        step = Math.max(0, i)
        goTo(steps[step].page)
    }

    Rectangle {
        width: 380
        height: col.implicitHeight + 36
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 24
        radius: 12
        color: Theme.panel2
        border.color: Theme.accent
        border.width: 2
        MouseArea { anchors.fill: parent }   // Klicks nicht durchlassen
        ColumnLayout {
            id: col
            x: 18; y: 18
            width: parent.width - 36
            spacing: 10
            Label { text: tour.steps[tour.step].title; font.pixelSize: 18; font.bold: true }
            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; text: tour.steps[tour.step].text; lineHeight: 1.15 }
            RowLayout {
                spacing: 6
                Label { text: qsTr("%1 von %2").arg(tour.step + 1).arg(tour.steps.length); color: Theme.dim }
                Item { Layout.fillWidth: true }
                Button { text: qsTr("Überspringen"); flat: true; visible: tour.step < tour.steps.length - 1; onClicked: tour.show(tour.steps.length) }
                Button { text: qsTr("Zurück"); visible: tour.step > 0; onClicked: tour.show(tour.step - 1) }
                Button { text: tour.step === tour.steps.length - 1 ? qsTr("Los geht's") : qsTr("Weiter"); highlighted: true; onClicked: tour.show(tour.step + 1) }
            }
        }
    }
}
