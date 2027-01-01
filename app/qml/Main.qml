import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import LoggX 1.0
import LoggXStyle

ApplicationWindow {
    id: window
    width: 1440
    height: 900
    minimumWidth: 1100
    minimumHeight: 680
    visible: true
    color: Theme.bg
    title: window.liveMode ? "LXStudio Live" : window.djMode ? "LXStudio DJ" : (app.dirty ? "● " : "") + app.projectName + " – LXStudio"

    property int page: startPage === 6 ? 3 : startPage === 7 ? 1 : startPage
    // DJ ist ein eigener Modus in derselben App (oben umschalten)
    property bool djMode: startPage === 6
    property bool liveMode: startPage === 7
    onDjModeChanged: if (djMode) liveMode = false
    onLiveModeChanged: if (liveMode) djMode = false
    function setMode(m) {   // 0 Studio, 1 DJ, 2 Live
        djMode = m === 1
        liveMode = m === 2
        if (m === 0 && app.showStart && app.duration > 0) app.showStart = false
    }
    // Während auf der Computertastatur gespielt wird, sind Buchstaben-Kürzel aus.
    readonly property bool playingKeys: studioActive && page === 3 && musicPage.keyboardActive
    // Studio (Video/Musik) sichtbar – Kürzel des Studios nur dann
    readonly property bool studioActive: !app.showStart && !window.djMode && !window.liveMode

    // Arbeitsbereiche: Videoprojekte zeigen alle, Musikprojekte nur die passenden.
    readonly property var workspaces: app.musicMode
        ? [{ page: 3, text: qsTr("Musik"), icon: "piano" },
           { page: 0, text: qsTr("Samples"), icon: "wave" },
           { page: 4, text: qsTr("Export"), icon: "export" }]
        : [{ page: 0, text: qsTr("Medien"), icon: "folder" },
           { page: 1, text: qsTr("Schnitt"), icon: "scissors" },
           { page: 2, text: qsTr("Farbe"), icon: "palette" },
           { page: 3, text: qsTr("Musik"), icon: "piano" },
           { page: 4, text: qsTr("Export"), icon: "export" }]

    ConverterDialog { id: converterDialog; target: "media" }
    Connections {
        target: app
        function onProjectChanged() {
            // Nach dem Wechsel des Projekttyps einen passenden Bereich zeigen.
            if (app.musicMode && (window.page === 1 || window.page === 2))
                window.page = 3
        }
    }
    Component.onCompleted: {
        if (showLicense) licenseDialog.open()
        if (showSettings) { generalSettings.tab = settingsTab; generalSettings.open() }
        if (showSubtitles) subtitleDialog.open()
        if (!quietStart && crash.pending) crashDialog.open()
        else if (!quietStart && !app.tourDone() && app.showStart) tourAsk.open()
        if (showDialog === "crash") crashDialog.open()
        else if (showDialog === "tour") startTour()
        if (showDialog === "duck") duckDialog.open()
        else if (showDialog === "pause") pauseDialog.open()
        else if (showDialog === "stream") streamDialog.open()
        else if (showDialog === "shorts") shortsDialog.open()
        else if (showDialog === "capture") captureDialog.open()
        else if (showDialog === "sticker") stickerDialog.open()
        else if (showDialog === "speech") speechDialog.open()
        else if (showDialog === "chords") musicPage.openChords()
    }
    // Dateien von YTSPConverter: passenden Bereich zeigen. Ein Zugang zur Sammlung
    // wechselt nichts – er soll weder beim Auflegen noch beim Streamen stören.
    Connections {
        target: bridge
        function onReceived(target) {
            if (target === "dj" || window.liveMode) return
            if (target === "media") {
                if (window.djMode && (dj.deckA.playing || dj.deckB.playing)) return
                window.setMode(0)
                app.showStart = false
                window.page = 0
            } else {
                window.setMode(1)
            }
            window.raise()
            window.requestActivate()
        }
    }
    // Aus dem DJ-Bereich: Track im Musik-Editor öffnen
    Connections {
        target: dj
        function onOpenInEditor(path, bpm) {
            window.guarded(function () {
                if (app.openAudioInMusicEditor(path, bpm)) {
                    window.setMode(0)
                    window.page = 3
                }
            })
        }
    }

    function startTour() {
        guarded(function () { app.newSampleProject(); window.setMode(0); tour.start() })
    }

    Dialog {
        id: tourAsk
        title: qsTr("Neu hier?")
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 440
        footer: DialogButtonBox {
            Button { text: qsTr("Einführung starten"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Nein danke"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: window.startTour()
        onRejected: app.setTourDone()
        contentItem: Label {
            wrapMode: Text.WordWrap
            text: qsTr("Eine Minute, sieben Schritte, mit einem fertigen Beispielprojekt. Du findest die Einführung später auch auf dem Startbildschirm.")
        }
    }

    // Nach einem Absturz: nichts geht von allein raus
    Dialog {
        id: crashDialog
        title: qsTr("LXStudio ist beim letzten Mal abgestürzt")
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 620
        height: Math.min(window.height - 80, 560)
        footer: DialogButtonBox {
            Button { text: qsTr("Auf GitHub melden …"); highlighted: true; onClicked: { crash.openIssue(crashNote.text); crashDialog.close() } }
            Button { text: qsTr("Kopieren"); onClicked: crash.copy(crashNote.text) }
            Button { text: qsTr("Nicht senden"); onClicked: { crash.discard(); crashDialog.close() } }
        }
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Ein Bericht hilft, den Fehler zu finden. Es wird nichts automatisch gesendet: „Auf GitHub melden“ öffnet den Browser, dort siehst du alles noch einmal und schickst es selbst ab. Der Bericht ist dann öffentlich lesbar.")
            }
            TextField { id: crashNote; Layout.fillWidth: true; placeholderText: qsTr("Was hast du gerade gemacht? (freiwillig)") }
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                TextArea { readOnly: true; text: crash.text; font.family: "monospace"; font.pixelSize: 11; color: Theme.dim; wrapMode: Text.WrapAnywhere }
            }
        }
    }

    // Projektdatei wurde ins Fenster gezogen
    function openDropped(path) { guarded(function () { app.openRecent(path) }) }
    // Aktion, die nach "Verwerfen" oder erfolgreichem Speichern ausgeführt wird.
    property var pendingAction: null
    property bool closeConfirmed: false

    function guarded(action) {
        if (!app.dirty) {
            action()
            return
        }
        pendingAction = action
        discardDialog.open()
    }

    function save(then) {
        if (app.filePath === "") {
            saveDialog.then = then === undefined ? null : then
            saveDialog.open()
        } else if (app.saveProject() && then) {
            then()
        }
    }

    onClosing: function (close) {
        if (live.streaming || live.recording) {   // nicht aus Versehen mitten im Stream beenden
            close.accepted = false
            window.setMode(2)
            liveCloseDialog.open()
            return
        }
        if (app.dirty && !closeConfirmed) {
            close.accepted = false
            guarded(function () {
                closeConfirmed = true
                window.close()
            })
        }
    }

    Dialog {
        id: liveCloseDialog
        title: qsTr("Stream und Aufnahme beenden?")
        modal: true
        anchors.centerIn: parent
        width: 440
        footer: DialogButtonBox {
            Button { text: qsTr("Weiterlaufen lassen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { text: qsTr("Beenden und schließen"); highlighted: true; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: { live.stopRecording(); live.stopStreaming(); window.close() }
        contentItem: Label { wrapMode: Text.WordWrap; text: qsTr("Du bist noch auf Sendung oder nimmst gerade auf.") }
    }

    // ---------------------------------------------------- Tastaturkürzel
    Shortcut { sequences: [StandardKey.New]; onActivated: guarded(function () { app.showStart = true }) }
    Shortcut { sequences: [StandardKey.Open]; onActivated: guarded(function () { openDialog.open() }) }
    Shortcut { sequences: [StandardKey.Save]; onActivated: save() }
    Shortcut { sequences: [StandardKey.Undo]; onActivated: app.undo() }
    Shortcut { sequences: [StandardKey.Redo, "Ctrl+Y"]; onActivated: app.redo() }
    Shortcut { sequence: "Ctrl+I"; onActivated: importDialog.open() }
    Shortcut { sequences: [StandardKey.Copy]; enabled: studioActive; onActivated: app.copySelected() }
    Shortcut { sequences: [StandardKey.Paste]; enabled: studioActive && app.canPaste; onActivated: app.pasteAtPlayhead() }
    Shortcut { sequences: [StandardKey.Cut]; enabled: studioActive; onActivated: app.cutSelected() }
    Shortcut { sequence: "Ctrl+G"; enabled: studioActive; onActivated: app.groupSelected() }
    Shortcut { sequence: "Ctrl+Shift+G"; enabled: studioActive; onActivated: app.ungroupSelected() }
    Shortcut { sequence: "Ctrl+D"; enabled: studioActive; onActivated: app.duplicateSelected() }
    Shortcut { sequence: "Ctrl+,"; onActivated: generalSettings.open() }
    Shortcut { sequence: "Ctrl+Shift+,"; enabled: !window.djMode && !window.liveMode; onActivated: settingsDialog.open() }
    Shortcut { sequence: "Ctrl+Tab"; onActivated: window.setMode(window.djMode ? 2 : window.liveMode ? 0 : 1) }
    Shortcut { sequence: "Space"; enabled: studioActive; onActivated: app.recording ? app.stopRecording() : app.togglePlay() }
    Shortcut { sequences: ["S", "Ctrl+B"]; enabled: studioActive && !window.playingKeys && !app.musicMode; onActivated: app.splitAtPlayhead() }
    Shortcut { sequence: "Ctrl+B"; enabled: studioActive && app.musicMode; onActivated: app.splitAtPlayhead() }
    Shortcut { sequence: "R"; enabled: studioActive && window.page === 3; onActivated: app.recording ? app.stopRecording() : app.startRecording() }
    Shortcut { sequence: "Ctrl+Home"; onActivated: app.showStart = true }
    Shortcut { sequences: ["Delete", "Backspace"]; enabled: studioActive; onActivated: app.deleteSelected(false) }
    Shortcut { sequences: ["Shift+Delete", "Shift+Backspace"]; enabled: studioActive; onActivated: app.deleteSelected(true) }
    Shortcut { sequence: "Left"; enabled: studioActive; onActivated: app.stepFrames(-1) }
    Shortcut { sequence: "Right"; enabled: studioActive; onActivated: app.stepFrames(1) }
    Shortcut { sequence: "Home"; enabled: studioActive; onActivated: app.seek(0) }
    Shortcut { sequence: "T"; enabled: studioActive && !window.playingKeys && !app.musicMode; onActivated: app.addTitle() }
    Shortcut { sequence: "Ctrl+M"; enabled: studioActive; onActivated: app.addMidiClip() }
    // Multicam: Tasten 1–9 schalten am Abspielkopf um (auch während der Wiedergabe)
    Repeater {
        model: 9
        Item {
            required property int index
            Shortcut {
                sequence: String(parent.index + 1)
                enabled: studioActive && !window.playingKeys && !app.musicMode && app.multicam.angles !== undefined
                onActivated: app.switchAngle(parent.index)
            }
        }
    }
    Shortcut { sequence: "End"; enabled: studioActive; onActivated: app.seek(app.duration) }

    // ------------------------------------------------------------ Dialoge
    FileDialog {
        id: openDialog
        title: qsTr("Projekt öffnen")
        nameFilters: [qsTr("LoggX-Projekt (*.loggx)")]
        onAccepted: app.openProject(selectedFile)
    }
    FileDialog {
        id: saveDialog
        property var then: null
        title: qsTr("Projekt speichern")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "loggx"
        nameFilters: [qsTr("LoggX-Projekt (*.loggx)")]
        onAccepted: {
            if (app.saveProjectAs(selectedFile) && then)
                then()
            then = null
        }
        onRejected: then = null
    }
    FileDialog {
        id: importDialog
        title: qsTr("Medien importieren")
        fileMode: FileDialog.OpenFiles
        nameFilters: [
            qsTr("Medien (*.mp4 *.mov *.mkv *.webm *.avi *.m4v *.ts *.m3u8 *.mp3 *.wav *.flac *.aac *.m4a *.ogg *.opus *.png *.jpg *.jpeg *.webp *.tif *.tiff %1)").arg("*.cr2 *.cr3 *.nef *.arw *.dng *.raf *.orf *.rw2 *.pef *.srw *.3fr *.iiq"),
            qsTr("HLS-Stream (*.m3u8)"),
            qsTr("RAW-Fotos (%1)").arg("*.cr2 *.cr3 *.nef *.arw *.dng *.raf *.orf *.rw2 *.pef *.srw *.3fr *.iiq"),
            qsTr("Alle Dateien (*)")
        ]
        onAccepted: app.importMedia(selectedFiles)
    }
    // HLS-Stream über eine Adresse (.m3u8)
    Dialog {
        id: streamDialog
        title: qsTr("Stream importieren")
        modal: true
        anchors.centerIn: parent
        width: 520
        onOpened: { streamUrl.text = ""; streamUrl.forceActiveFocus() }
        footer: DialogButtonBox {
            Button { text: qsTr("Laden"); highlighted: true; enabled: streamUrl.text.trim().length > 8 && !app.working; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: app.importStream(streamUrl.text)
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Adresse einer HLS-Liste (.m3u8). Video und Ton werden ohne Qualitätsverlust als MP4 gespeichert und landen in den Medien. Live-Streams werden mitgeschnitten, bis du „Abbrechen“ drückst. Nur Streams verwenden, die du nutzen darfst.")
            }
            TextField {
                id: streamUrl
                Layout.fillWidth: true
                placeholderText: "https://…/index.m3u8"
                selectByMouse: true
                onAccepted: if (text.trim().length > 8) streamDialog.accept()
            }
        }
    }
    // Projekt als eigene Vorlage speichern
    Dialog {
        id: templateDialog
        title: qsTr("Als Vorlage speichern")
        modal: true
        anchors.centerIn: parent
        width: 440
        standardButtons: Dialog.Save | Dialog.Cancel
        onAboutToShow: { tName.text = ""; tDesc.text = "" }
        onAccepted: app.saveAsTemplate(tName.text, tDesc.text, tAuthor.text)
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 10
            rowSpacing: 8
            Label { text: qsTr("Name") }
            TextField { id: tName; Layout.fillWidth: true; placeholderText: qsTr("z. B. YouTube-Intro, Podcast, Reel") }
            Label { text: qsTr("Beschreibung") }
            TextField { id: tDesc; Layout.fillWidth: true }
            Label { text: qsTr("Von") }
            TextField { id: tAuthor; Layout.fillWidth: true; placeholderText: qsTr("optional") }
            Label {
                Layout.columnSpan: 2
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.faint
                font.pixelSize: 11
                text: qsTr("Die Vorlage enthält Spuren, Clips, Titel, Effekte, Plugins und Kopien der Medien. Auf dem Startbildschirm lässt sie sich als .lxpack-Paket an andere weitergeben.")
            }
        }
    }
    // Multicam: Videos wählen, über den Ton synchronisieren, Gruppe anlegen
    Dialog {
        id: multicamDialog
        title: qsTr("Multicam anlegen")
        modal: true
        anchors.centerIn: parent
        width: 520
        property var chosen: ({})
        onAboutToShow: chosen = ({})
        standardButtons: Dialog.Cancel
        footer: DialogButtonBox {
            Button {
                text: qsTr("Synchronisieren und anlegen")
                highlighted: true
                enabled: Object.keys(multicamDialog.chosen).filter(k => multicamDialog.chosen[k]).length >= 2
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: {
            const ids = app.assets.filter(a => chosen[a.id]).map(a => a.id)
            app.createMulticam(ids)
        }
        contentItem: ColumnLayout {
            spacing: 8
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Wähle die Aufnahmen derselben Szene (mehrere Kameras, Handy, Audio). LXStudio richtet sie über den Ton aufs Millisekunden genau aus. Die zuerst gewählte Kamera liefert den Ton. Danach schneidest du mit den Tasten 1–9 – auch live beim Abspielen.")
            }
            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(320, contentHeight)
                clip: true
                model: app.assets.filter(a => a.hasVideo && !a.isStill)
                delegate: CheckBox {
                    required property var modelData
                    width: ListView.view.width
                    text: modelData.name
                    checked: multicamDialog.chosen[modelData.id] === true
                    onToggled: {
                        const c = Object.assign({}, multicamDialog.chosen)
                        c[modelData.id] = checked
                        multicamDialog.chosen = c
                    }
                }
            }
            Label {
                visible: app.assets.filter(a => a.hasVideo && !a.isStill).length < 2
                text: qsTr("Erst mindestens zwei Videos importieren.")
                color: Theme.warn
            }
        }
    }
    // Pausen und Füllwörter entfernen
    Dialog {
        id: pauseDialog
        title: qsTr("Pausen entfernen")
        modal: true
        anchors.centerIn: parent
        width: 500
        standardButtons: Dialog.Cancel
        footer: DialogButtonBox {
            Button { text: qsTr("Pausen entfernen"); highlighted: true; enabled: !app.working; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: app.removePauses(pauseMin.value / 10, pauseKeep.value / 100, pauseSens.currentIndex === 0 ? 0 : [-50, -42, -34][pauseSens.currentIndex - 1],
                                     pauseFillers.checked, pauseOnlySel.checked)
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8
            Label {
                Layout.columnSpan: 2
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Schneidet stille Stellen aus dem Ton (Kamera- oder Mikrofonspur) raus. Alle Spuren rücken nach, Bild und Ton bleiben synchron. Rückgängig mit Strg+Z.")
            }
            Label { text: qsTr("Pausen ab") }
            SpinBox {
                id: pauseMin
                from: 2; to: 50; value: 6; stepSize: 1
                textFromValue: function (v) { return (v / 10).toLocaleString(Qt.locale(), "f", 1) + " s" }
                valueFromText: function (t) { return Math.round(Number.fromLocaleString(Qt.locale(), t.replace(" s", "")) * 10) }
            }
            Label { text: qsTr("Luft behalten") }
            SpinBox {
                id: pauseKeep
                from: 0; to: 50; value: 12; stepSize: 2
                textFromValue: function (v) { return (v / 100).toLocaleString(Qt.locale(), "f", 2) + " s" }
                valueFromText: function (t) { return Math.round(Number.fromLocaleString(Qt.locale(), t.replace(" s", "")) * 100) }
            }
            Label { text: qsTr("Was ist leise?") }
            ComboBox {
                id: pauseSens
                Layout.fillWidth: true
                model: [qsTr("Automatisch"), qsTr("Sehr leise (−50 dB)"), qsTr("Leise (−42 dB)"), qsTr("Auch Hintergrundgeräusche (−34 dB)")]
            }
            Item { width: 1 }
            CheckBox { id: pauseFillers; text: qsTr("Auch „äh“, „ähm“ entfernen (Spracherkennung, langsamer)"); enabled: app.subtitlesAvailable }
            Item { width: 1 }
            CheckBox { id: pauseOnlySel; text: qsTr("Nur der gewählte Clip") }
        }
    }

    // Bildschirm/Webcam/Mikrofon aufnehmen
    Dialog {
        id: captureDialog
        title: qsTr("Aufnehmen")
        modal: true
        anchors.centerIn: parent
        width: 500
        onAboutToShow: {
            capScreen.model = [qsTr("Kein Bildschirm")].concat(app.captureScreens())
            capCam.model = [qsTr("Keine Webcam")].concat(app.captureCameras())
            capScreen.currentIndex = app.screenCaptureAvailable && capScreen.model.length > 1 ? 1 : 0
        }
        footer: DialogButtonBox {
            Button { text: qsTr("Aufnahme starten"); highlighted: true; enabled: capScreen.currentIndex > 0 || capCam.currentIndex > 0 || capMic.checked; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: if (app.startCapture(capScreen.currentIndex - 1, capCam.currentIndex - 1, capMic.checked, [30, 60][capFps.currentIndex]) && capMin.checked && capScreen.currentIndex > 0) window.showMinimized()
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8
            Label { text: qsTr("Bildschirm") }
            ComboBox { id: capScreen; Layout.fillWidth: true; enabled: app.screenCaptureAvailable }
            Label { text: qsTr("Webcam") }
            ComboBox { id: capCam; Layout.fillWidth: true }
            Label { text: qsTr("Bilder/s") }
            ComboBox { id: capFps; Layout.fillWidth: true; model: ["30", "60"] }
            Item { width: 1 }
            CheckBox { id: capMic; text: qsTr("Mikrofon"); checked: true }
            Item { width: 1 }
            CheckBox { id: capMin; text: qsTr("LXStudio beim Aufnehmen minimieren"); checked: true }
            Label {
                Layout.columnSpan: 2
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Zum Beenden LXStudio wieder öffnen und „Stopp“ drücken. Bildschirm, Webcam und Ton landen auf eigenen Spuren am Abspielkopf, die Webcam klein unten rechts. Der Ton des Computers (Spiel, Musik) wird nicht mit aufgenommen.")
            }
        }
    }

    // Text vorlesen
    Dialog {
        id: speechDialog
        title: qsTr("Text vorlesen")
        modal: true
        anchors.centerIn: parent
        width: 560
        property var voices: []
        readonly property string voiceId: voices.length > 0 && speechVoice.currentIndex >= 0 ? voices[speechVoice.currentIndex].id : ""
        onAboutToShow: {
            voices = app.speechVoiceList()
            speechVoice.currentIndex = voices.length > 0 ? 0 : -1
            if (app.clip.isTitle === true && app.clip.isSticker !== true) speechText.text = app.clip.text || ""
        }
        footer: DialogButtonBox {
            Button { text: qsTr("Alle Titel und Untertitel"); flat: true; enabled: speechDialog.voices.length > 0 && !app.working; onClicked: if (app.speakTitles(speechDialog.voiceId, speechRate.value)) speechDialog.close() }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { text: qsTr("Am Abspielkopf einfügen"); highlighted: true; enabled: speechDialog.voices.length > 0 && !app.working && speechText.text.trim() !== ""
                     onClicked: if (app.speakText(speechText.text, speechDialog.voiceId, speechRate.value)) speechDialog.close() }
        }
        contentItem: ColumnLayout {
            spacing: 10
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                TextArea { id: speechText; wrapMode: TextEdit.Wrap; placeholderText: qsTr("Text eingeben …") }
            }
            RowLayout {
                Label { text: qsTr("Stimme") }
                ComboBox { id: speechVoice; Layout.fillWidth: true; textRole: "name"; model: speechDialog.voices }
            }
            RowLayout {
                Label { text: qsTr("Tempo") }
                Slider { id: speechRate; Layout.fillWidth: true; from: 0.6; to: 1.8; value: 1.0 }
                Label { text: speechRate.value.toFixed(2) + "×"; Layout.preferredWidth: 44 }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: speechDialog.voices.length > 0 ? Theme.faint : Theme.danger
                font.pixelSize: Theme.smallFont
                text: speechDialog.voices.length > 0
                      ? qsTr("Nutzt die Stimmen deines Systems, ganz ohne Internet. Weitere Stimmen: Windows-Einstellungen → Zeit und Sprache → Sprachausgabe, Mac: Bedienungshilfen → Gesprochene Inhalte.")
                      : qsTr("Keine Stimme gefunden. Bitte in den Systemeinstellungen eine Sprachausgabe-Stimme installieren.")
            }
        }
    }

    // Sticker und Emojis
    Dialog {
        id: stickerDialog
        title: qsTr("Sticker und Emojis")
        modal: true
        anchors.centerIn: parent
        width: 560
        footer: DialogButtonBox { Button { text: qsTr("Schließen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Label { text: qsTr("Bewegung") }
                ComboBox { id: stickAnim; Layout.fillWidth: true; currentIndex: 1
                           model: [qsTr("Keine"), qsTr("Pop (aufspringen)"), qsTr("Wackeln"), qsTr("Pulsieren"), qsTr("Schweben"), qsTr("Drehen")] }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: app.stickers()
                    Rectangle {
                        required property string modelData
                        width: 68; height: 68; radius: 8
                        color: stMouse.containsMouse ? Theme.hover : Theme.panel2
                        Image { anchors.centerIn: parent; width: 56; height: 56; source: app.stickerPreview(parent.modelData, 112); smooth: true }
                        MouseArea { id: stMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: { app.addSticker(parent.modelData, stickAnim.currentIndex); stickerDialog.close() } }
                    }
                }
            }
            RowLayout {
                TextField { id: emojiField; Layout.fillWidth: true; placeholderText: qsTr("Oder ein Emoji eintippen (Windows: Win + Punkt, Mac: Ctrl + Cmd + Leertaste)") }
                Button { text: qsTr("Einfügen"); enabled: emojiField.text.trim() !== ""; onClicked: { app.addEmoji(emojiField.text, stickAnim.currentIndex); emojiField.text = ""; stickerDialog.close() } }
            }
        }
    }

    // Highlights → Shorts
    Dialog {
        id: shortsDialog
        title: qsTr("Highlights für Shorts")
        modal: true
        anchors.centerIn: parent
        width: 640
        height: Math.min(window.height - 80, 620)
        readonly property var ranges: [[15, 30], [20, 60], [30, 90]]
        footer: DialogButtonBox {
            Button { text: qsTr("Schließen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        contentItem: ColumnLayout {
            spacing: 10
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Sucht im gesprochenen Text die stärksten Abschnitte aus ganzen Sätzen: dicht gesprochen, wenig Pausen, starker Einstieg (Frage, Aufhänger), Ausrufe oder Lachen. Ein Short wird als eigenes Projekt angelegt – dein Original bleibt unverändert.")
            }
            RowLayout {
                spacing: 8
                Label { text: qsTr("Länge") }
                ComboBox { id: shortLen; model: [qsTr("15–30 s"), qsTr("20–60 s"), qsTr("30–90 s")]; currentIndex: 1 }
                CheckBox { id: shortVertical; text: qsTr("Hochformat 9:16"); checked: true }
                CheckBox { id: shortSubs; text: qsTr("Untertitel"); checked: true }
                Item { Layout.fillWidth: true }
                Button {
                    text: app.highlights.length > 0 ? qsTr("Neu suchen") : qsTr("Suchen")
                    highlighted: true
                    enabled: !app.working
                    onClicked: app.findHighlights(shortsDialog.ranges[shortLen.currentIndex][0], shortsDialog.ranges[shortLen.currentIndex][1])
                }
            }
            Label {
                visible: app.highlights.length === 0
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.faint
                text: app.working ? qsTr("Läuft … (Fortschritt unten in der Statusleiste)") : qsTr("Noch nichts gesucht. Ohne erkannten Text wird er zuerst erkannt (Sprachmodell).")
            }
            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: app.highlights
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    required property int index
                    required property var modelData
                    width: ListView.view.width - 12
                    height: col.implicitHeight + 16
                    radius: 6
                    color: Theme.panel2
                    border.color: Theme.border
                    function fmt(s) { const m = Math.floor(s / 60); return m + ":" + String(Math.floor(s % 60)).padStart(2, "0") }
                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 10
                        ColumnLayout {
                            id: col
                            Layout.fillWidth: true
                            spacing: 2
                            Label {
                                text: (index + 1) + ".  " + fmt(modelData.start) + " – " + fmt(modelData.end)
                                      + "  (" + Math.round(modelData.end - modelData.start) + " s)  ·  " + modelData.reason
                                font.bold: true
                            }
                            Label { Layout.fillWidth: true; wrapMode: Text.WordWrap; color: Theme.dim; text: "„" + modelData.preview + "“" }
                        }
                        Button { text: qsTr("Ansehen"); flat: true; onClicked: { app.seek(modelData.start); app.play() } }
                        Button {
                            text: qsTr("Als Short anlegen")
                            highlighted: true
                            enabled: !app.working
                            onClicked: {
                                const path = app.createShort(index, shortVertical.checked)
                                if (path === "") return
                                const vert = shortVertical.checked, subs = shortSubs.checked
                                shortsDialog.close()
                                window.guarded(function () { app.openShort(path, vert, subs) })
                            }
                        }
                    }
                }
            }
        }
    }

    // Auto-Ducking: Musik leiser bei Sprache
    Dialog {
        id: duckDialog
        title: qsTr("Musik leiser bei Sprache")
        modal: true
        anchors.centerIn: parent
        width: 500
        property var musicSel: []
        onAboutToShow: musicSel = app.duckDefaultMusicTracks()
        footer: DialogButtonBox {
            Button { text: qsTr("Anwenden"); highlighted: true; enabled: !app.working && duckDialog.musicSel.length > 0; DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Abbrechen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: app.autoDuck(musicSel, -duckAmount.value, duckAttack.value / 100, duckRelease.value / 100)
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8
            Label {
                Layout.columnSpan: 2
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Erkennt, wo gesprochen wird (Kamera-Ton, Aufnahme, Sprachspur), und setzt auf den Musikspuren Lautstärke-Punkte. Die Kurve lässt sich danach im Clip unter „Lautstärke“ anpassen.")
            }
            Label { text: qsTr("Musikspuren"); Layout.alignment: Qt.AlignTop }
            ColumnLayout {
                spacing: 0
                Repeater {
                    model: app.tracks.filter(t => t.kind === "audio")
                    CheckBox {
                        required property var modelData
                        text: modelData.name
                        checked: duckDialog.musicSel.indexOf(modelData.index) >= 0
                        onToggled: {
                            const s = duckDialog.musicSel.filter(i => i !== modelData.index)
                            if (checked) s.push(modelData.index)
                            duckDialog.musicSel = s
                        }
                    }
                }
                Label { visible: app.tracks.filter(t => t.kind === "audio").length === 0; color: Theme.dim; text: qsTr("Keine Tonspur – Musik zuerst auf eine Tonspur legen") }
            }
            Label { text: qsTr("Absenken um") }
            SpinBox { id: duckAmount; from: 3; to: 30; value: 12; textFromValue: function (v) { return v + " dB" }; valueFromText: function (t) { return parseInt(t) } }
            Label { text: qsTr("Einblenden") }
            SpinBox {
                id: duckAttack
                from: 5; to: 100; value: 15; stepSize: 5
                textFromValue: function (v) { return (v / 100).toLocaleString(Qt.locale(), "f", 2) + " s" }
                valueFromText: function (t) { return Math.round(Number.fromLocaleString(Qt.locale(), t.replace(" s", "")) * 100) }
            }
            Label { text: qsTr("Zurück nach") }
            SpinBox {
                id: duckRelease
                from: 10; to: 300; value: 40; stepSize: 10
                textFromValue: function (v) { return (v / 100).toLocaleString(Qt.locale(), "f", 2) + " s" }
                valueFromText: function (t) { return Math.round(Number.fromLocaleString(Qt.locale(), t.replace(" s", "")) * 100) }
            }
        }
    }

    // Automatische Untertitel (Whisper, offline)
    FileDialog {
        id: srtSaveDialog
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Untertitel (*.srt)")]
        defaultSuffix: "srt"
        onAccepted: app.exportSubtitles(selectedFile.toString())
    }
    FileDialog {
        id: srtOpenDialog
        nameFilters: [qsTr("Untertitel (*.srt)")]
        onAccepted: { app.importSubtitles(selectedFile.toString(), subStyle.currentIndex); subtitleDialog.close() }
    }
    Dialog {
        id: subtitleDialog
        title: qsTr("Automatische Untertitel")
        modal: true
        anchors.centerIn: parent
        width: 540
        footer: DialogButtonBox {
            Button {
                text: qsTr("Untertitel erstellen")
                highlighted: true
                enabled: !app.working
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button { text: qsTr("Schließen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: app.autoSubtitles(subStyle.currentIndex, ["auto", "de", "en", "tr", "es", "fr", "it", "pl", "ru", "ar"][subLang.currentIndex],
                                      subQuality.currentIndex, subOnlySel.checked, subTranslate.checked)
        contentItem: GridLayout {
            columns: 2
            columnSpacing: 12
            rowSpacing: 8
            Label {
                Layout.columnSpan: 2
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("LXStudio hört sich den Ton an und legt die Untertitel auf eine eigene Spur ganz oben – alles offline auf deinem Rechner. Jeder Untertitel ist ein normaler Titel: anklicken, Text korrigieren, verschieben.")
            }
            Label { text: qsTr("Stil") }
            ComboBox {
                id: subStyle
                Layout.fillWidth: true
                model: [qsTr("Klassisch – unten, 2 Zeilen, Balken"), qsTr("Reels – wenige Wörter, groß, weiß"), qsTr("Reels – wenige Wörter, groß, gelb")]
                currentIndex: app.projectHeight > app.projectWidth ? 1 : 0
            }
            Label { text: qsTr("Sprache") }
            ComboBox {
                id: subLang
                Layout.fillWidth: true
                model: [qsTr("Automatisch erkennen"), "Deutsch", "English", "Türkçe", "Español", "Français", "Italiano", "Polski", "Русский", "العربية"]
            }
            Label { text: qsTr("Genauigkeit") }
            ComboBox {
                id: subQuality
                Layout.fillWidth: true
                model: app.subtitleModels.map((m, i) => [qsTr("Schnell"), qsTr("Genau (empfohlen)"), qsTr("Beste Qualität")][i]
                                             + (m.ready ? "" : qsTr(" – einmalig %1 MB laden").arg(m.mb)))
                currentIndex: 1
            }
            Item { width: 1 }
            CheckBox { id: subOnlySel; text: qsTr("Nur der gewählte Clip") }
            Item { width: 1 }
            CheckBox { id: subTranslate; text: qsTr("Ins Englische übersetzen (offline)") }
            Label {
                Layout.columnSpan: 2
                visible: app.subtitleCount > 0
                color: Theme.faint
                text: qsTr("Im Projekt: %1 Untertitel. Neu erstellen ersetzt sie.").arg(app.subtitleCount)
            }
            Label { text: qsTr("Übersetzen"); visible: app.subtitleCount > 0 }
            RowLayout {
                visible: app.subtitleCount > 0
                spacing: 6
                ComboBox {
                    id: trLang
                    implicitWidth: 150
                    readonly property var codes: ["DE", "EN-US", "EN-GB", "ES", "FR", "IT", "PL", "TR", "NL", "PT-BR", "UK", "RU", "JA", "ZH", "AR"]
                    model: ["Deutsch", "English (US)", "English (UK)", "Español", "Français", "Italiano", "Polski", "Türkçe", "Nederlands",
                            "Português (BR)", "Українська", "Русский", "日本語", "中文", "العربية"]
                }
                TextField {
                    id: deeplKeyField
                    Layout.fillWidth: true
                    echoMode: TextInput.Password
                    placeholderText: qsTr("DeepL-API-Schlüssel (kostenlos)")
                    Component.onCompleted: text = app.deeplKey()
                    onEditingFinished: app.setDeeplKey(text)
                }
                Button {
                    text: qsTr("Übersetzen")
                    enabled: deeplKeyField.text.length > 10
                    onClicked: { app.setDeeplKey(deeplKeyField.text); app.translateSubtitles(trLang.codes[trLang.currentIndex]) }
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Ersetzt den Text der Untertitel (Strg+Z macht es rückgängig). Schlüssel: deepl.com/pro-api – kostenlos bis 500.000 Zeichen im Monat.")
                }
            }
            RowLayout {
                Layout.columnSpan: 2
                spacing: 6
                Button { text: qsTr("Stil übernehmen"); enabled: app.subtitleCount > 0; onClicked: app.restyleSubtitles(subStyle.currentIndex)
                         ToolTip.visible: hovered; ToolTip.text: qsTr("Vorhandene Untertitel im gewählten Stil neu setzen") }
                Button { text: qsTr("Als SRT speichern …"); enabled: app.subtitleCount > 0; onClicked: srtSaveDialog.open() }
                Button { text: qsTr("SRT laden …"); onClicked: srtOpenDialog.open() }
                Button { text: qsTr("Aus Text-Schnitt"); visible: app.textWords().length > 0; onClicked: app.subtitlesFromTranscript(subStyle.currentIndex)
                         ToolTip.visible: hovered; ToolTip.text: qsTr("Untertitel sofort aus dem schon erkannten Text setzen") }
            }
        }
    }
    Dialog {
        id: discardDialog
        title: qsTr("Ungespeicherte Änderungen")
        modal: true
        anchors.centerIn: parent
        width: 420
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: qsTr("„%1“ hat ungespeicherte Änderungen. Was soll damit passieren?").arg(app.projectName)
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Speichern")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Verwerfen")
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
            }
            Button {
                text: qsTr("Abbrechen")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            onClicked: function (button) {
                if (button.DialogButtonBox.buttonRole === DialogButtonBox.DestructiveRole) {
                    const action = window.pendingAction
                    window.pendingAction = null
                    discardDialog.close()
                    if (action)
                        action()
                }
            }
        }
        onAccepted: {
            const action = window.pendingAction
            window.pendingAction = null
            window.save(action)
        }
        onRejected: window.pendingAction = null
    }

    Dialog {
        id: recoveryDialog
        title: qsTr("Projekt wiederherstellen?")
        modal: true
        anchors.centerIn: parent
        width: 460
        visible: app.recoveryAvailable
        closePolicy: Popup.NoAutoClose
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: app.recoveryInfo + "\n\n" + qsTr("LXStudio wurde nicht ordentlich beendet. Die automatisch gesicherte Fassung wiederherstellen?")
        }
        footer: DialogButtonBox {
            Button { text: qsTr("Wiederherstellen"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
            Button { text: qsTr("Verwerfen"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        }
        onAccepted: app.recoverAutosave()
        onRejected: app.discardRecovery()
    }

    LicenseDialog { id: licenseDialog }
    ProjectSettingsDialog { id: settingsDialog }
    SettingsDialog { id: generalSettings }
    Dialog {
        id: updateDialog
        title: qsTr("Update auf LXStudio %1").arg(updater.latestVersion)
        modal: true
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 560)
        ColumnLayout {
            width: parent.width
            spacing: 10
            Label { text: qsTr("Installiert: %1").arg(updater.currentVersion); color: Theme.dim }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 200
                clip: true
                Label {
                    width: parent.width
                    text: updater.notes === "" ? qsTr("Keine Beschreibung.") : updater.notes
                    textFormat: Text.MarkdownText
                    wrapMode: Text.WordWrap
                }
            }
            ProgressBar { Layout.fillWidth: true; visible: updater.downloading; value: updater.progress }
            Label { Layout.fillWidth: true; text: updater.status; color: Theme.faint; wrapMode: Text.WordWrap }
            Label {
                Layout.fillWidth: true
                visible: !updater.canInstall
                wrapMode: Text.WordWrap
                color: Theme.faint
                text: qsTr("Für dieses System gibt es kein automatisches Paket – die Download-Seite wird geöffnet.")
            }
        }
        footer: RowLayout {
            spacing: 8
            Item { Layout.fillWidth: true }
            Button { text: qsTr("Release-Seite"); flat: true; onClicked: Qt.openUrlExternally(updater.pageUrl) }
            Button { text: updater.downloading ? qsTr("Abbrechen") : qsTr("Später"); onClicked: updater.downloading ? updater.cancel() : updateDialog.close() }
            Button {
                text: qsTr("Jetzt installieren")
                highlighted: true
                enabled: !updater.downloading
                Layout.rightMargin: 12
                Layout.bottomMargin: 12
                // Vorher ungespeicherte Änderungen sichern
                onClicked: window.guarded(function () { updater.install() })
            }
        }
    }

    // ---------------------------------------------------------- Kopfzeile
    header: Rectangle {
        height: 50
        color: Theme.panel
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 4

            // Logo: zum Startbildschirm
            MouseArea {
                Layout.preferredWidth: logoRow.implicitWidth
                Layout.fillHeight: true
                cursorShape: Qt.PointingHandCursor
                onClicked: app.showStart = true
                Row {
                    id: logoRow
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 9
                    LogoMark { size: 28 }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "LXStudio"
                        font.pixelSize: 15
                        font.bold: true
                    }
                }
            }
            // Modus: Studio (Video/Musik) oder DJ – getrennt, aber eine App
            Rectangle {
                Layout.leftMargin: 12
                Layout.preferredHeight: 30
                Layout.preferredWidth: modeSwitch.implicitWidth + 6
                radius: 15
                color: Theme.bg
                border.color: Theme.border
                Row {
                    id: modeSwitch
                    anchors.centerIn: parent
                    spacing: 2
                    Repeater {
                        model: [{ mode: 0, text: qsTr("Studio"), icon: "film", tone: Theme.accent, tip: qsTr("Studio: Video schneiden und Musik machen (Strg+Tab)") },
                                { mode: 1, text: qsTr("DJ"), icon: "disc", tone: Theme.warn, tip: qsTr("DJ: auflegen mit zwei Decks (Strg+Tab)") },
                                { mode: 2, text: qsTr("Live"), icon: "record", tone: Theme.danger, tip: qsTr("Live: streamen und aufnehmen mit Szenen (Strg+Tab)") }]
                        Rectangle {
                            required property var modelData
                            readonly property bool active: (window.liveMode ? 2 : window.djMode ? 1 : 0) === modelData.mode
                            width: modeText.implicitWidth + 40
                            height: 24
                            radius: 12
                            color: active ? Theme.alpha(modelData.tone, 0.22) : modeMouse.containsMouse ? Theme.hover : "transparent"
                            Row {
                                anchors.centerIn: parent
                                spacing: 5
                                Icon { width: 13; height: 13; anchors.verticalCenter: parent.verticalCenter; name: modelData.icon; color: (active || (modelData.mode === 2 && live.streaming)) ? modelData.tone : Theme.dim }
                                Label { id: modeText; anchors.verticalCenter: parent.verticalCenter; text: modelData.text; font.pixelSize: 12; font.weight: active ? Font.DemiBold : Font.Normal; color: active ? Theme.text : Theme.dim }
                            }
                            MouseArea {
                                id: modeMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: window.setMode(modelData.mode)
                            }
                            ToolTip.visible: modeMouse.containsMouse
                            ToolTip.delay: 600
                            ToolTip.text: modelData.tip
                        }
                    }
                }
            }
            Divider { Layout.leftMargin: 10; Layout.rightMargin: 6; visible: !window.djMode && !window.liveMode }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "home"; tip: qsTr("Startbildschirm (Strg+Pos1)"); checked: app.showStart; onClicked: app.showStart = !app.showStart }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "folder"; tip: qsTr("Projekt öffnen (Strg+O)"); onClicked: guarded(function () { openDialog.open() }) }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "save"; tip: qsTr("Speichern (Strg+S)"); enabled: app.dirty || app.filePath === ""; onClicked: save() }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "layers"; tip: qsTr("Als Vorlage speichern … (mit Medien, als Paket teilbar)"); onClicked: templateDialog.open() }
            Divider { Layout.leftMargin: 6; Layout.rightMargin: 6; visible: !window.djMode && !window.liveMode }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "undo"; tip: qsTr("Rückgängig (Strg+Z)"); enabled: app.canUndo; onClicked: app.undo() }
            IconButton { visible: !window.djMode && !window.liveMode; iconName: "redo"; tip: qsTr("Wiederholen (Strg+Y)"); enabled: app.canRedo; onClicked: app.redo() }

            Item { Layout.fillWidth: true }
            // Projekttyp + Name
            Rectangle {
                visible: window.studioActive
                Layout.preferredHeight: 22
                Layout.preferredWidth: modeLabel.implicitWidth + 30
                radius: 11
                color: Theme.alpha(app.musicMode ? Theme.music : Theme.video, 0.16)
                Row {
                    anchors.centerIn: parent
                    spacing: 5
                    Icon { width: 13; height: 13; anchors.verticalCenter: parent.verticalCenter; name: app.musicMode ? "music" : "film"; color: app.musicMode ? Theme.music : Theme.video }
                    Label { id: modeLabel; text: app.musicMode ? qsTr("Musik") : qsTr("Video"); font.pixelSize: 11; color: app.musicMode ? Theme.music : Theme.video }
                }
            }
            // DJ: Controller-Status in der Mitte
            Row {
                visible: window.djMode
                spacing: 8
                Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter; color: djmidi.connected ? Theme.ok : Theme.faint }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: djmidi.connected ? djmidi.device : qsTr("Kein Controller – Tastatur & Maus")
                    color: djmidi.connected ? Theme.text : Theme.dim
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: { generalSettings.tab = 3; generalSettings.open() } }
                }
            }
            TextField {
                id: nameField
                visible: window.studioActive
                Layout.preferredWidth: 250
                horizontalAlignment: Text.AlignHCenter
                text: app.projectName + (app.dirty ? " •" : "")
                selectByMouse: true
                background: Rectangle {
                    radius: Theme.radius
                    color: nameField.activeFocus ? Theme.raised : nameField.hovered ? Theme.panel2 : "transparent"
                    border.color: nameField.activeFocus ? Theme.accent : "transparent"
                }
                onActiveFocusChanged: if (activeFocus) text = app.projectName
                onEditingFinished: {
                    app.projectName = text
                    text = Qt.binding(function () { return app.projectName + (app.dirty ? " •" : "") })
                    focus = false
                }
            }
            Item { Layout.fillWidth: true }
            Button {
                visible: window.studioActive
                flat: true
                icon.name: "sliders"
                text: app.musicMode ? qsTr("%1 BPM · %2").arg(Math.round(app.bpm * 10) / 10).arg(app.beatsPerBar >= 6 ? app.beatsPerBar + "/8" : app.beatsPerBar + "/4") : app.formatInfo
                onClicked: settingsDialog.open()
                ToolTip.text: qsTr("Projekteinstellungen: Auflösung, Bildrate, Tempo (Strg+,)")
                ToolTip.visible: hovered
                ToolTip.delay: 500
            }
            // Update verfügbar (GitHub Releases)
            Button {
                visible: updater.available
                text: updater.downloading ? qsTr("Update %1 %").arg(Math.round(updater.progress * 100)) : qsTr("Update %1").arg(updater.latestVersion)
                icon.name: "import"
                highlighted: true
                onClicked: updateDialog.open()
            }
            IconButton { iconName: "settings"; tip: qsTr("Einstellungen (Strg+,)"); onClicked: generalSettings.open() }
            // Edition / Lizenz / Admin
            Button {
                flat: true
                icon.name: app.isAdmin && !app.simulateFree ? "shield" : "key"
                text: app.editionName
                onClicked: licenseDialog.open()
                ToolTip.text: qsTr("Lizenz und Admin-Bereich")
                ToolTip.visible: hovered
                ToolTip.delay: 500
            }
        }
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.border }
    }

    // Dateien von außen: überall dort, wo kein eigener Ablagebereich ist.
    FileDropArea {
        anchors.fill: parent
        enabled: !window.djMode && !window.liveMode
        hint: app.showStart ? qsTr("Ablegen: importieren und schneiden") : qsTr("Ablegen: am Abspielkopf einfügen")
        onFilesDropped: if (app.showStart && app.duration > 0) app.showStart = false
    }

    // -------------------------------------------------------- Arbeitsbereiche
    StackLayout {
        anchors.fill: parent
        currentIndex: window.liveMode ? 7 : window.djMode ? 6 : app.showStart ? 5 : window.page

        MediaPage { onImportRequested: importDialog.open(); onConverterRequested: converterDialog.open(); onMulticamRequested: multicamDialog.open(); onStreamRequested: streamDialog.open() }
        EditPage {
            id: editPage
            leftTab: showDialog === "text" ? 1 : 0
            onImportRequested: importDialog.open()
            onMulticamRequested: multicamDialog.open()
            onSubtitlesRequested: subtitleDialog.open()
            onPausesRequested: pauseDialog.open()
            onDuckRequested: duckDialog.open()
            onShortsRequested: shortsDialog.open()
            onCaptureRequested: captureDialog.open()
            onStickersRequested: stickerDialog.open()
            onSpeechRequested: speechDialog.open()
            onOpenPage: function (p) { window.page = p }
        }
        ColorPage {}
        MusicPage { id: musicPage; onImportRequested: importDialog.open() }
        ExportPage {}
        StartPage {
            onOpenRequested: guarded(function () { openDialog.open() })
            onGuard: function (action) { window.guarded(action) }
            onOpenDj: window.djMode = true
            onTourRequested: window.startTour()
        }
        DjPage { active: window.djMode }
        LivePage {
            active: window.liveMode
            onEditRequested: function (file) { app.importMedia([file]); window.setMode(0); app.showStart = false; window.page = 1 }
        }
    }
    TourOverlay {
        id: tour
        onGoTo: function (p) { window.djMode = p === 6; if (p !== 6) window.page = p }
        onFinished: { app.setTourDone(); window.setMode(0); window.page = 1 }
    }

    // ------------------------------------------------------------ Fußzeile
    footer: Rectangle {
        height: 46
        color: Theme.panel
        Rectangle { width: parent.width; height: 1; color: Theme.border }
        TabBar {
            id: tabs
            anchors.centerIn: parent
            visible: window.studioActive
            width: window.workspaces.length * 118
            currentIndex: {
                for (let i = 0; i < window.workspaces.length; ++i)
                    if (window.workspaces[i].page === window.page) return i
                return -1
            }
            Repeater {
                model: window.workspaces
                TabButton {
                    required property var modelData
                    text: modelData.text
                    icon.name: modelData.icon
                    onClicked: window.page = modelData.page
                }
            }
        }
        Label {
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.right: tabs.visible ? tabs.left : parent.horizontalCenter
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            text: window.liveMode ? live.status : window.djMode ? dj.status : app.status
            color: Theme.dim
        }
        Row {
            anchors.right: parent.right
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            Row {
                visible: app.working
                spacing: 8
                anchors.verticalCenter: parent.verticalCenter
                Label { text: app.workLabel; color: Theme.text; anchors.verticalCenter: parent.verticalCenter }
                ProgressBar { width: 120; value: app.workProgress; anchors.verticalCenter: parent.verticalCenter }
                IconButton { iconName: "close"; tip: qsTr("Abbrechen"); onClicked: app.cancelWork() }
            }
            Row {
                visible: app.recording
                spacing: 5
                anchors.verticalCenter: parent.verticalCenter
                Rectangle {
                    width: 9; height: 9; radius: 4.5; color: Theme.danger
                    anchors.verticalCenter: parent.verticalCenter
                    SequentialAnimation on opacity { running: app.recording; loops: Animation.Infinite; NumberAnimation { to: 0.25; duration: 500 } NumberAnimation { to: 1; duration: 500 } }
                }
                Label { text: qsTr("Aufnahme"); color: Theme.danger }
            }
            Label {
                visible: app.isAdmin && !app.simulateFree && app.previewMs > 0
                text: qsTr("Vorschau %1 ms").arg(Math.round(app.previewMs))
                color: Theme.faint
            }
            Label { text: "v" + Qt.application.version; color: Theme.faint }
        }
    }
}
