import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import LoggXStyle

// Link an YTSPConverter schicken; die fertige Datei kommt von selbst zurück
// (DJ-Sammlung, Playlist oder Medienliste).
Dialog {
    id: root
    property string target: "dj"
    property string playlist: ""
    property bool failed: false
    anchors.centerIn: Overlay.overlay
    modal: true
    width: 520
    title: qsTr("Mit YTSPConverter laden")
    onOpened: { link.text = ""; failed = false; link.forceActiveFocus() }
    function send() {
        if (bridge.requestDownload(link.text, target, playlist)) close()
        else failed = true
    }
    footer: DialogButtonBox {
        Button { text: qsTr("Laden"); highlighted: true; enabled: bridge.converterInstalled && link.text.trim().length > 0; onClicked: root.send() }
        Button { text: qsTr("Abbrechen"); flat: true; onClicked: root.close() }
    }
    contentItem: ColumnLayout {
        spacing: 10
        TextField {
            id: link
            Layout.fillWidth: true
            placeholderText: qsTr("Link von YouTube, Spotify oder SoundCloud")
            onTextChanged: root.failed = false
            onAccepted: if (bridge.converterInstalled) root.send()
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: root.failed || !bridge.converterInstalled ? Theme.warn : Theme.dim
            text: !bridge.converterInstalled ? qsTr("YTSPConverter wurde auf diesem PC noch nicht gestartet. Installiere und öffne es einmal, dann geht es hier weiter.")
                : root.failed ? qsTr("Das ist kein Link von YouTube, Spotify oder SoundCloud.")
                : root.target === "media" ? qsTr("Die fertige Datei erscheint in der Medienliste.")
                : root.playlist !== "" ? qsTr("Der fertige Track kommt in die Sammlung und in die Playlist „%1“.").arg(root.playlist)
                : qsTr("Der fertige Track kommt in die Sammlung. Tempo und Tonart werden dann ermittelt.")
        }
    }
}
