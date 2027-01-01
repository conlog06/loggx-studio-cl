// Prüft die Logik hinter der Oberfläche (AppController) ohne Fenster:
// Import, Schnitt, Undo/Redo, Speichern/Laden, Wiedergabe und Export.
#include <cmath>

#include <QFile>

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "TitleRenderer.h"

#include "AppController.h"
#include "Bridge.h"
#include "GpuGl.h"
#include "MicRecorder.h"
#include "ModelManager.h"
#include "CrashReport.h"
#include "DjController.h"
#include "DjVideoMix.h"
#include "VideoRecorder.h"
#include "LiveStreamer.h"
#include "LiveStudio.h"
#include "loggx/media/LiveOutput.h"
#include "DjMidi.h"
#include "Updater.h"
#include <QCryptographicHash>
#include <cstdlib>
#include "check.h"

using namespace loggx;

namespace {

bool makeSource(const QString& path) {
    ExportSettings s;
    s.path = path.toStdString();
    s.width = 320;
    s.height = 180;
    s.fpsNum = 25;
    Exporter e;
    if (!e.open(s)) return false;
    std::vector<std::uint8_t> image(320u * 180 * 4, 200);
    std::vector<float> audio(1920 * 2, 0.1f);
    for (int i = 0; i < 100; ++i) {   // 4 Sekunden
        if (!e.writeVideoFrame(image.data()) || !e.writeAudio(audio.data(), 1920)) return false;
    }
    return e.finish();
}

template <typename Pred>
bool waitFor(Pred pred, int ms) {
    QElapsedTimer timer;
    timer.start();
    while (!pred() && timer.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return pred();
}

}  // namespace

void installCrashTrace();
void enterGuiApartment();

int main(int argc, char** argv) {
    installCrashTrace();
    if (argc > 1 && std::string(argv[1]) == "--live-probe") {   // Diagnose auf den Bau-Rechnern: TLS zu den Plattformen, Encoder
        loggx::LiveEncoder enc;
        std::string e;
        std::printf("Encoder: %s\n", enc.open({}, &e) ? enc.encoderName().c_str() : e.c_str());
        for (const char* host : {"a.rtmps.youtube.com", "live-api-s.facebook.com"}) {
            std::string why;
            std::printf("TLS %s: %s\n", host, loggx::liveTlsProbe(host, 443, &why) ? "ok" : why.c_str());
        }
        return 0;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication qapp(argc, argv);
    QStandardPaths::setTestModeEnabled(true);   // Autosave nicht im echten Profil
    QCoreApplication::setOrganizationName(QStringLiteral("LoggX-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("test_app"));
    QSettings().clear();
    QDir(AppController::autosaveDir()).removeRecursively();
    QTemporaryDir dir;
    const QString source = dir.filePath("quelle.mp4");
    CHECK(makeSource(source));

    AppController app;
    int frames = 0;
    QObject::connect(&app, &AppController::frameReady, [&](const QImage& image) {
        if (!image.isNull()) ++frames;
    });

    // Import: einmal zählt, doppelt und kaputt nicht.
    app.importMedia({QUrl::fromLocalFile(source), QUrl::fromLocalFile(source),
                     QUrl::fromLocalFile(dir.filePath("fehlt.mp4"))});
    CHECK(app.assets().size() == 1);
    CHECK(app.dirty());
    const QString asset = app.assets().first().toMap().value("id").toString();

    CHECK(app.addAssetToTimeline(asset));
    CHECK(std::abs(app.duration() - 4.0) < 0.2);

    // Plugins: Suche (Test-Plugins über CLAP_PATH), Effekt einsetzen, Instrument wählen
    {
        qputenv("CLAP_PATH", QByteArray(LOGGX_TEST_PLUGDIR));
        CHECK(app.scanPluginsNow());
        CHECK(waitFor([&] { return !app.working(); }, 20000));
        const QStringList choices = app.instrumentChoices();
        const int builtIn = app.instrumentNames().size();
        int synthChoice = -1;
        for (int i = builtIn; i < choices.size(); ++i)
            if (choices[i].startsWith("LX Test Synth (CLAP)")) synthChoice = i;
        CHECK(synthChoice >= builtIn);
        bool gain = false;
        for (const auto& v : app.availablePlugins()) gain = gain || v.toMap().value("name").toString() == "LX Test Gain";
        CHECK(gain);
        int instTrack = -1;
        for (int i = 0; i < static_cast<int>(app.project().tracks.size()); ++i)
            if (app.project().tracks[static_cast<std::size_t>(i)].kind == loggx::TrackKind::Instrument) instTrack = i;
        if (instTrack >= 0) {
            CHECK(app.setInstrumentChoice(instTrack, synthChoice));
            CHECK(app.instrumentChoice(instTrack) == synthChoice && !app.instrumentPluginUid(instTrack).isEmpty());
            CHECK(app.pluginError(app.instrumentPluginUid(instTrack)).isEmpty());
            CHECK(app.setInstrumentChoice(instTrack, 0) && app.instrumentPluginUid(instTrack).isEmpty());
            app.undo();
            CHECK(!app.instrumentPluginUid(instTrack).isEmpty());
            app.undo();
        }
    }

    // Eigene Vorlagen: speichern (mit Medien + Vorschau), als Paket teilen, einlesen
    {
        for (const auto& t : app.templates()) app.deleteTemplate(t.toMap().value("dir").toString());
        CHECK(app.saveAsTemplate(QStringLiteral("Intro / Logo"), QStringLiteral("Test"), QStringLiteral("Constantin")));
        const auto list = app.templates();
        CHECK(list.size() == 1);
        const QVariantMap t = list.first().toMap();
        const QString tdir = t.value("dir").toString();
        CHECK(t.value("name").toString() == "Intro / Logo" && !t.value("preview").toString().isEmpty());
        CHECK(QDir(tdir + "/media").entryList(QDir::Files).size() == 1);
        const QString pack = dir.filePath("vorlage.lxpack");
        CHECK(app.exportTemplate(tdir, QUrl::fromLocalFile(pack)));
        CHECK(app.deleteTemplate(tdir) && app.templates().isEmpty());
        CHECK(app.importTemplatePack(QUrl::fromLocalFile(pack)));
        CHECK(app.templates().size() == 1);
        const QString imported = app.templates().first().toMap().value("dir").toString();
        // Paket mit "../" im Pfad wird abgelehnt
        {
            QFile evil(dir.filePath("boese.lxpack"));
            CHECK(evil.open(QIODevice::WriteOnly));
            // gespeicherter ZIP-Eintrag "../boese.txt"
            const QByteArray name = "../boese.txt", data = "x";
            auto le16 = [](QByteArray& b, quint16 v) { b.append(char(v & 0xFF)).append(char(v >> 8)); };
            auto le32 = [&](QByteArray& b, quint32 v) { le16(b, quint16(v & 0xFFFF)), le16(b, quint16(v >> 16)); };
            QByteArray z;
            le32(z, 0x04034b50), le16(z, 20), le16(z, 0), le16(z, 0), le16(z, 0), le16(z, 0), le32(z, 0x8cdc1683), le32(z, 1), le32(z, 1),
                le16(z, quint16(name.size())), le16(z, 0);
            z += name + data;
            const quint32 cd = quint32(z.size());
            le32(z, 0x02014b50), le16(z, 20), le16(z, 20), le16(z, 0), le16(z, 0), le16(z, 0), le16(z, 0), le32(z, 0x8cdc1683), le32(z, 1), le32(z, 1),
                le16(z, quint16(name.size())), le16(z, 0), le16(z, 0), le16(z, 0), le16(z, 0), le32(z, 0), le32(z, 0);
            z += name;
            const quint32 cdSize = quint32(z.size()) - cd;
            le32(z, 0x06054b50), le16(z, 0), le16(z, 0), le16(z, 1), le16(z, 1), le32(z, cdSize), le32(z, cd), le16(z, 0);
            evil.write(z);
        }
        CHECK(!app.importTemplatePack(QUrl::fromLocalFile(dir.filePath("boese.lxpack"))));
        CHECK(app.templates().size() == 1);
        // Marktplatz (lokal statt GitHub): Index laden, installieren, Prüfsumme, einreichen
        {
            const QString mdir = dir.filePath("markt");
            QDir().mkpath(mdir);
            CHECK(QFile::copy(pack, mdir + "/intro.lxpack"));
            QFile pf(pack);
            CHECK(pf.open(QIODevice::ReadOnly));
            const QString sha = QString::fromLatin1(QCryptographicHash::hash(pf.readAll(), QCryptographicHash::Sha256).toHex());
            auto writeIndex = [&](const QString& hash) {
                QFile idx(mdir + "/index.json");
                CHECK(idx.open(QIODevice::WriteOnly));
                idx.write(QStringLiteral(R"({"version":1,"items":[{"id":"intro","name":"Markt-Intro","author":"Test","format":"1920×1080","bytes":1,"sha256":"%1","preview":""},{"id":"../boese","name":"x"}]})")
                              .arg(hash).toUtf8());
            };
            writeIndex(QStringLiteral("00"));
            app.setMarketBase(QUrl::fromLocalFile(mdir).toString() + "/");
            app.refreshMarket();
            CHECK(waitFor([&] { return app.marketState() == 2 || app.marketState() == 3; }, 10000));
            CHECK(app.marketState() == 2 && app.marketItems().size() == 1);   // unsichere id verworfen
            // falsche Prüfsumme → nicht installiert
            CHECK(app.installMarketItem("intro"));
            CHECK(waitFor([&] { return app.marketBusy().isEmpty(); }, 10000));
            CHECK(app.templates().size() == 1);
            writeIndex(sha);
            app.refreshMarket();
            CHECK(waitFor([&] { return app.marketState() == 2; }, 10000));
            CHECK(!app.marketItems().first().toMap().value("installed").toBool());
            CHECK(app.installMarketItem("intro"));
            CHECK(waitFor([&] { return app.marketBusy().isEmpty(); }, 10000));
            CHECK(app.templates().size() == 2);
            CHECK(app.marketItems().first().toMap().value("installed").toBool());
            QString marketDir;
            for (const auto& t : app.templates())
                if (t.toMap().value("marketId").toString() == "intro") marketDir = t.toMap().value("dir").toString();
            CHECK(!marketDir.isEmpty() && QFileInfo::exists(marketDir + "/project.loggx"));
            CHECK(app.deleteTemplate(marketDir));
            // Einreichen legt ein ZIP an (ohne Browser)
            const QString zip = app.submitTemplate(imported, false);
            CHECK(zip.endsWith(".zip") && QFileInfo(zip).size() > 100);
            QFile::remove(zip);
        }
        // Neues Projekt aus der Vorlage: Medien zeigen in den Vorlagenordner
        CHECK(app.newFromUserTemplate(imported));
        CHECK(app.project().assets.size() == 1 && QFileInfo::exists(QString::fromStdString(app.project().assets[0].path)));
        CHECK(QString::fromStdString(app.project().assets[0].path).startsWith(imported));
        CHECK(std::abs(app.duration() - 4.0) < 0.2);
        app.newProject();
        app.importMedia({QUrl::fromLocalFile(source)});
        CHECK(app.addAssetToTimeline(app.assets().first().toMap().value("id").toString()));
    }
    CHECK(!app.selectedClipId().isEmpty());
    const QString first = app.selectedClipId();
    // Solange die Datei benutzt wird, lässt sie sich nicht entfernen.
    CHECK(!app.removeAsset(asset));

    // Teilen am Abspielkopf, dann Undo/Redo.
    app.seek(2.0);
    CHECK(std::abs(app.position() - 2.0) < 1e-6);
    app.splitAtPlayhead();
    std::size_t clips = 0;
    for (const auto& t : app.project().tracks) clips += t.clips.size();
    CHECK(clips == 2);
    app.undo();
    clips = 0;
    for (const auto& t : app.project().tracks) clips += t.clips.size();
    CHECK(clips == 1);
    CHECK(app.canRedo());
    app.redo();
    CHECK(app.project().findClip(first.toStdString())->duration == 2 * kSecond);

    // Ein Reglerzug mit vielen Zwischenwerten ist ein einziger Undo-Schritt.
    app.setSelectedClipId(first);
    app.beginInteractive();
    for (int db = -1; db >= -12; --db) app.setClipProperty("gainDb", db);
    app.endInteractive();
    CHECK(std::abs(app.clip().value("gainDb").toDouble() + 12.0) < 0.01);
    app.undo();
    CHECK(std::abs(app.clip().value("gainDb").toDouble()) < 0.01);
    app.redo();

    app.setClipProperty("maskShape", 2);
    app.setClipProperty("pitch", 5);
    CHECK(app.clip().value("maskShape").toInt() == 2);
    CHECK(app.clip().value("pitch").toDouble() == 5.0);

    // Ziehen in der Timeline: Überlappung abgelehnt, freie Stelle angenommen.
    const QString track = QString::fromStdString(app.project().tracks[1].id);
    app.beginInteractive();
    CHECK(!app.moveClipLive(first, track, 1 * kSecond));
    CHECK(app.moveClipLive(first, track, 10 * kSecond));
    app.endInteractive();
    CHECK(std::abs(app.duration() - 12.0) < 0.01);
    app.undo();
    CHECK(std::abs(app.duration() - 4.0) < 0.2);

    // Löschen mit Lücke schließen.
    app.deleteSelected(true);
    CHECK(app.selectedClipId().isEmpty());
    CHECK(std::abs(app.duration() - 2.0) < 0.2);
    app.undo();

    // Speichern und wieder laden.
    CHECK(!app.saveProject());   // noch kein Dateiname
    const QString file = dir.filePath("film");
    CHECK(app.saveProjectAs(QUrl::fromLocalFile(file)));
    CHECK(app.filePath().endsWith(".loggx"));
    CHECK(!app.dirty());
    const double savedDuration = app.duration();
    app.newProject();
    CHECK(app.duration() == 0.0 && app.assets().isEmpty() && !app.canUndo());
    CHECK(!app.openProject(QUrl::fromLocalFile(dir.filePath("gibt-es-nicht.loggx"))));
    CHECK(app.openProject(QUrl::fromLocalFile(file + ".loggx")));
    CHECK(app.duration() == savedDuration && !app.dirty());

    // Vorschau liefert Bilder.
    app.seek(1.0);
    CHECK(waitFor([&] { return frames > 0; }, 5000));

    // Wiedergabe läuft etwa in Echtzeit und hält am Ende an.
    app.seek(0);
    QElapsedTimer wall;
    wall.start();
    app.play();
    CHECK(app.playing());
    waitFor([] { return false; }, 600);
    // Nie schneller als die echte Zeit; langsamer nur um die Startzeit des
    // Audiogeräts (auf ausgelasteten Testrechnern großzügig bemessen).
    CHECK(app.position() > 0.1 && app.position() <= wall.elapsed() / 1000.0 + 0.05);
    app.seek(app.duration() - 0.2);
    CHECK(waitFor([&] { return !app.playing(); }, 3000));
    CHECK(std::abs(app.position() - app.duration()) < 1e-6);

    // Export im Hintergrund.
    const QString output = dir.filePath("export.mp4");
    app.exportVideo(QUrl::fromLocalFile(output), 320, 180);
    CHECK(app.exporting());
    CHECK(waitFor([&] { return !app.exporting(); }, 60000));
    MediaAsset exported;
    CHECK(probeMedia(output.toStdString(), exported));
    CHECK(exported.hasVideo && exported.hasAudio && exported.width == 320);
    CHECK(std::abs(exported.duration / 1e6 - app.duration()) < 0.2);

    // Bildgenaues Springen ohne Drift, auch bei 30 fps (33,333… ms pro Bild).
    app.seek(0);
    for (int i = 0; i < 45; ++i) app.stepFrames(1);
    CHECK(app.timecode(app.position()) == QStringLiteral("00:00:01:15"));
    app.stepFrames(-15);
    CHECK(app.timecode(app.position()) == QStringLiteral("00:00:01:00"));
    // ---- MVP: Keyframes über den Controller
    app.newProject();
    app.importMedia({QUrl::fromLocalFile(source)});
    const QString a2 = app.assets().first().toMap().value("id").toString();
    CHECK(app.addAssetToTimeline(a2));
    const QString vc = app.selectedClipId();
    app.seek(0);
    app.toggleKeyframe("opacity");                 // Keyframe bei 0 s mit Wert 1
    CHECK(app.clip().value("keyed").toMap().value("opacity").toBool());
    app.seek(2.0);
    app.setClipProperty("opacity", 0.0);           // setzt automatisch Keyframe bei 2 s
    app.seek(1.0);
    CHECK(std::abs(app.clip().value("opacity").toDouble() - 0.5) < 0.02);
    app.jumpToKeyframe(1);
    CHECK(std::abs(app.position() - 2.0) < 0.01);
    CHECK(app.clip().value("keyHere").toMap().value("opacity").toBool());
    app.toggleKeyframe("opacity");                 // entfernt den bei 2 s
    app.seek(1.5);
    CHECK(std::abs(app.clip().value("opacity").toDouble() - 1.0) < 1e-6);

    // Transformation, Farbe, Effekte, Blenden
    app.setClipProperty("scale", 0.5);
    app.setClipProperty("saturation", 0.0);
    app.setClipProperty("chromaKey", 1);
    app.setClipProperty("fadeIn", 0.5);
    CHECK(app.clip().value("scale").toDouble() == 0.5);
    CHECK(app.clip().value("saturation").toDouble() == 0.0 && !app.clip().value("colorNeutral").toBool());
    CHECK(app.clip().value("chromaKey").toBool());
    CHECK(std::abs(app.clip().value("fadeIn").toDouble() - 0.5) < 1e-6);
    app.resetColor();
    CHECK(app.clip().value("colorNeutral").toBool());
    // LUT: ungültige Datei wird abgelehnt.
    QFile bad(dir.filePath("kaputt.cube"));
    CHECK(bad.open(QIODevice::WriteOnly) && bad.write("LUT_3D_SIZE 2\n0 0 0\n") > 0);
    bad.close();
    CHECK(!app.setLut(QUrl::fromLocalFile(dir.filePath("kaputt.cube"))));
    QFile good(dir.filePath("gut.cube"));
    CHECK(good.open(QIODevice::WriteOnly));
    good.write("LUT_3D_SIZE 2\n");
    for (int b = 0; b < 2; ++b)
        for (int g = 0; g < 2; ++g)
            for (int r = 0; r < 2; ++r) good.write(QStringLiteral("%1 %2 %3\n").arg(r).arg(g).arg(b).toUtf8());
    good.close();
    CHECK(app.setLut(QUrl::fromLocalFile(dir.filePath("gut.cube"))));
    CHECK(app.clip().value("lutName").toString() == "gut.cube");

    // Titel mit echter Schrift: Text muss sichtbare Pixel erzeugen.
    app.seek(0);
    CHECK(app.addTitle());
    CHECK(app.clip().value("isTitle").toBool());
    app.setTitleText("LoggX");
    app.setTitleColor(QColor(255, 0, 0));
    CHECK(app.clip().value("text").toString() == "LoggX");
    {
        Title t;
        t.text = "LoggX";
        t.color = 0xFFFF0000;
        std::vector<std::uint8_t> px(320u * 180 * 4, 0);
        qtTitleRasterizer()(t, 320, 180, px);
        int red = 0;
        for (std::size_t i = 0; i < px.size(); i += 4)
            if (px[i + 3] > 200 && px[i] > 200 && px[i + 1] < 60) ++red;
        CHECK(red > 200);
    }

    // MIDI: Clip anlegen, Noten setzen/ändern/löschen, Instrument wählen.
    app.seek(0);
    CHECK(app.addMidiClip());
    const QString midi = app.selectedClipId();
    CHECK(app.clip().value("isMidi").toBool());
    loggx::Note n;
    n.pitch = 64;
    n.start = 0;
    n.length = 500000;
    CHECK(app.addNote(midi, n) == 0);
    n.pitch = 67;
    CHECK(app.updateNote(midi, 0, n));
    CHECK(app.project().findClip(midi.toStdString())->notes.at(0).pitch == 67);
    CHECK(app.addNote(midi, n) == 1);
    CHECK(app.removeNote(midi, 1));
    CHECK(!app.removeNote(midi, 5));
    const int instTrack = app.clip().value("trackIndex").toInt();
    app.setTrackProperty(instTrack, "instrument", 6);
    app.setTrackProperty(instTrack, "pan", -0.5);
    app.setTrackProperty(instTrack, "reverb", 0.4);
    const QVariantMap trackInfo = app.tracks().at(instTrack).toMap();
    CHECK(trackInfo.value("instrument").toInt() == 6 && trackInfo.value("pan").toDouble() == -0.5);
    CHECK(trackInfo.value("reverb").toDouble() == 0.4);
    app.setBpm(90);
    CHECK(app.bpm() == 90);
    app.setMasterGainDb(-6);
    CHECK(std::abs(app.masterGainDb() + 6) < 0.01);
    // Leere Spuren lassen sich entfernen, volle nicht.
    CHECK(!app.removeTrack(instTrack));
    app.addInstrumentTrack();
    CHECK(app.removeTrack(static_cast<int>(app.project().tracks.size()) - 1));
    // Rechtsklick-Funktionen: umbenennen, verschieben, volle Spur löschen (Undo)
    {
        const int before = static_cast<int>(app.project().tracks.size());
        CHECK(app.renameTrack(instTrack, QStringLiteral("  Lead  ")));
        CHECK(app.project().tracks[static_cast<std::size_t>(instTrack)].name == "Lead");
        CHECK(!app.renameTrack(instTrack, QStringLiteral("   ")));
        const std::string id = app.project().tracks[static_cast<std::size_t>(instTrack)].id;
        if (instTrack > 0) {
            CHECK(app.moveTrack(instTrack, -1));
            CHECK(app.project().tracks[static_cast<std::size_t>(instTrack - 1)].id == id);
            CHECK(app.moveTrack(instTrack - 1, 1));
        }
        CHECK(!app.moveTrack(before - 1, 1));
        CHECK(!app.project().tracks[static_cast<std::size_t>(instTrack)].clips.empty());
        CHECK(app.deleteTrack(instTrack));
        CHECK(static_cast<int>(app.project().tracks.size()) == before - 1);
        app.undo();
        CHECK(static_cast<int>(app.project().tracks.size()) == before);
        CHECK(app.project().tracks[static_cast<std::size_t>(instTrack)].id == id);
    }

    // Export mit Titel und Instrument (H.265, falls vorhanden – sonst H.264).
    const QString out2 = dir.filePath("mvp.mp4");
    app.exportVideo(QUrl::fromLocalFile(out2), 320, 180, 0, 2);
    CHECK(waitFor([&] { return !app.exporting(); }, 60000));
    MediaAsset mvpOut;
    CHECK(probeMedia(out2.toStdString(), mvpOut) && mvpOut.hasAudio);

    // Automatisch sichern und nach "Absturz" wiederherstellen.
    CHECK(app.dirty());
    CHECK(app.autosaveNow());
    {
        AppController crashed;   // neuer Start: findet die Notfallkopie
        CHECK(crashed.recoveryAvailable());
        CHECK(crashed.recoverAutosave());
        CHECK(crashed.project().findClip(midi.toStdString()) != nullptr);
        CHECK(crashed.dirty() && !crashed.recoveryAvailable());
        crashed.discardRecovery();
    }
    {
        AppController clean;
        CHECK(!clean.recoveryAvailable());
    }

    CHECK(app.timecode(61.5) == QStringLiteral("00:01:01:15"));

    // ------------------------------------- Grafikkarte: gleiches Bild wie die CPU
    {
        const QString gpu = initGpuRendering();
        std::printf("GPU: %s\n", gpu.isEmpty() ? "keine (CPU)" : qPrintable(gpu));
        if (!qEnvironmentVariableIsEmpty("LOGGX_TEST_GPU")) CHECK(!gpu.isEmpty());
        if (!gpu.isEmpty()) {
            // Testbild mit Kanten, Verläufen und Farben (ein graues Video prüft zu wenig)
            QImage pattern(800, 450, QImage::Format_RGBA8888);
            for (int y = 0; y < pattern.height(); ++y)
                for (int x = 0; x < pattern.width(); ++x)
                    pattern.setPixelColor(x, y, ((x / 40 + y / 40) % 2) ? QColor(230, 60 + y / 3, 40) : QColor(x * 255 / 800, 200, 255 - y / 2));
            const QString patternPath = dir.filePath("muster.png");
            CHECK(pattern.save(patternPath));
            loggx::MediaAsset media;
            CHECK(loggx::probeMedia(patternPath.toStdString(), media));
            auto check = [&](const char* name, const std::function<void(loggx::Project&, loggx::Clip&)>& setup, double maxMean) {
                loggx::Project p = loggx::Project::createDefault();
                p.width = 640;
                p.height = 360;
                const std::string a = p.addAsset(media);
                const std::string c = p.addClip(p.tracks[1].id, a, 0);
                setup(p, *p.findClip(c));
                auto shared = std::make_shared<const loggx::Project>(p);
                std::vector<std::uint8_t> cpu, gpuImg;
                loggx::setGpuRendering(false);
                {
                    loggx::Compositor comp;
                    comp.setTitleRasterizer(qtTitleRasterizer());
                    comp.setProject(shared);
                    comp.render(1'000'000, 640, 360, cpu);
                }
                loggx::setGpuRendering(true);
                loggx::Compositor comp;
                comp.setTitleRasterizer(qtTitleRasterizer());
                comp.setProject(shared);
                QElapsedTimer t;
                t.start();
                for (int i = 0; i < 3; ++i) comp.render(1'000'000, 640, 360, gpuImg);
                CHECK(!comp.gpuName().empty());
                double mean = 0;
                int worst = 0;
                for (std::size_t i = 0; i < cpu.size(); ++i) {
                    const int d = std::abs(static_cast<int>(cpu[i]) - static_cast<int>(gpuImg[i]));
                    mean += d;
                    worst = std::max(worst, d);
                }
                mean /= static_cast<double>(cpu.size());
                std::printf("  GPU = CPU? %-24s mittlere Abweichung %.2f, größte %d\n", name, mean, worst);
                if (!qEnvironmentVariableIsEmpty("LOGGX_GPU_DUMP")) {
                    QImage(cpu.data(), 640, 360, QImage::Format_RGBA8888).save(QStringLiteral("/tmp/gpu_%1_cpu.png").arg(QString::fromUtf8(name).left(5)));
                    QImage(gpuImg.data(), 640, 360, QImage::Format_RGBA8888).save(QStringLiteral("/tmp/gpu_%1_gpu.png").arg(QString::fromUtf8(name).left(5)));
                }
                CHECK(mean < maxMean);
            };
            check("schlicht", [](loggx::Project&, loggx::Clip&) {}, 0.6);
            check("Farbkorrektur", [](loggx::Project&, loggx::Clip& c) {
                c.color.exposure = 0.4; c.color.contrast = 1.3; c.color.saturation = 1.4; c.color.temperature = 0.3; c.color.gamma = 1.2;
            }, 1.2);
            check("Zoom + Drehung", [](loggx::Project&, loggx::Clip& c) { c.scale = 1.37; c.rotation = 12; c.x = 0.05; }, 1.5);
            check("Unschärfe", [](loggx::Project&, loggx::Clip& c) { c.fx.blur = 0.03; }, 2.5);
            check("Maske + Deckkraft", [](loggx::Project&, loggx::Clip& c) {
                c.mask.shape = loggx::MaskShape::Ellipse; c.mask.w = 0.6; c.mask.h = 0.5; c.mask.feather = 0.1; c.opacity = 0.7;
            }, 1.0);
            check("Titel darüber", [](loggx::Project& p, loggx::Clip&) {
                const std::string id = p.addTitleClip(p.tracks[0].id, 0, "GPU Test");
                p.findClip(id)->title.outline = 0.15;
                p.findClip(id)->fadeIn = 0;
            }, 0.8);
            check("Reframe-Hintergrund", [](loggx::Project& p, loggx::Clip& c) {
                loggx::ReframeResult r;
                r.scale = 1.0;
                r.fillScale = 2.0;
                (void)c;
                loggx::applyReframe(p, p.tracks[1].clips[0].id, r);
            }, 2.5);
            // Alle Effekte (mit RHI-Backend auf der GPU, sonst CPU-Rückfall)
            {
                QFile cube(dir.filePath("warm.cube"));
                CHECK(cube.open(QIODevice::WriteOnly));
                cube.write("LUT_3D_SIZE 2\n0 0 0.1\n1 0.1 0\n0 0.9 0.1\n1 1 0\n0.1 0 0.9\n1 0 1\n0 1 1\n1 1 0.9\n");
            }
            const std::string cubePath = dir.filePath("warm.cube").toStdString();
            check("LUT", [&](loggx::Project&, loggx::Clip& c) { c.color.lutPath = cubePath; c.color.lutMix = 0.8; c.color.saturation = 1.2; }, 1.5);
            check("Chroma Key", [](loggx::Project&, loggx::Clip& c) { c.fx.chromaKey = true; c.fx.keyR = 0.9; c.fx.keyG = 0.25; c.fx.keyB = 0.15; c.fx.keyTolerance = 0.25; }, 1.5);
            check("Spiegeln + Verpixeln", [](loggx::Project&, loggx::Clip& c) { c.fx.mirrorH = true; c.fx.mirrorV = true; c.fx.pixelate = 0.3; }, 1.5);
            check("Schärfen", [](loggx::Project&, loggx::Clip& c) { c.fx.sharpen = 0.7; }, 2.0);
            check("Leuchten", [](loggx::Project&, loggx::Clip& c) { c.fx.glow = 0.8; }, 2.0);
            check("Farbversatz + Sepia", [](loggx::Project&, loggx::Clip& c) { c.fx.rgbSplit = 0.5; c.fx.sepia = 0.6; }, 1.5);
            check("Negativ + Vignette", [](loggx::Project&, loggx::Clip& c) { c.fx.invert = true; c.fx.vignette = 0.7; }, 1.5);
            check("Korn (Zufall)", [](loggx::Project&, loggx::Clip& c) { c.fx.grain = 0.4; c.fx.blur = 0.01; }, 12.0);
            // Übergänge in der Mitte
            for (int ty = 1; ty < loggx::kTransitionCount; ++ty) {
                const auto type = static_cast<loggx::TransitionType>(ty);
                check(loggx::transitionName(type), [&, type](loggx::Project& p, loggx::Clip& c) {
                    c.duration = 1'000'000;
                    loggx::Clip b = c;
                    b.id = "c" + std::to_string(p.nextId++);
                    b.start = 1'000'000;
                    b.in = 0;
                    b.color.exposure = -1.0;   // B sichtbar anders
                    b.fx.mirrorH = true;
                    b.transition = type;
                    b.transitionDuration = 800'000;
                    p.tracks[1].clips.push_back(b);
                }, 2.5);
            }
        }
    }

    // ------------------------------------- Untertitel: SRT laden, Stil, speichern, Rückgängig
    {
        AppController v;
        v.newFromTemplate(false, 1080, 1920, 30, 120);
        QFile srt(dir.filePath("in.srt"));
        CHECK(srt.open(QIODevice::WriteOnly));
        srt.write("1\r\n00:00:00,500 --> 00:00:02,000\r\nHallo Welt\r\n\r\n2\r\n00:00:02,000 --> 00:00:03,250\r\nZweite Zeile\r\n\r\n");
        srt.close();
        CHECK(v.importSubtitles(srt.fileName(), 0));
        CHECK(v.subtitleCount() == 2);
        CHECK(v.project().tracks.front().name == "Untertitel");
        CHECK(v.restyleSubtitles(1));
        CHECK(v.subtitleCount() == 2);
        const auto& first = v.project().tracks.front().clips.front();
        CHECK(first.title.outline > 0 && first.start == 500'000 && first.title.text == "Hallo Welt");
        const QString out = dir.filePath("out.srt");
        CHECK(v.exportSubtitles(out));
        QFile o(out);
        CHECK(o.open(QIODevice::ReadOnly));
        const QByteArray text = o.readAll();
        CHECK(text.contains("00:00:00,500 --> 00:00:02,000") && text.contains("Zweite Zeile"));
        v.undo();
        v.undo();
        CHECK(v.subtitleCount() == 0);
        // Multicam nach Sprecher: zwei Kameras, A spricht 0–5 s, B 5–10 s (Übersprechen −12 dB)
        {
            auto cam = [&](const QString& path, bool isA) {
                loggx::ExportSettings es;
                es.path = path.toStdString();
                es.width = 320;
                es.height = 180;
                es.fpsNum = 25;
                loggx::Exporter e;
                if (!e.open(es)) return false;
                std::vector<std::uint8_t> img(320u * 180 * 4, 255);
                for (std::size_t i = 0; i < img.size(); i += 4) img[i + (isA ? 2 : 0)] = 0;
                std::uint32_t seed = 3;
                for (int f = 0; f < 250; ++f) {
                    std::vector<float> au(1920 * 2);
                    for (int k = 0; k < 1920; ++k) {
                        const double t = (f * 1920 + k) / 48000.0;
                        const bool aSpeaks = t < 5.0, syl = std::fmod(t, 0.4) < 0.28;
                        const double near = (aSpeaks == isA) ? 1.0 : 0.25;
                        // Silben mit eigenem Klang je Sprecher, dazu gemeinsames Rauschen (für die Synchronisierung)
                        seed = seed * 1664525u + 1013904223u;
                        const double v = (syl ? 0.25 * near * std::sin(2 * 3.14159265 * (aSpeaks ? 180 : 230) * t) : 0.0)
                                         + 0.004 * ((seed >> 9) / 8388608.0 - 1.0);
                        au[static_cast<std::size_t>(k) * 2] = au[static_cast<std::size_t>(k) * 2 + 1] = static_cast<float>(v);
                    }
                    if (!e.writeVideoFrame(img.data()) || !e.writeAudio(au.data(), 1920)) return false;
                }
                return e.finish();
            };
            const QString ca = dir.filePath("camA.mp4"), cb = dir.filePath("camB.mp4");
            CHECK(cam(ca, true) && cam(cb, false));
            AppController q;
            q.newFromTemplate(false, 1280, 720, 25, 120);
            q.importMedia({QUrl::fromLocalFile(ca), QUrl::fromLocalFile(cb)});
            CHECK(waitFor([&] { return q.assets().size() == 2; }, 10000));
            QStringList ids;
            for (const QVariant& v : q.assets()) ids << v.toMap().value("id").toString();
            CHECK(q.createMulticam(ids));
            CHECK(waitFor([&] { return !q.working() && !q.project().multicams.empty(); }, 30000));
            CHECK(q.multicamAngleNames().size() == 2);
            CHECK(q.autoSwitchMulticam(2.0, -1));
            CHECK(waitFor([&] { return !q.working(); }, 30000));
            const auto* g = q.project().multicams.empty() ? nullptr : &q.project().multicams.front();
            const auto* pt = g ? q.project().findTrack(g->programTrack) : nullptr;
            QStringList shots;
            if (pt)
                for (const auto& c : pt->clips) shots << QStringLiteral("%1@%2").arg(c.angle).arg(c.start / 1e6, 0, 'f', 1);
            std::printf("Sprecher-Multicam: %s (%s)\n", qPrintable(shots.join(", ")), qPrintable(q.status()));
            CHECK(pt && pt->clips.size() == 2 && pt->clips[0].angle == 0 && pt->clips[1].angle == 1 &&
                  std::abs(pt->clips[1].start / 1e6 - 5.0) < 0.4);
            // Proxys für alle Videos (HD nur auf Wunsch)
            CHECK(q.createProxies(false) == 0);
            CHECK(q.createProxies(true) == 2);
            CHECK(waitFor([&] { return !q.working(); }, 60000));
            int proxies = 0;
            for (const auto& a : q.project().assets) proxies += !a.proxy.empty() && QFile::exists(QString::fromStdString(a.proxy)) ? 1 : 0;
            std::printf("Proxys: %d (%s)\n", proxies, qPrintable(q.status()));
            CHECK(proxies == 2);
            q.deleteProxies();
            for (const auto& a : q.project().assets) CHECK(a.proxy.empty());
            q.discardRecovery();
        }
        // Aufnahme: Bilder einspeisen wie von Bildschirm und Webcam, auf die Timeline legen
        {
            QElapsedTimer clock;
            clock.start();
            VideoRecorder scr(dir.filePath("bild.mkv"), 30, clock), cam(dir.filePath("cam.mkv"), 30, clock);
            scr.start();
            cam.start();
            int n = 0;
            QTimer feed;
            QObject::connect(&feed, &QTimer::timeout, [&] {
                QImage im(641, 361, QImage::Format_RGB32);   // ungerade Größe wie bei manchen Fenstern
                im.fill(QColor::fromHsv((n * 7) % 360, 200, 220));
                scr.push(im);
                if (n > 10) cam.push(im.scaled(320, 240));
                ++n;
            });
            feed.start(40);
            waitFor([&] { return clock.elapsed() > 2500; }, 5000);
            scr.finish();
            cam.finish();
            loggx::MediaAsset a;
            CHECK(scr.error().isEmpty() && loggx::probeMedia(scr.path().toStdString(), a));
            std::printf("Aufnahme: %dx%d %.2f s, Webcam ab %.2f s\n", a.width, a.height, a.duration / 1e6, cam.startSeconds());
            CHECK(a.width == 640 && a.height == 360 && std::abs(a.duration / 1e6 - (2.5 - scr.startSeconds())) < 0.25);
            AppController q;
            q.newFromTemplate(false, 1280, 720, 30, 120);
            CHECK(q.placeCaptured({{scr.path(), scr.startSeconds(), 0}, {cam.path(), cam.startSeconds(), 1}}, 1'000'000) == 2);
            const loggx::Clip *cs = nullptr, *cc = nullptr;
            std::size_t ts = 0, tc = 0;
            for (std::size_t t = 0; t < q.project().tracks.size(); ++t)
                for (const auto& c : q.project().tracks[t].clips) (c.scale < 0.5 ? cc : cs) = &c, (c.scale < 0.5 ? tc : ts) = t;
            CHECK(cs && cc && cs->start == 1'000'000 && tc < ts);   // Webcam liegt darüber
            if (cs && cc) CHECK(std::abs((cc->start - cs->start) / 1e6 - (cam.startSeconds() - scr.startSeconds())) < 0.01);
        }
        // Echte Bildschirmaufnahme (nur auf Wunsch: braucht Qt 6.5+ und einen Bildschirm)
        if (!qgetenv("LOGGX_CAPTURE_TEST").isEmpty()) {
            AppController q;
            q.newFromTemplate(false, 1280, 720, 30, 120);
            CHECK(q.captureScreens().size() >= 1);
            CHECK(q.startCapture(0, -1, false, 30) && q.capturing());
            waitFor([&] { return q.captureSeconds() > 3.0; }, 6000);
            q.stopCapture();
            std::printf("Bildschirm: %s, Länge %.2f s\n", qPrintable(q.status()), q.duration());
            CHECK(q.duration() > 2.0);
        }
        // Beispielprojekt, Warteschlange, Absturzbericht
        {
            AppController q;
            q.newSampleProject();
            CHECK(std::abs(q.duration() - 16.0) < 0.01 && !q.dirty() && q.project().tracks.size() >= 5);
            // Akkorde einfügen (neuer Clip), Arpeggio, Tonart
            {
                q.seek(0.0);
                q.setSelectedClipId(QString());
                const QVariantMap set{{"root", 9}, {"minor", true}, {"progression", 5}, {"beats", 4.0}, {"style", 0}, {"bass", false}};
                CHECK(q.chordPreview(set) == QString::fromUtf8("Am \u2013 F \u2013 C \u2013 G"));
                CHECK(q.insertChords(set));
                const loggx::Clip* mc = q.project().findClip(q.selectedClipId().toStdString());
                CHECK(mc && mc->notes.size() == 12);
                CHECK(q.arpeggiateSelected(4, 0.5, 2));
                mc = q.project().findClip(q.selectedClipId().toStdString());
                CHECK(mc && mc->notes.size() == 32);
                CHECK(q.snapNotesToKey(1, false));
                q.deleteSelected();
            }
            // Hochskalieren: Kantenbild klein rechnen, KI muss deutlich schärfere Kanten liefern als einfaches Vergrößern
            {
                const int W = 256, H = 192;
                auto pattern = [](double x, double y) {
                    const double r = std::hypot(x - 128, y - 96);
                    return r < 60 ? (static_cast<int>(r / 12) % 2 ? 230.0 : 30.0) : (x + 2 * y > 300 ? 200.0 : 90.0);
                };
                std::vector<std::uint8_t> full(W * H * 4), small(W / 4 * H / 4 * 4), fast, ai;
                for (int y = 0; y < H; ++y)
                    for (int x = 0; x < W; ++x) {
                        for (int c = 0; c < 3; ++c) full[(y * W + x) * 4 + c] = static_cast<std::uint8_t>(pattern(x, y));
                        full[(y * W + x) * 4 + 3] = 255;
                    }
                for (int y = 0; y < H / 4; ++y)
                    for (int x = 0; x < W / 4; ++x)
                        for (int c = 0; c < 4; ++c) {
                            int sum = 0;
                            for (int k = 0; k < 16; ++k) sum += full[((y * 4 + k / 4) * W + x * 4 + k % 4) * 4 + c];
                            small[(y * W / 4 + x) * 4 + c] = static_cast<std::uint8_t>(sum / 16);
                        }
                auto err = [&](const std::vector<std::uint8_t>& a) {
                    double s = 0;
                    for (std::size_t i = 0; i < full.size(); ++i) s += std::abs(a[i] - full[i]);
                    return s / static_cast<double>(full.size());
                };
                std::string why;
                CHECK(loggx::upscaleImage(small, W / 4, H / 4, W, H, false, fast, &why) && fast.size() == full.size());
                if (loggx::upscaleAiAvailable()) {
                    CHECK(loggx::upscaleImage(small, W / 4, H / 4, W, H, true, ai, &why) && ai.size() == full.size());
                    auto edges = [&](const std::vector<std::uint8_t>& a) {   // Sprünge über 60 Stufen von Pixel zu Pixel
                        int n = 0;
                        for (int y = 0; y < H; ++y)
                            for (int x = 1; x < W; ++x) n += std::abs(a[(y * W + x) * 4] - a[(y * W + x - 1) * 4]) > 60;
                        return n;
                    };
                    std::printf("Hochskalieren: Fehler schnell %.2f, KI %.2f; scharfe Kanten %d gegen %d (Original %d)\n", err(fast), err(ai), edges(fast), edges(ai), edges(full));
                    CHECK(err(ai) < 10.0 && edges(ai) > 2 * edges(fast) && edges(ai) > edges(full) / 4);
                    CHECK(loggx::upscaleImage(small, W / 4, H / 4, W / 2, H / 2, true, ai, &why) && ai.size() == full.size() / 4);
                }
            }
            // Videoclip hochskalieren (schnell): gleicher Ausschnitt, doppelte Größe, Ton dabei
            {
                AppController u;
                const QString src = dir.filePath("klein.mp4");
                loggx::ExportSettings es;
                es.path = src.toStdString();
                es.width = 160;
                es.height = 90;
                es.fpsNum = 25;
                loggx::Exporter ex;
                CHECK(ex.open(es));
                std::vector<std::uint8_t> px(160 * 90 * 4, 255);
                const std::vector<float> tone(1920 * 2, 0.2f);
                for (int f = 0; f < 50; ++f) {
                    for (std::size_t i = 0; i < px.size(); i += 4) px[i] = static_cast<std::uint8_t>(f * 5);
                    ex.writeVideoFrame(px.data());
                    ex.writeAudio(tone.data(), 1920);
                }
                CHECK(ex.finish());
                u.importMedia({QUrl::fromLocalFile(src)});
                CHECK(waitFor([&] { return !u.project().assets.empty(); }, 10000));
                CHECK(u.saveProjectAs(QUrl::fromLocalFile(dir.filePath("hoch.loggx"))));
                CHECK(u.addAssetToTimeline(QString::fromStdString(u.project().assets.front().id)));
                u.seek(1.0);
                u.splitAtPlayhead();
                QString second;
                for (const auto& t : u.project().tracks)
                    for (const auto& c : t.clips)
                        if (t.kind == loggx::TrackKind::Video && c.in > 500'000) second = QString::fromStdString(c.id);
                u.setSelectedClipId(second);
                CHECK(!second.isEmpty() && u.upscaleSelected(2, false));
                CHECK(waitFor([&] { return !u.working(); }, 60000));
                const loggx::Clip* uc = u.project().findClip(second.toStdString());
                const loggx::MediaAsset* ua = uc ? u.project().findAsset(uc->assetId) : nullptr;
                CHECK(ua && ua->width == 320 && ua->height == 180 && ua->hasAudio && uc->in == 0);
                if (ua) {
                    std::printf("Hochskalieren: %s, %.2f s\n", qPrintable(u.status()), ua->duration / 1e6);
                    CHECK(std::abs(ua->duration - 1'000'000) < 80'000);
                    loggx::VideoReader vr;
                    std::vector<std::uint8_t> f0;
                    CHECK(vr.open(ua->path) && vr.frameAt(20'000, 320, 180, f0));
                    CHECK(std::abs(f0[320 * 90 * 4 + 640] - 125) < 8);   // Bild 25 der Quelle
                }
            }
            // Vorlesen mit einer Systemstimme (auf Rechnern ohne Stimme übersprungen)
            {
                const QVariantList voices = q.speechVoiceList();
                std::printf("Stimmen: %d%s%s\n", static_cast<int>(voices.size()), voices.isEmpty() ? "" : ", erste: ", voices.isEmpty() ? "" : qPrintable(voices.first().toMap().value("name").toString()));
                if (!voices.isEmpty()) {
                    q.seek(0.0);
                    CHECK(q.speakText(QString::fromUtf8("Hallo, das ist ein Test. Schöne Grüße!"), voices.first().toMap().value("id").toString(), 1.0));
                    waitFor([&] { return !q.working(); }, 60000);
                    const loggx::Clip* sp = q.project().findClip(q.selectedClipId().toStdString());
                    const loggx::MediaAsset* sa = sp ? q.project().findAsset(sp->assetId) : nullptr;
                    std::printf("Vorlesen: %s (%.2f s)\n", qPrintable(q.status()), sp ? sp->duration / 1e6 : 0.0);
                    CHECK(sa && sa->hasAudio && sp->duration > 1'000'000 && sp->duration < 15'000'000);
                    if (sa) QFile::remove(QString::fromStdString(sa->path));
                    q.undo();   // samt Datei in der Medienliste
                    CHECK(!q.project().findClip(q.selectedClipId().toStdString()) || q.selectedClipId().isEmpty());
                }
            }
            // Sticker, Mehrfachauswahl, Gruppe
            q.seek(1.0);
            CHECK(q.stickers().size() >= 20 && q.addSticker("herz", 1));
            for (const QString& s : q.stickers()) CHECK(q.stickerPreview(s, 32).size() > 200);
            const QString heart = q.selectedClipId();
            QString other;
            for (const auto& t : q.project().tracks)
                for (const auto& c : t.clips)
                    if (c.kind == loggx::ClipKind::Title && c.title.sticker.empty() && other.isEmpty()) other = QString::fromStdString(c.id);
            q.toggleSelected(other);
            CHECK(q.selectionCount() == 2 && q.groupSelected() && q.clip().value("isGroup").toBool());
            CHECK(q.ungroupSelected() && q.selectionCount() == 2);
            q.undo();
            q.undo();
            CHECK(q.project().findClip(heart.toStdString()));
            q.setSelectedClipId(heart);
            q.deleteSelected();
            const QString o1 = dir.filePath("q1.mp4"), sampleFile = dir.filePath("bsp.loggx");
            CHECK(q.saveProjectAs(QUrl::fromLocalFile(sampleFile)));
            // kurzes Projekt, damit der Test schnell bleibt
            loggx::Project shortP = q.project();
            shortP.rippleDeleteRange(1'000'000, shortP.duration());
            CHECK(shortP.saveFile(sampleFile.toStdString()));
            CHECK(q.openRecent(sampleFile));
            CHECK(q.queueVideo(QUrl::fromLocalFile(o1), 160, 90, 0, 0, false));
            CHECK(q.queueProjects({QUrl::fromLocalFile(sampleFile), QUrl::fromLocalFile(dir.filePath("fehlt.loggx"))}, QUrl::fromLocalFile(dir.path()), 120, 0, 0) == 1);
            CHECK(q.exportQueue().size() == 2);
            q.startQueue();
            CHECK(waitFor([&] { return !q.queueRunning() && !q.exporting(); }, 120000));
            for (const QVariant& v : q.exportQueue()) CHECK(v.toMap().value("state").toInt() == 2);
            loggx::MediaAsset a1, a2;
            CHECK(loggx::probeMedia(o1.toStdString(), a1) && loggx::probeMedia(dir.filePath("bsp.mp4").toStdString(), a2));
            std::printf("Warteschlange: %dx%d %.1f s, %dx%d %.1f s\n", a1.width, a1.height, a1.duration / 1e6, a2.width, a2.height, a2.duration / 1e6);
            CHECK(a1.width == 160 && a2.height == 120 && a1.hasAudio);
            q.clearQueue();
            CHECK(q.exportQueue().isEmpty());
            const QString s = CrashReport::scrub(QDir::homePath() + "/Videos/x.mp4 rtmp://live.twitch.tv/app/geheim https://a.de/x?key=1");
            CHECK(!s.contains(QDir::homePath()) && !s.contains("geheim") && !s.contains("key=1") && s.contains("x.mp4"));
            CHECK(CrashReport::issueUrl(QString(20000, QLatin1Char('#')), "Notiz").toEncoded().size() < 7600);
        }
        // Latenzausgleich der Aufnahme: schon gelieferte Frames + Latenz
        CHECK(std::abs(AppController::micOffsetSeconds(4800, 48000, 0.12) - 0.22) < 1e-9);
        // Pausen entfernen: Ton mit 1,2 s Pause in der Mitte
        {
            const QString wav = dir.filePath("pausen.wav");
            loggx::ExportSettings es;
            es.path = wav.toStdString();
            es.video = false;
            loggx::Exporter e;
            CHECK(e.open(es));
            std::vector<float> st(48000 * 4 * 2);
            for (std::size_t i = 0; i < st.size() / 2; ++i) {
                const double t = static_cast<double>(i) / 48000;
                const bool speak = t < 1.4 || t >= 2.6;
                st[i * 2] = st[i * 2 + 1] = speak ? 0.3f * static_cast<float>(std::sin(t * 2 * 3.14159265 * 200)) : 0.0f;
            }
            CHECK(e.writeAudio(st.data(), st.size() / 2) && e.finish());
            AppController q;
            q.newFromTemplate(false, 1280, 720, 30, 120);
            q.importMedia({QUrl::fromLocalFile(wav)});
            CHECK(waitFor([&] { return q.assets().size() == 1; }, 10000));
            CHECK(q.addAssetToTimeline(q.assets().first().toMap().value(QStringLiteral("id")).toString()));
            const double before = q.duration();
            CHECK(q.removePauses(0.5, 0.1, 0, false, false));
            CHECK(waitFor([&] { return !q.working() && q.duration() < before - 0.5; }, 30000));
            std::printf("Pausen entfernen: %.2f s → %.2f s\n", before, q.duration());
            CHECK(std::abs((before - q.duration()) - 1.0) < 0.06);
            q.undo();
            CHECK(std::abs(q.duration() - before) < 0.01);
            // Sprache verbessern: neuer Clip auf eigener Spur, Original stumm
            {
                const int tracksBefore = static_cast<int>(q.project().tracks.size());
                std::string srcId;
                for (const auto& t : q.project().tracks)
                    for (const auto& c : t.clips)
                        if (srcId.empty() && c.kind == loggx::ClipKind::Media) srcId = c.id;
                q.setSelectedClipId(QString::fromStdString(srcId));
                CHECK(q.enhanceVoiceSelected(1));
                CHECK(waitFor([&] { return !q.working() && static_cast<int>(q.project().tracks.size()) > tracksBefore; }, 30000));
                std::printf("Sprache: %s\n", qPrintable(q.status()));
                CHECK(q.project().findClip(srcId) && q.project().findClip(srcId)->gain == 0.0);
                CHECK(q.project().tracks.back().name == "Stimme (verbessert)" && q.project().tracks.back().clips.size() == 1);
                q.undo();
                CHECK(static_cast<int>(q.project().tracks.size()) == tracksBefore);
            }
            // HLS-Liste (lokal, 1 Segment aus der WAV) über den normalen Import
            {
                QDir(dir.path()).mkpath("hls");
                QFile::copy(wav, dir.filePath("hls/teil0.wav"));
                QFile m(dir.filePath("hls/Konzert.m3u8"));
                CHECK(m.open(QIODevice::WriteOnly));
                m.write("#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:5\n#EXTINF:4.0,\nteil0.wav\n#EXT-X-ENDLIST\n");
                m.close();
                const int assetsBefore = q.assets().size();
                q.importMedia({QUrl::fromLocalFile(dir.filePath("hls/Konzert.m3u8"))});
                CHECK(waitFor([&] { return !q.working() && q.assets().size() > assetsBefore; }, 20000));
                bool found = false;
                for (const QVariant& v : q.assets()) found = found || v.toMap().value("name").toString().startsWith(QStringLiteral("Konzert"));
                std::printf("HLS-Import: %s\n", qPrintable(q.status()));
                CHECK(found);
                QDir streams(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/LoggX Streams"));
                for (const QString& f : streams.entryList({QStringLiteral("Konzert*")}, QDir::Files)) streams.remove(f);
            }
            // Ducking: Musik (Sinus) auf eigener Spur „Musik“ unter der Sprache
            q.addTrack(false);
            int ti = -1;
            for (int i = 0; i < static_cast<int>(q.project().tracks.size()); ++i)
                if (q.project().tracks[static_cast<std::size_t>(i)].kind == loggx::TrackKind::Audio && q.project().tracks[static_cast<std::size_t>(i)].clips.empty()) ti = i;
            CHECK(ti >= 0 && q.renameTrack(ti, QStringLiteral("Musik")));
            q.dropFiles({QUrl::fromLocalFile(wav)}, ti, 0.0);
            CHECK(waitFor([&] { return !q.project().tracks[static_cast<std::size_t>(ti)].clips.empty(); }, 10000));
            const std::string musicId = q.project().tracks[static_cast<std::size_t>(ti)].clips.empty() ? std::string() : q.project().tracks[static_cast<std::size_t>(ti)].clips.front().id;
            CHECK(!musicId.empty());
            CHECK(q.duckDefaultMusicTracks().contains(ti));
            CHECK(q.autoDuck({ti}, -12.0, 0.15, 0.4));
            CHECK(waitFor([&] { return !q.working() && q.project().findClip(musicId) && q.project().findClip(musicId)->keys.count("gainDb"); }, 30000));
            const loggx::Clip* mc = q.project().findClip(musicId);
            if (mc) {
                std::printf("Ducking: %.1f dB bei Sprache, %.1f dB in der Pause\n", mc->valueAt("gainDb", 500'000), mc->valueAt("gainDb", 2'000'000));
                CHECK(mc->valueAt("gainDb", 500'000) < -11.0 && mc->valueAt("gainDb", 2'000'000) > -1.0);
            }
            q.discardRecovery();
        }
        // Echte Erkennung, wenn Modell + Sprachprobe da sind (LOGGX_WHISPER_DIR)
        const QByteArray wdir = qgetenv("LOGGX_WHISPER_DIR");
        if (!wdir.isEmpty() && v.subtitlesAvailable()) {
            QDir().mkpath(v.aiModelFolder());
            QFile::copy(QString::fromUtf8(wdir) + "/ggml-base-q5_1.bin", v.aiModelFolder() + "/ggml-base-q5_1.bin");
            v.importMedia({QUrl::fromLocalFile(QString::fromUtf8(wdir) + "/jfk.wav")});
            CHECK(waitFor([&] { return v.assets().size() == 1; }, 10000));
            CHECK(v.addAssetToTimeline(v.assets().first().toMap().value(QStringLiteral("id")).toString()));
            CHECK(v.autoSubtitles(1, QStringLiteral("en"), 0, false));
            CHECK(waitFor([&] { return !v.working() && v.subtitleCount() > 0; }, 120000));
            std::printf("Untertitel aus jfk.wav: %d\n", v.subtitleCount());
            CHECK(v.subtitleCount() >= 6);
            // Schneiden per Text: erkennen, einen Satzteil löschen, rückgängig
            CHECK(v.transcribeForText(0, QStringLiteral("en")));
            CHECK(waitFor([&] { return !v.working() && !v.textWords().isEmpty(); }, 120000));
            const QVariantList w = v.textWords();
            QStringList all;
            for (const QVariant& x : w) all << x.toMap().value("text").toString();
            std::printf("Text: %s\n", qPrintable(all.join(' ')));
            const double before = v.duration();
            CHECK(w.size() > 10 && v.cutTextWords(2, 4));
            const QVariantList after = v.textWords();
            std::printf("Text-Schnitt: %.2f s → %.2f s, %lld → %lld Wörter\n", before, v.duration(), static_cast<long long>(w.size()),
                        static_cast<long long>(after.size()));
            CHECK(after.size() == w.size() - 3 && v.duration() < before - 0.3);
            CHECK(after.at(2).toMap().value("text") == w.at(5).toMap().value("text"));
            if (!qgetenv("LOGGX_KEEP_TEXT").isEmpty()) v.saveProjectAs(QUrl::fromLocalFile(QStringLiteral("/tmp/text.lxproj")));
            v.undo();
            CHECK(v.textWords().size() == w.size() && std::abs(v.duration() - before) < 0.01);
            // Untertitel übersetzen: kleiner Ersatz-Server statt DeepL (antwortet mit GROSSBUCHSTABEN)
            {
                QTcpServer server;
                CHECK(server.listen(QHostAddress::LocalHost));
                QByteArray seenAuth;
                QObject::connect(&server, &QTcpServer::newConnection, [&] {
                    QTcpSocket* sock = server.nextPendingConnection();
                    auto buf = std::make_shared<QByteArray>();
                    QObject::connect(sock, &QTcpSocket::readyRead, [sock, buf, &seenAuth] {
                        buf->append(sock->readAll());
                        const int head = buf->indexOf("\r\n\r\n");
                        if (head < 0) return;
                        const int lenAt = buf->toLower().indexOf("content-length:");
                        const int len = lenAt >= 0 ? buf->mid(lenAt + 15, buf->indexOf("\r\n", lenAt) - lenAt - 15).trimmed().toInt() : 0;
                        if (buf->size() < head + 4 + len) return;
                        const int authAt = buf->indexOf("Authorization:");
                        seenAuth = buf->mid(authAt + 14, buf->indexOf("\r\n", authAt) - authAt - 14).trimmed();
                        const QJsonObject req = QJsonDocument::fromJson(buf->mid(head + 4, len)).object();
                        QJsonArray out;
                        for (const QJsonValue& t : req.value("text").toArray())
                            out.append(QJsonObject{{"detected_source_language", "EN"}, {"text", t.toString().toUpper()}});
                        const QByteArray body = QJsonDocument(QJsonObject{{"translations", out}}).toJson(QJsonDocument::Compact);
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) +
                                    "\r\nConnection: close\r\n\r\n" + body);
                        sock->disconnectFromHost();
                    });
                });
                qputenv("LOGGX_DEEPL_URL", QStringLiteral("http://127.0.0.1:%1/v2/translate").arg(server.serverPort()).toUtf8());
                const QString oldKey = v.deeplKey();
                v.setDeeplKey(QStringLiteral("test-key:fx"));
                CHECK(v.subtitleCount() > 0 && v.translateSubtitles(QStringLiteral("de")));
                CHECK(waitFor([&] { return v.status().contains(QStringLiteral("übersetzt (")) || v.status().contains(QStringLiteral("fehl")); }, 10000));
                std::printf("Übersetzung: %s (Auth: %s)\n", qPrintable(v.status()), seenAuth.constData());
                bool upper = false;
                for (const auto& t : v.project().tracks)
                    if (t.name == "Untertitel" && !t.clips.empty()) upper = QString::fromStdString(t.clips.front().title.text) == QString::fromStdString(t.clips.front().title.text).toUpper();
                CHECK(upper && seenAuth == "DeepL-Auth-Key test-key:fx");
                v.setDeeplKey(oldKey);
                qunsetenv("LOGGX_DEEPL_URL");
            }
            // Untertitel aus dem Text, Highlights + Short-Projekt
            CHECK(v.subtitlesFromTranscript(0) >= 2);
            CHECK(v.findHighlights(4, 12));
            CHECK(!v.highlights().isEmpty());
            if (!v.highlights().isEmpty()) {
                const QVariantMap h = v.highlights().first().toMap();
                std::printf("Highlight jfk: %.1f–%.1f s „%s“\n", h.value("start").toDouble(), h.value("end").toDouble(),
                            qPrintable(h.value("preview").toString()));
                const QString shortPath = v.createShort(0, true);
                CHECK(!shortPath.isEmpty() && QFile::exists(shortPath));
                CHECK(v.openShort(shortPath, false, true));
                CHECK(v.project().width == 1080 && v.project().height == 1920);
                CHECK(std::abs(v.duration() - (h.value("end").toDouble() - h.value("start").toDouble())) < 0.6);
                CHECK(v.subtitleCount() > 0);
                QFile::remove(shortPath);
            }
        }
        v.discardRecovery();
    }

    // ------------------------------------- Übergänge und Schnitt auf Beat
    {
        AppController v;
        v.newFromTemplate(false, 640, 360, 25, 120);
        CHECK(!v.musicMode() && !v.showStart());
        v.importMedia({QUrl::fromLocalFile(source)});
        CHECK(waitFor([&] { return v.assets().size() == 1; }, 10000));
        const QString asset = v.assets().first().toMap().value(QStringLiteral("id")).toString();
        CHECK(v.addAssetToTimeline(asset));
        const QString a = v.selectedClipId();
        CHECK(v.addAssetToTimeline(asset));
        const QString b = v.selectedClipId();
        CHECK(a != b && v.clip().value(QStringLiteral("hasPrevious")).toBool());
        v.setClipProperty(QStringLiteral("transition"), 1);
        v.setClipProperty(QStringLiteral("transitionDuration"), 0.8);
        const Clip* cb = v.project().findClip(b.toStdString());
        CHECK(cb && cb->transition == TransitionType::Crossfade && cb->transitionDuration == 800'000);
        CHECK(v.transitionNames().size() == kTransitionCount);
        v.setSelectedClipId(a);
        CHECK(v.cutOnBeats(4) == 1);          // 4 s bei 120 BPM: Schnitt nach einem Takt
        v.setBeatGrid(true);
        CHECK(v.beatGrid());

        // Export mit Übergang
        const QString out = dir.filePath("uebergang.mp4");
        v.exportVideo(QUrl::fromLocalFile(out), 320, 180, 0, 0);
        CHECK(waitFor([&] { return !v.exporting(); }, 60000));
        MediaAsset m;
        CHECK(probeMedia(out.toStdString(), m) && m.hasVideo && m.hasAudio);

        // Free simulieren: 4K und H.265 werden gesperrt
        CHECK(v.isAdmin() && v.isPro());
        v.setSimulateFree(true);
        CHECK(!v.isPro() && v.edition() == QStringLiteral("free"));
        v.exportVideo(QUrl::fromLocalFile(dir.filePath("4k.mp4")), 3840, 2160, 0, 0);
        CHECK(!v.exporting() && !QFile::exists(dir.filePath("4k.mp4")));
        v.setSimulateFree(false);
        CHECK(v.isPro());
        CHECK(!v.systemInfo().value(QStringLiteral("ffmpeg")).toString().isEmpty());
        v.discardRecovery();
    }

    // ---------------------------------------------------- Musikprojekt
    {
        AppController mu;
        mu.newMusicProject();
        CHECK(mu.musicMode() && mu.beatGrid() && std::abs(mu.bpm() - 120) < 1e-9);
        int instruments = 0;
        for (const auto& t : mu.project().tracks) instruments += t.kind == TrackKind::Instrument;
        CHECK(instruments >= 3);

        // Live spielen und aufnehmen (ohne Audiogerät läuft nur die Uhr)
        mu.startRecording();
        CHECK(mu.recording());
        waitFor([] { return false; }, 150);
        mu.liveNoteOn(60, 0.9);
        mu.liveNoteOn(64, 0.7);
        CHECK(mu.heldNotes().size() == 2);
        waitFor([] { return false; }, 300);
        mu.liveNoteOff(60);
        mu.liveNoteOff(64);
        CHECK(mu.heldNotes().isEmpty());
        mu.stopRecording();
        CHECK(!mu.recording() && !mu.playing());
        const Clip* rec = mu.project().findClip(mu.selectedClipId().toStdString());
        CHECK(rec && rec->kind == ClipKind::Midi && rec->notes.size() == 2);
        CHECK(rec && rec->start == 0 && rec->duration == 4 * mu.project().beatDuration());   // ein Takt
        mu.undo();
        CHECK(mu.project().findClip(rec ? rec->id : std::string()) == nullptr);
        mu.redo();

        // Audio-Export (FLAC 24 Bit), Stems und MIDI
        const QString flac = dir.filePath("song.flac");
        mu.exportAudio(QUrl::fromLocalFile(flac), 24, true);
        CHECK(waitFor([&] { return !mu.exporting(); }, 60000));
        MediaAsset fa;
        CHECK(probeMedia(flac.toStdString(), fa) && fa.hasAudio && !fa.hasVideo);
        QDir stems(dir.filePath("stems"));
        CHECK(QDir().mkpath(stems.path()));
        mu.exportStems(QUrl::fromLocalFile(stems.path()), QStringLiteral("wav"), 16);
        CHECK(waitFor([&] { return !mu.exporting(); }, 60000));
        QStringList wavs;
        QDirIterator it(stems.path(), {QStringLiteral("*.wav")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) wavs << it.next();
        CHECK(wavs.size() >= 1);
        const QString mid = dir.filePath("song.mid");
        CHECK(mu.exportMidiFile(QUrl::fromLocalFile(mid)));
        AppController back;
        back.newMusicProject();
        CHECK(back.importMidiFile(QUrl::fromLocalFile(mid)));
        int notes = 0;
        for (const auto& t : back.project().tracks)
            for (const auto& c : t.clips) notes += static_cast<int>(c.notes.size());
        CHECK(notes == 2);

        // Zuletzt geöffnet
        const QString saved = dir.filePath("song.loggx");
        CHECK(mu.saveProjectAs(QUrl::fromLocalFile(saved)));
        const QVariantList recent = mu.recentProjects();
        CHECK(!recent.isEmpty() && recent.first().toMap().value(QStringLiteral("path")).toString() == QFileInfo(saved).absoluteFilePath());
        AppController reopen;
        CHECK(reopen.openRecent(saved) && reopen.musicMode() && !reopen.showStart());
        reopen.forgetRecent(QFileInfo(saved).absoluteFilePath());
        for (const QVariant& r : reopen.recentProjects())
            CHECK(r.toMap().value(QStringLiteral("path")).toString() != QFileInfo(saved).absoluteFilePath());
        back.discardRecovery();
        mu.discardRecovery();
    }
    // --------------- Vorschau, Format, Hineinziehen, Kopieren, Standbild, WAV
    {
        AppController t;
        t.newFromTemplate(false, 1920, 1080, 29.97, 120);
        CHECK(t.projectFpsNum() == 30000 && t.projectFpsDen() == 1001);
        CHECK(t.formatInfo() == QStringLiteral("1920×1080 · 29.970 fps"));
        t.setProjectFormat(3840, 2160, 24000, 1001);
        CHECK(t.projectWidth() == 3840 && t.projectFpsNum() == 24000);
        t.setProjectFormat(3840, 2160, 50, 1);
        CHECK(std::abs(t.project().fps() - 50) < 1e-9);
        t.setBeatsPerBar(3);
        CHECK(t.beatsPerBar() == 3);

        // Vorschau folgt der Fenstergröße (Auto) bzw. der gewählten Stufe
        t.setPreviewQuality(0);
        t.setViewerSize(1600, 900);
        CHECK(t.previewSize() == QStringLiteral("1600×900"));
        t.setViewerSize(8000, 5000);
        CHECK(t.previewSize() == QStringLiteral("3840×2160"));   // nie größer als das Projekt
        t.setPreviewQuality(2);
        CHECK(t.previewSize() == QStringLiteral("1920×1080"));
        t.setPreviewQuality(3);
        CHECK(t.previewSize() == QStringLiteral("960×540"));
        t.setPreviewQuality(0);

        // Hineinziehen: nur importieren, in die Timeline, Projektdatei
        CHECK(t.dropFiles({QUrl::fromLocalFile(source)}, -2).isEmpty());
        CHECK(t.assets().size() == 1 && t.duration() == 0);
        t.seek(1.0);
        t.dropFiles({QUrl::fromLocalFile(source), QUrl::fromLocalFile(source)}, -1, 2.0);
        CHECK(t.assets().size() == 1);
        int clips = 0;
        for (const auto& tr : t.project().tracks) clips += static_cast<int>(tr.clips.size());
        CHECK(clips == 2);
        CHECK(std::abs(t.duration() - 10.0) < 0.2);   // ab 2 s, zweimal 4 s hintereinander
        const QString proj = dir.filePath("gezogen.loggx");
        CHECK(t.saveProjectAs(QUrl::fromLocalFile(proj)));
        CHECK(t.dropFiles({QUrl::fromLocalFile(proj)}) == proj);

        // Kopieren, Einfügen, Duplizieren
        const QString sel = t.selectedClipId();
        CHECK(!sel.isEmpty() && t.copySelected() && t.canPaste());
        t.seek(20.0);
        CHECK(t.pasteAtPlayhead());
        CHECK(t.selectedClipId() != sel && std::abs(t.clip().value(QStringLiteral("start")).toDouble() - 20.0) < 0.05);
        CHECK(t.duplicateSelected());
        CHECK(std::abs(t.clip().value(QStringLiteral("start")).toDouble() - 24.0) < 0.05);
        t.undo();
        CHECK(std::abs(t.duration() - 24.0) < 0.2);

        // Standbild in Projektauflösung
        t.setProjectFormat(640, 360, 25, 1);
        t.seek(3.0);
        const QString still = dir.filePath("standbild.png");
        CHECK(t.exportStill(QUrl::fromLocalFile(still)));
        const QImage img(still);
        CHECK(img.width() == 640 && img.height() == 360);
        t.discardRecovery();
    }
    {
        // WAV-Datei der Mikrofon-Aufnahme
        const QString wav = dir.filePath("mic.wav");
        WavWriter w;
        CHECK(w.create(wav, 48000, 2, 16, false));
        std::vector<qint16> buf(48000 * 2);
        for (std::size_t i = 0; i < buf.size() / 2; ++i)
            buf[i * 2] = buf[i * 2 + 1] = static_cast<qint16>(12000 * std::sin(2 * 3.14159265 * 440 * i / 48000.0));
        CHECK(w.write(reinterpret_cast<const char*>(buf.data()), static_cast<qint64>(buf.size() * 2)) > 0);
        CHECK(w.takePeak() > 0.3);
        CHECK(w.frames() == 48000);
        w.finish();
        MediaAsset m;
        CHECK(probeMedia(wav.toStdString(), m) && m.hasAudio && std::llabs(m.duration - kSecond) < 30'000);
    }
    // ------------------- Tempo/Tonart erkennen und ändern, Stimme entfernen
    {
        // Stereo-Song: Mitte 440 Hz + Klicks im 120er-Takt, links 330 Hz
        const QString song = dir.filePath("stereo.wav");
        {
            ExportSettings s;
            s.path = song.toStdString();
            s.video = false;
            Exporter e;
            CHECK(e.open(s));
            const int rate = s.sampleRate;
            std::vector<float> buf(static_cast<std::size_t>(rate) * 6 * 2);
            for (int i = 0; i < rate * 6; ++i) {
                const double t = static_cast<double>(i) / rate;
                const double click = std::fmod(t, 0.5) < 0.01 ? 0.6 * std::sin(2 * 3.14159265 * 2000 * t) : 0.0;
                const float voice = static_cast<float>(0.2 * std::sin(2 * 3.14159265 * 440 * t) + click);
                buf[static_cast<std::size_t>(i) * 2] = voice + static_cast<float>(0.2 * std::sin(2 * 3.14159265 * 330 * t));
                buf[static_cast<std::size_t>(i) * 2 + 1] = voice;
            }
            CHECK(e.writeAudio(buf.data(), buf.size() / 2) && e.finish());
        }
        AppController a;
        a.newFromTemplate(false, 640, 360, 25, 100);
        CHECK(a.dropFiles({QUrl::fromLocalFile(song)}) .isEmpty());
        const QString clipId = a.selectedClipId();
        CHECK(!clipId.isEmpty() && !a.clip().value(QStringLiteral("analyzed")).toBool());
        CHECK(a.analyzeSelected());
        CHECK(waitFor([&] { return !a.working(); }, 30000));
        CHECK(a.clip().value(QStringLiteral("analyzed")).toBool());
        const double bpm = a.clip().value(QStringLiteral("origBpm")).toDouble();
        CHECK(std::abs(bpm - 120.0) < 2.0);
        a.setClipBpm(90.0);
        CHECK(std::abs(a.clip().value(QStringLiteral("speed")).toDouble() - 90.0 / bpm) < 1e-6);
        a.matchClipTempo();
        CHECK(std::abs(a.clip().value(QStringLiteral("bpmNow")).toDouble() - 100.0) < 0.01);
        const int key = a.clip().value(QStringLiteral("origKey")).toInt();
        if (key >= 0) {
            a.setClipKey((key + 3) % 12);
            CHECK(a.clip().value(QStringLiteral("pitch")).toInt() == 3);
            a.setClipKey((key + 9) % 12);   // kürzer: −3
            CHECK(a.clip().value(QStringLiteral("pitch")).toInt() == -3);
        }
        CHECK(a.keyNames(true).size() == 12);
        // Analyse wird mit dem Projekt gespeichert
        const QString pf = dir.filePath("analyse.loggx");
        CHECK(a.saveProjectAs(QUrl::fromLocalFile(pf)));
        {
            AppController b;
            CHECK(b.openRecent(pf));
            CHECK(std::abs(b.project().assets.front().bpm - bpm) < 1e-9);
        }

        // Stimme entfernen: zwei neue Spuren, Original stumm
        const std::size_t tracksBefore = a.project().tracks.size();
        CHECK(a.separateSelected(false, 2));
        CHECK(waitFor([&] { return !a.working(); }, 60000));
        CHECK(a.project().tracks.size() == tracksBefore + 2);
        CHECK(a.project().findClip(clipId.toStdString())->gain == 0.0);
        const Track* owner = nullptr;
        const Clip* inst = a.project().findClip(a.selectedClipId().toStdString(), &owner);
        CHECK(inst && owner && !owner->muted && owner->name == "Instrumental");
        CHECK(inst && inst->start == a.project().findClip(clipId.toStdString())->start);
        a.undo();
        CHECK(a.project().tracks.size() == tracksBefore);
        // Mit KI (wenn Modell vorhanden): gleiche Struktur
        if (const char* models = std::getenv("LOGGX_TEST_MODEL_DIR"); models && a.aiAvailable()) {
            const StemModelInfo* fast = findStemModel("vocals");
            QDir().mkpath(a.models()->folder());
            QFile::copy(QString::fromLocal8Bit(models) + "/" + QString::fromStdString(fast->file), a.models()->pathFor(*fast));
            CHECK(a.models()->isReady(*fast));
            a.setSelectedClipId(clipId);
            CHECK(a.separateSelected(true, 1));
            CHECK(waitFor([&] { return !a.working(); }, 120000));
            CHECK(a.project().tracks.size() == tracksBefore + 2);
            const Track* vt = nullptr;
            CHECK(a.project().findClip(a.selectedClipId().toStdString(), &vt) && vt->name == "Gesang" && !vt->muted);
            std::printf("KI im Programm: %s\n", a.status().toUtf8().constData());
        }
        a.discardRecovery();
    }
    {
        // Song-Tempo und Transponieren
        AppController m;
        m.newMusicProject();
        CHECK(m.addMidiClip());
        Clip* mc = const_cast<Clip*>(m.project().findClip(m.selectedClipId().toStdString()));
        CHECK(mc != nullptr);
        const TimeUs len = mc->duration;
        CHECK(m.setSongTempo(60.0));
        CHECK(std::abs(m.bpm() - 60.0) < 1e-9);
        CHECK(m.project().findClip(m.selectedClipId().toStdString())->duration == 2 * len);
        CHECK(!m.setSongTempo(1000.0));
        CHECK(m.transposeSong(2) >= 1);
        CHECK(m.project().findClip(m.selectedClipId().toStdString())->pitch == 2.0);
        m.discardRecovery();
    }
    // ------------------------------------------- KI-Modelle herunterladen
    {
        const QString src = dir.filePath("modelle-quelle");
        QDir().mkpath(src);
        QFile f(src + "/fake.onnx");
        CHECK(f.open(QIODevice::WriteOnly));
        const QByteArray data(300000, 'x');
        f.write(data);
        f.close();
        StemModelInfo fake;
        fake.id = "fake";
        fake.file = "fake.onnx";
        fake.bytes = data.size();
        fake.sha256 = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex().toStdString();
        ModelManager mm;
        mm.setBaseUrl(QUrl::fromLocalFile(src));
        mm.setFolder(dir.filePath("modelle"));
        CHECK(!mm.isReady(fake));
        bool done = false, ok = false;
        mm.download(fake, [&](bool success, const QString&) { done = true; ok = success; });
        CHECK(waitFor([&] { return done; }, 10000) && ok && mm.isReady(fake));
        // Falsche Prüfsumme wird abgelehnt und nichts bleibt liegen
        StemModelInfo bad = fake;
        bad.file = "fake.onnx";
        bad.sha256 = std::string(64, '0');
        QFile::remove(mm.pathFor(bad));
        done = ok = false;
        QString err;
        mm.download(bad, [&](bool success, const QString& e) { done = true; ok = success; err = e; });
        CHECK(waitFor([&] { return done; }, 10000) && !ok && !err.isEmpty() && !QFile::exists(mm.pathFor(bad)));
    }

    // ------------------------------------------------- Brücke zu YTSPConverter
    {
        AppController host;
        DjController dj(&host);
        Bridge bridge(&host, &dj);
        const QString song = dir.filePath("stereo.wav");
        const QString name = QStringLiteral("lxstudio-test-%1").arg(QCoreApplication::applicationPid());
        CHECK(Bridge::parseArguments({"x", "--send", "papierkorb", song}).isEmpty());
        CHECK(Bridge::parseArguments({"x", song}).isEmpty());
        const QJsonObject m = Bridge::parseArguments({"x", "--send", "dj", "--playlist", "Röad Trip", song});
        CHECK(m.value("files").toArray().size() == 1 && m.value("playlist").toString() == QStringLiteral("Röad Trip"));
        CHECK(!Bridge::forward(m, name));   // es läuft noch keins
        CHECK(bridge.listen(name));
        CHECK(!Bridge(&host, &dj).listen(name));   // das erste behält den Kanal
        for (int i = 0; i < 2; ++i) {   // doppelt gesendet: nur ein Eintrag
            bool sent = false;
            QThread* t = QThread::create([&] { sent = Bridge::forward(m, name); });
            t->start();
            CHECK(waitFor([&] { return t->isFinished(); }, 10000));
            delete t;
            CHECK(sent);
        }
        CHECK(dj.library().size() == 1 && dj.playlists().size() == 1);
        CHECK(dj.playlists().first().toMap().value("name").toString() == QStringLiteral("Röad Trip"));
        CHECK(dj.playlists().first().toMap().value("count").toInt() == 1);
        CHECK(!bridge.handle({{"target", "dj"}, {"files", QJsonArray{"/gibt/es/nicht.mp3", "relativ.mp3"}}}));
        CHECK(bridge.handle(Bridge::parseArguments({"x", "--send", "deck2", song})));
        CHECK(waitFor([&] { return dj.deckB().value("loaded").toBool(); }, 30000));
        CHECK(bridge.handle(Bridge::parseArguments({"x", "--send", "media", song})) && host.assets().size() == 1);
        CHECK(bridge.downloadUrl("https://youtu.be/aqz-KE-bpKQ?t=1&x=2", "dj", "A & B") == "ytsp://add?url=https%3A%2F%2Fyoutu.be%2Faqz-KE-bpKQ%3Ft%3D1%26x%3D2&for=dj&list=A%20%26%20B");
        CHECK(bridge.downloadUrl("https://youtube.com.evil.example/x", "dj").isEmpty());
        CHECK(bridge.downloadUrl("file:///c:/x", "dj").isEmpty() && bridge.downloadUrl("https://youtu.be/x", "weg").isEmpty());
        CHECK(waitFor([&] { return dj.library().first().toMap().value("analyzed").toBool(); }, 30000));
        dj.deletePlaylist(0);
        dj.removeTrack(song);
    }
    // ------------------------------------------------------------- DJ
    {
        AppController host;
        DjController dj(&host);
        const QString song = dir.filePath("stereo.wav");   // aus dem Test oben (6 s, 120 BPM)
        dj.importFiles({QUrl::fromLocalFile(song), QUrl::fromLocalFile(song)});
        CHECK(dj.library().size() == 1);
        CHECK(waitFor([&] { return dj.library().first().toMap().value("analyzed").toBool(); }, 30000));
        const QVariantMap entry = dj.library().first().toMap();
        CHECK(std::abs(entry.value("bpm").toDouble() - 120.0) < 2.0);
        dj.loadTrack(0, song);
        CHECK(waitFor([&] { return dj.deckA().value("loaded").toBool(); }, 30000));
        CHECK(dj.deckA().value("title").toString() == QStringLiteral("stereo"));
        CHECK(dj.library().first().toMap().value("onDeck").toInt() == 1);
        dj.setTempo(0, 5.0);
        CHECK(std::abs(dj.deckA().value("bpmNow").toDouble() - entry.value("bpm").toDouble() * 1.05) < 1e-6);
        dj.setTempoRange(0, 8.0);
        dj.setTempo(0, 20.0);   // begrenzt auf ±8 %
        CHECK(std::abs(dj.deckA().value("tempo").toDouble() - 8.0) < 1e-9);
        dj.seek(0, 2.1);
        dj.hotCue(0, 0);         // setzen (auf den Schlag)
        CHECK(std::abs(dj.deckA().value("hot").toList().at(0).toDouble() - 2.0) < 0.05);
        dj.setLoop(0, 4);
        CHECK(dj.deckA().value("looping").toBool());
        dj.setSearch("gibtsnicht");
        CHECK(dj.library().isEmpty());
        dj.setSearch("");
        dj.setSortColumn(-2);
        CHECK(dj.library().size() == 1);
        // Video-DJ: Musikvideos (Kameras aus dem Multicam-Test) in beide Decks, Bild per Crossfader
        if (QFile::exists(dir.filePath("camA.mp4"))) {
            dj.loadTrack(0, dir.filePath("camA.mp4"));
            dj.loadTrack(1, dir.filePath("camB.mp4"));
            CHECK(waitFor([&] { return dj.deckA().value("title").toString() == QStringLiteral("camA") &&
                                       dj.deckB().value("title").toString() == QStringLiteral("camB"); }, 30000));
            DjVideoMix vm;
            bool has = false;
            dj.setCrossfader(-1.0);
            QImage img = vm.render(dj.mixer(), 160, 90, &has);
            const QColor left = img.pixelColor(80, 45);
            dj.setCrossfader(1.0);
            img = vm.render(dj.mixer(), 160, 90, &has);
            const QColor right = img.pixelColor(80, 45);
            dj.setCrossfader(0.0);
            img = vm.render(dj.mixer(), 160, 90, &has);
            const QColor mid = img.pixelColor(80, 45);
            std::printf("Video-DJ: links %s, rechts %s, Mitte %s\n", qPrintable(left.name()), qPrintable(right.name()), qPrintable(mid.name()));
            CHECK(has && left.blue() < 60 && left.red() > 200 && right.blue() > 200 && right.red() < 60);
            CHECK(mid.red() > 80 && mid.blue() > 80);   // gemischt
            dj.loadTrack(0, song);
            CHECK(waitFor([&] { return dj.deckA().value("title").toString() == QStringLiteral("stereo"); }, 30000));
            dj.eject(1);
            dj.removeTrack(QFileInfo(dir.filePath("camA.mp4")).absoluteFilePath());
            dj.removeTrack(QFileInfo(dir.filePath("camB.mp4")).absoluteFilePath());
            CHECK(dj.library().size() == 1);
        }
        // Live-Stream (hier in eine FLV-Datei statt RTMP): Bild + Ton, Einblendung
        {
            const QImage f = LiveStreamer::renderFrame(640, 360, "Show", "Titel", "Interpret", 124.0, 0.7, {"A – Eins", "B – Zwei"}, 1.0);
            CHECK(f.width() == 640 && f.pixelColor(10, 10).alpha() == 255);
            const QString live = dir.filePath("live.flv");
            CHECK(dj.startStream(live, QString(), 0, QStringLiteral("Test-Show")) && dj.streaming());
            dj.stopStream();
            CHECK(!dj.streaming());
            // Streamer direkt (ohne Audiogerät): 3 s Ton einspeisen
            LiveStreamer::Settings ls;
            ls.url = dir.filePath("live2.flv");
            ls.title = QStringLiteral("Test");
            const QString target = qEnvironmentVariable("LOGGX_RTMP_TEST");   // z. B. rtmp://127.0.0.1:1935/live/test
            if (!target.isEmpty()) ls.url = target;
            LiveStreamer st(ls);
            st.setOverlay("Titel", "Interpret", 124, 0.6, {"Vorher"});
            st.start();
            std::vector<float> tone(48000 * 2);
            for (int k = 0; k < 3; ++k) {
                for (std::size_t i = 0; i < 48000; ++i) tone[i * 2] = tone[i * 2 + 1] = 0.2f * static_cast<float>(std::sin(i * 0.05));
                st.push(tone.data(), 48000);
            }
            CHECK(waitFor([&] { return st.seconds() >= 2.9; }, 20000));
            st.stop();
            st.wait();
            if (target.isEmpty()) {
                loggx::MediaAsset a;
                CHECK(loggx::probeMedia(ls.url.toStdString(), a));
                std::printf("Live-Stream (Datei): %dx%d, Ton %d, %.1f s\n", a.width, a.height, a.hasAudio ? 1 : 0, a.duration / 1e6);
                CHECK(a.hasVideo && a.hasAudio && a.width == 1280 && std::abs(a.duration / 1e6 - 3.0) < 0.3);
            }
        }
        CHECK(dj.startRecording() && dj.recording());
        const QString mix = dj.stopRecording();
        CHECK(!mix.isEmpty() && QFile::exists(mix));
        QFile::remove(mix);
        // Tempo von Hand: ×2, Eingabe, Raster – gilt für Deck und Bibliothek
        const double bpm0 = dj.deckA().value("bpm").toDouble();
        dj.multiplyBpm(0, 2.0);
        CHECK(std::abs(dj.deckA().value("bpm").toDouble() - std::round(bpm0 * 200.0) / 100.0) < 0.011);
        CHECK(dj.library().first().toMap().value("gridEdited").toBool());
        dj.setDeckBpm(0, 143.75);
        CHECK(std::abs(dj.deckA().value("bpm").toDouble() - 143.75) < 1e-9);
        CHECK(std::abs(dj.library().first().toMap().value("bpm").toDouble() - 143.75) < 1e-9);
        dj.exitLoop(0);
        dj.seek(0, 1.0);
        dj.setGridHere(0);
        CHECK(std::abs(dj.mixer().gridFirstBeat(0) - std::fmod(1.0, 60.0 / 143.75)) < 0.01);
        dj.shiftGrid(0, 10);
        CHECK(std::abs(dj.mixer().gridFirstBeat(0) - std::fmod(1.01, 60.0 / 143.75)) < 0.011);
        // Hot Cue gehört zum Track (bleibt in der Bibliothek)
        CHECK(dj.library().first().toMap().value("hotCount").toInt() >= 1);
        // Playlists und Verlauf
        const int pl = dj.createPlaylist(QStringLiteral("Warm-up"));
        dj.addToPlaylist(pl, {song, song});
        CHECK(dj.playlists().size() == 1 && dj.playlists().first().toMap().value("count").toInt() == 1);
        dj.setView(pl);
        CHECK(dj.trackCount() == 1 && dj.pathAt(0) == song);
        // Playlist als M3U8 speichern und wieder einlesen
        const QString m3u = dir.filePath("warmup.m3u8");
        CHECK(dj.exportPlaylist(pl, QUrl::fromLocalFile(m3u)) && QFile::exists(m3u));
        CHECK(dj.importLibraryXml(QUrl::fromLocalFile(m3u)) == 1);
        CHECK(dj.playlists().size() == 2 && dj.playlists().at(1).toMap().value("name").toString() == QStringLiteral("warmup"));
        CHECK(dj.library().size() == 1);   // keine doppelten Einträge
        dj.deletePlaylist(1);
        dj.setView(-1);
        dj.togglePlay(0);
        dj.togglePlay(0);
        dj.setView(-2);
        CHECK(dj.trackCount() == 1);
        dj.setView(-1);
        CHECK(dj.library().first().toMap().value("plays").toInt() == 1);
        dj.setRating(song, 4);
        CHECK(dj.library().first().toMap().value("rating").toInt() == 4);
        CHECK(dj.searchUrl("beatport", song).startsWith("https://www.beatport.com/search?q="));
        // Quellen: eigener Ordner (wie Cloud-Sync-Ordner) durchsuchen und laden
        {
            QDir(dir.path()).mkpath("Quelle/Unterordner");
            QFile::copy(song, dir.filePath("Quelle/lied.wav"));
            dj.addSource(QUrl::fromLocalFile(dir.filePath("Quelle")));
            bool listed = false;
            for (const QVariant& v : dj.sources()) listed = listed || v.toMap().value("custom").toBool();
            CHECK(listed);
            CHECK(dj.view() == -3 && dj.browseItems().size() == 2);   // Unterordner + Datei
            CHECK(dj.browseItems().first().toMap().value("folder").toBool());
            dj.browse(dir.filePath("Quelle/Unterordner"));
            CHECK(dj.browseItems().isEmpty());
            dj.browseUp();
            CHECK(QDir(dj.browsePath()) == QDir(dir.filePath("Quelle")));
            dj.browseUp();   // nicht über die Quelle hinaus
            CHECK(QDir(dj.browsePath()) == QDir(dir.filePath("Quelle")));
            dj.removeSource(dir.filePath("Quelle"));
            CHECK(dj.view() == -1);
        }
        // Updates: Versionen vergleichen und Releases von GitHub auswerten
        {
            CHECK(Updater::isNewer("v0.12.0-build.3", "0.11.0", 0));
            CHECK(Updater::isNewer("v0.11.0-build.50", "0.11.0", 49));
            CHECK(!Updater::isNewer("v0.11.0-build.49", "0.11.0", 49));
            CHECK(!Updater::isNewer("v0.11.0-build.80", "0.11.0", 0));   // lokaler Build: gleiche Version nie ersetzen
            CHECK(!Updater::isNewer("v0.10.0", "0.11.0", 7));
            CHECK(!Updater::isNewer("ee", "0.11.0", 7));
            QFile rel(dir.filePath("releases.json"));
            CHECK(rel.open(QIODevice::WriteOnly));
            rel.write(R"([{"tag_name":"ee","draft":false,"assets":[]},
                {"tag_name":"v99.0","draft":false,"body":"Test","assets":[]},
                {"tag_name":"v9.9.0-build.5","draft":false,"body":"Neu","html_url":"https://example.org",
                 "assets":[{"name":"LXStudio-9.9.0-Windows-Setup.exe","browser_download_url":"https://example.org/a.exe"},
                           {"name":"LXStudio-macOS.dmg","browser_download_url":"https://example.org/a.dmg"}]}])");
            rel.close();
            Updater up;
            up.setApiUrl(QUrl::fromLocalFile(rel.fileName()));
            up.check(true);
            QElapsedTimer t;
            t.start();
            while (up.checking() && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            CHECK(up.available() && up.latestVersion() == "9.9.0-build.5");
        }
        // Bibliothek anpassen: Höhe, groß, Spalten, Zeilenhöhe
        dj.setLibraryHeight(400);
        CHECK(dj.libraryHeight() == 400);
        dj.setLibraryMax(true);
        CHECK(dj.libraryMax());
        dj.setLibraryMax(false);
        const bool hadAlbum = dj.columns().contains("album");
        dj.toggleColumn("album");
        CHECK(dj.columns().contains("album") != hadAlbum);
        dj.toggleColumn("album");
        dj.setRowSize(2);
        CHECK(dj.rowSize() == 2);
        dj.setRowSize(1);
        // Weitere Einstellungen
        CHECK(dj.autoGain());   // Standard an: Lautheit gemessen
        CHECK(dj.library().first().toMap().value("loudness").toDouble() < 0);
        dj.setWaveStyle(1);
        CHECK(dj.waveStyle() == 1);
        dj.setWaveStyle(0);
        dj.setLockPlaying(false);
        CHECK(!dj.lockPlaying());
        dj.setLockPlaying(true);
        CHECK(host.aiModels().size() == static_cast<int>(stemModels().size()));
        host.setStartMode(2);
        CHECK(host.startMode() == 2);
        host.setStartMode(0);
        host.setAutosaveMinutes(5);
        CHECK(host.autosaveMinutes() == 5);
        host.setAutosaveMinutes(1);
        // Kopfhörer: Vorhören an
        dj.setPfl(0, true);
        CHECK(dj.deckA().value("pfl").toBool());
        // Controller: Pioneer DDJ-FLX4 (Nachrichten wie vom Gerät)
        {
            DjMidi midi(&dj);
            midi.usePreset(DjMidi::Model::Flx4);
            std::vector<std::vector<unsigned char>> sent;
            midi.setOutputHook([&](const std::vector<unsigned char>& m) { sent.push_back(m); });
            dj.setTempoRange(0, 8.0);
            midi.handle(0xB0, 0x00, 0x7F);   // Tempo-Fader ganz unten (MSB) …
            midi.handle(0xB0, 0x20, 0x7F);   // … und LSB: +8 %
            CHECK(std::abs(dj.deckA().value("tempo").toDouble() - 8.0) < 1e-6);
            midi.handle(0xB0, 0x00, 0x40);
            midi.handle(0xB0, 0x20, 0x00);   // Mitte: 0 %
            CHECK(std::abs(dj.deckA().value("tempo").toDouble()) < 0.05);
            midi.handle(0x97, 0x01, 0x7F);   // Pad 2 (Hot Cue B) setzen
            CHECK(dj.deckA().value("hot").toList().at(1).toDouble() >= 0);
            midi.handle(0x98, 0x01, 0x7F);   // Shift + Pad 2: löschen
            CHECK(dj.deckA().value("hot").toList().at(1).toDouble() < 0);
            midi.handle(0x90, 0x54, 0x7F);   // CUE (Kopfhörer) aus
            CHECK(!dj.deckA().value("pfl").toBool());
            midi.handle(0xB6, 0x1F, 0x00);
            midi.handle(0xB6, 0x3F, 0x00);   // Crossfader ganz links
            CHECK(std::abs(dj.crossfader() + 1.0) < 1e-6);
            midi.handle(0x97, 0x64, 0x7F);   // Beat-Loop-Pad: 4 Schläge
            CHECK(dj.deckA().value("looping").toBool() && dj.deckA().value("loopBeats").toDouble() == 4.0);
            midi.handle(0x90, 0x4D, 0x7F);   // Reloop/Exit
            CHECK(!dj.deckA().value("looping").toBool());
            midi.handle(0x90, 0x0B, 0x7F);   // Play
            CHECK(dj.deckA().value("playing").toBool());
            midi.handle(0x90, 0x0B, 0x00);   // Loslassen ändert nichts
            CHECK(dj.deckA().value("playing").toBool());
            midi.updateLeds(true);
            bool playLed = false;
            for (const auto& m : sent)
                if (m.size() == 3 && m[0] == 0x90 && m[1] == 0x0B && m[2] == 0x7F) playLed = true;
            CHECK(playLed);
            midi.handle(0x90, 0x0B, 0x7F);   // Pause
            CHECK(!dj.deckA().value("playing").toBool());
            midi.handle(0x97, 0x72, 0x7F);   // Key-Shift-Pad 3: +2 Halbtöne
            CHECK(dj.deckA().value("keyShift").toInt() == 2 && dj.deckA().value("keyLock").toBool());
            midi.handle(0x97, 0x70, 0x7F);   // Pad 1: zurück
            CHECK(dj.deckA().value("keyShift").toInt() == 0);
            midi.handle(0x97, 0x31, 0x7F);   // Sampler-Pad 2
            CHECK(dj.sampler().at(1).toMap().value("playing").toBool());
            midi.handle(0x98, 0x31, 0x7F);   // Shift: stoppen
            CHECK(!dj.sampler().at(1).toMap().value("playing").toBool());
            // Pad FX (Seite 1/2): Effekt nur solange gedrückt, Beat-FX danach wie vorher
            dj.setFx(0, 1.0, 0.5, 2);
            dj.setFxOn(false);
            midi.handle(0x97, 0x10, 0x7F);   // Pad FX 1, Pad 1: Slip Loop 1/8
            CHECK(dj.mixer().fxOn() && dj.heldPadFx() == 0);
            CHECK(dj.padFxSlots().at(0).toMap().value("active").toBool());
            midi.handle(0x97, 0x10, 0x00);
            CHECK(!dj.mixer().fxOn() && dj.heldPadFx() == -1 && dj.fxType() == 0);
            midi.handle(0x97, 0x51, 0x7F);   // Pad FX 2 (Shift + Pad FX), Pad 2: Crush
            CHECK(dj.heldPadFx() == 9 && dj.padFxSlots().at(9).toMap().value("type").toInt() == static_cast<int>(DjFx::Crush));
            midi.handle(0x97, 0x51, 0x00);
            CHECK(!dj.mixer().fxOn());
            dj.setPadFxSlot(3, static_cast<int>(DjFx::Echo), 2.0, 0.4);
            CHECK(dj.padFxSlots().at(3).toMap().value("value").toString() == "2");
            dj.resetPadFx();
            CHECK(dj.padFxSlots().at(3).toMap().value("type").toInt() == static_cast<int>(DjFx::Roll));
            // Stems am FLX4 (Standard: Keyboard-Modus = Shift + HOT CUE)
            dj.setStemPads(0);
            midi.handle(0x97, 0x40, 0x7F);   // Pad 1: Gesang aus
            CHECK(!dj.mixer().stem(0, DjStem::Vocals));
            midi.handle(0x97, 0x40, 0x7F);   // nochmal: an
            CHECK(dj.mixer().stem(0, DjStem::Vocals));
            midi.handle(0x97, 0x45, 0x7F);   // Pad 6 halten: nur Schlagzeug
            CHECK(dj.mixer().stem(0, DjStem::Drums) && !dj.mixer().stem(0, DjStem::Vocals) && !dj.mixer().stem(0, DjStem::Bass));
            midi.handle(0x97, 0x45, 0x00);   // loslassen: alles wie vorher
            CHECK(dj.mixer().stem(0, DjStem::Vocals) && dj.mixer().stem(0, DjStem::Bass) && dj.mixer().stem(0, DjStem::Inst));
            dj.setStemPads(1);               // Stems auf Beat Loop
            midi.handle(0x97, 0x61, 0x7F);
            CHECK(!dj.mixer().stem(0, DjStem::Drums));
            midi.handle(0x97, 0x61, 0x7F);
            dj.setStemPads(0);
            // Stems auf dem CFX-Regler: links Acapella, rechts Instrumental
            dj.setStemFx(0, -1.0);
            CHECK(dj.mixer().stemLevel(0, DjStem::Vocals) == 1.0 && dj.mixer().stemLevel(0, DjStem::Drums) == 0.0);
            dj.setStemFx(0, 0.5);
            CHECK(std::abs(dj.mixer().stemLevel(0, DjStem::Vocals) - 0.5) < 1e-6 && dj.mixer().stemLevel(0, DjStem::Bass) == 1.0);
            dj.setStemFx(0, 0.0);
            const double z = dj.waveZoom();
            midi.handle(0xB6, 0x64, 0x01);   // Shift + Browse: Zoom
            CHECK(dj.waveZoom() < z);
            // MIDI-Learn: beliebiger Controller
            midi.usePreset(DjMidi::Model::None);
            midi.learn(QStringLiteral("fader"), 1);
            midi.handle(0xB3, 0x07, 10);
            CHECK(midi.mappings().size() == 1 && midi.learning().isEmpty());
            midi.handle(0xB3, 0x07, 0);
            CHECK(dj.deckB().value("fader").toDouble() == 0.0);
            midi.clearMappings();
            // DDJ-FLX6: andere Nummern, Decks 3/4 unbelegt, feineres Jog-Rad
            midi.usePreset(DjMidi::Model::Flx6);
            const double cross = dj.crossfader(), fader = dj.deckA().value("fader").toDouble();
            midi.handle(0xB2, 0x13, 0x10);
            midi.handle(0xB2, 0x33, 0x00);   // Kanalzug 3: nichts
            CHECK(dj.crossfader() == cross && dj.deckA().value("fader").toDouble() == fader);
            const bool fx = dj.fxOn();
            midi.handle(0x94, 0x48, 0x7F);   // zweite Beat-FX-Taste
            CHECK(dj.fxOn() != fx);
            midi.handle(0x94, 0x48, 0x00);
            CHECK(dj.fxOn() != fx);
            midi.handle(0x94, 0x1D, 0x7F);   // FX auf Kanal 2
            CHECK(dj.fxTarget() == 1);
            const double beats = dj.fxBeats();
            midi.handle(0x94, 0x06, 0x7F);
            CHECK(dj.fxBeats() < beats);
            dj.setFxOn(fx);
            midi.handle(0x90, 0x3D, 0x7F);   // MEMORY: Hot Cue A
            CHECK(dj.deckA().value("hot").toList().at(0).toDouble() >= 0);
            auto cues = [&] {
                int n = 0;
                for (const QVariant& v : dj.deckA().value("hot").toList()) n += v.toDouble() >= 0;
                return n;
            };
            const int cuesBefore = cues();
            midi.handle(0x90, 0x3E, 0x7F);   // Shift + MEMORY: letzten löschen
            CHECK(cues() == cuesBefore - 1);
            const bool quant = dj.quantize();
            midi.handle(0x90, 0x5D, 0x7F);
            CHECK(dj.quantize() != quant);
            dj.setQuantize(quant);
            midi.usePreset(DjMidi::Model::Ddj400);
            midi.handle(0xB6, 0x1F, 0x7F);
            midi.handle(0xB6, 0x3F, 0x7F);
            CHECK(std::abs(dj.crossfader() - 1.0) < 1e-6);
            midi.handle(0xB6, 0x1F, 0x00);
            midi.handle(0xB6, 0x3F, 0x00);
            midi.usePreset(DjMidi::Model::Flx4);
        }
        // Fremde Bibliotheken: rekordbox-XML und iTunes-Library.xml
        {
            QString loc = QUrl::fromLocalFile(song).toString(QUrl::FullyEncoded);
            loc.replace(QStringLiteral("file://"), QStringLiteral("file://localhost"));
            QFile rb(dir.filePath("rekordbox.xml"));
            CHECK(rb.open(QIODevice::WriteOnly));
            rb.write(QStringLiteral(
                         "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<DJ_PLAYLISTS Version=\"1.0.0\"><PRODUCT Name=\"rekordbox\"/>"
                         "<COLLECTION Entries=\"2\">"
                         "<TRACK TrackID=\"7\" Name=\"Movin' To The Sun\" Artist=\"HUGEL\" Genre=\"House\" AverageBpm=\"138.00\" "
                         "Tonality=\"Fm\" Rating=\"204\" TotalTime=\"6\" Location=\"%1\">"
                         "<TEMPO Inizio=\"0.025\" Bpm=\"138.00\" Metro=\"4/4\" Battito=\"1\"/>"
                         "<POSITION_MARK Name=\"\" Type=\"0\" Start=\"1.5\" Num=\"2\"/></TRACK>"
                         "<TRACK TrackID=\"8\" Name=\"Stream\" Location=\"\"/>"
                         "</COLLECTION><PLAYLISTS><NODE Type=\"0\" Name=\"ROOT\"><NODE Type=\"0\" Name=\"Sets\">"
                         "<NODE Name=\"Sommer\" Type=\"1\" KeyType=\"0\" Entries=\"1\"><TRACK Key=\"7\"/></NODE>"
                         "</NODE></NODE></PLAYLISTS></DJ_PLAYLISTS>")
                         .arg(loc)
                         .toUtf8());
            rb.close();
            CHECK(dj.importLibraryXml(QUrl::fromLocalFile(rb.fileName())) == 1);
            const QVariantMap t = dj.trackInfo(song);
            CHECK(t.value("title").toString() == QStringLiteral("Movin' To The Sun"));
            CHECK(std::abs(t.value("bpm").toDouble() - 138.0) < 1e-9);
            CHECK(t.value("keyName").toString().startsWith(QStringLiteral("f")));   // f-Moll
            CHECK(t.value("rating").toInt() == 4 && t.value("genre").toString() == QStringLiteral("House"));
            bool found = false;
            for (const QVariant& v : dj.playlists())
                if (v.toMap().value("name").toString() == QStringLiteral("Sets / Sommer")) found = true;
            CHECK(found);
            // Raster aus rekordbox gilt sofort im Deck
            CHECK(std::abs(dj.deckA().value("bpm").toDouble() - 138.0) < 1e-9);
            CHECK(std::abs(dj.mixer().hotCue(0, 2) - 1.5) < 1e-9 || dj.trackInfo(song).value("hotCount").toInt() >= 1);

            QFile it(dir.filePath("Library.xml"));
            CHECK(it.open(QIODevice::WriteOnly));
            it.write(QStringLiteral(
                         "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>Tracks</key><dict>"
                         "<key>42</key><dict><key>Track ID</key><integer>42</integer><key>Name</key><string>Mono</string>"
                         "<key>Artist</key><string>Test</string><key>Total Time</key><integer>4000</integer>"
                         "<key>Location</key><string>%1</string></dict>"
                         "<key>43</key><dict><key>Track ID</key><integer>43</integer><key>Name</key><string>Nur Stream</string></dict>"
                         "</dict><key>Playlists</key><array>"
                         "<dict><key>Name</key><string>Mediathek</string><key>Master</key><true/><key>Playlist Items</key><array>"
                         "<dict><key>Track ID</key><integer>42</integer></dict></array></dict>"
                         "<dict><key>Name</key><string>Lieblinge</string><key>Playlist Items</key><array>"
                         "<dict><key>Track ID</key><integer>42</integer></dict></array></dict>"
                         "</array></dict></plist>")
                         .arg(QUrl::fromLocalFile(dir.filePath("mono.wav")).toString(QUrl::FullyEncoded))
                         .toUtf8());
            it.close();
            CHECK(dj.importLibraryXml(QUrl::fromLocalFile(it.fileName())) == 1);
            CHECK(dj.trackInfo(dir.filePath("mono.wav")).value("artist").toString() == QStringLiteral("Test"));
            found = false;
            for (const QVariant& v : dj.playlists())
                if (v.toMap().value("name").toString() == QStringLiteral("Lieblinge")) found = v.toMap().value("count").toInt() == 1;
            CHECK(found);
            dj.removeTrack(dir.filePath("mono.wav"));
        }
        dj.removeTrack(song);
        CHECK(dj.library().isEmpty());
        host.discardRecovery();
    }
    // ------------------------------------------- Live-Modus: Szenen, Mischpult, Ausgabe
    {
        CHECK(loggx::liveProtocolAvailable("rtmp"));
        CHECK(loggx::liveProtocolAvailable("rtmps") && loggx::liveProtocolAvailable("https"));   // FFmpeg ohne Netz gebaut?
        // Chat-Zeile, Kanalname, Platzhalter
        LiveChatLine line;
        CHECK(LiveChat::parse(QStringLiteral("@badge-info=;color=#FF0000;display-name=Max_M;x=1 :max_m!max_m@max_m.tmi.twitch.tv PRIVMSG #kanal :Hallo :) <b>"), &line));
        CHECK(line.name == QStringLiteral("Max_M") && line.text == QStringLiteral("Hallo :) <b>") && line.color == QColor(255, 0, 0));
        CHECK(!LiveChat::parse(QStringLiteral(":tmi.twitch.tv 001 justinfan1 :Welcome"), &line));
        CHECK(LiveChat::cleanChannel(QStringLiteral("https://www.twitch.tv/Mein_Kanal/")) == QStringLiteral("mein_kanal"));
        CHECK(!LiveChat::cleanChannel(QStringLiteral("a\r\nQUIT")).contains(QLatin1Char('\n')));
        LiveContext ctx;
        ctx.seconds = 3725;
        ctx.song = QStringLiteral("Lied");
        CHECK(liveExpandText(QStringLiteral("{live} {song}"), ctx) == QStringLiteral("1:02:05 Lied"));
        CHECK(!liveExpandText(QStringLiteral("{bis 20:15}"), ctx).contains(QLatin1Char('{')));
        CHECK(liveExpandText(QStringLiteral("{bis quatsch} {bis"), ctx) == QStringLiteral("{bis quatsch} {bis"));
        // Greenscreen
        QImage g(4, 1, QImage::Format_ARGB32);
        g.setPixelColor(0, 0, QColor(0, 200, 60));
        g.setPixelColor(1, 0, QColor(20, 150, 50));
        g.setPixelColor(2, 0, QColor(220, 170, 140));
        g.setPixelColor(3, 0, QColor(30, 30, 30));
        liveChromaKey(g, QColor(0, 200, 60), 0.35);
        CHECK(qAlpha(g.pixel(0, 0)) == 0 && qAlpha(g.pixel(1, 0)) < 128 && qAlpha(g.pixel(2, 0)) == 255 && qAlpha(g.pixel(3, 0)) == 255);
        // Mischpult: Pegel, Stumm, Abtastrate, Begrenzer, Gate
        {
            LiveMixer m;
            std::vector<float> in(44100 * 2), out(48000 * 2);
            for (int i = 0; i < 44100; ++i) in[i * 2] = in[i * 2 + 1] = 0.5f * static_cast<float>(std::sin(2 * 3.14159265 * 1000 * i / 44100.0));
            m.set(LiveMixer::Mic, {-6.0206, false, 0, false, -45});
            double rms = 0;
            int zero = 0, cnt = 0;
            float prev = 0;
            for (int k = 0; k < 100; ++k) {
                m.push(LiveMixer::Mic, in.data() + k * 441 * 2, 441, 44100);
                m.mix(out.data(), 480);
                if (k < 40) continue;
                for (int i = 0; i < 480; ++i) {
                    rms += out[i * 2] * out[i * 2];
                    zero += prev <= 0 && out[i * 2] > 0;
                    prev = out[i * 2];
                    ++cnt;
                }
            }
            std::printf("Mischpult: Effektivwert %.4f, %d Schwingungen in %.2f s\n", std::sqrt(rms / cnt), zero, cnt / 48000.0);
            CHECK(std::abs(std::sqrt(rms / cnt) - 0.25 / std::sqrt(2.0)) < 0.004 && std::abs(zero - 600) <= 2);
            std::vector<float> loud(480 * 2, 0.9f);
            m.set(LiveMixer::Desktop, {12, false, 0, false, -45});
            for (int k = 0; k < 60; ++k) m.push(LiveMixer::Desktop, loud.data(), 480), m.mix(out.data(), 480);
            float peak = 0;
            for (int i = 0; i < 960; ++i) peak = std::max(peak, std::abs(out[i]));
            CHECK(peak <= 0.951f && peak > 0.5f);
        }
        enterGuiApartment();   // Windows: wie im echten Programm ist der GUI-Thread eine STA
        LiveStudio* ls = new LiveStudio(nullptr, nullptr, dir.filePath("live.json"));
        ls->changeSettings({{"width", 640}, {"height", 360}, {"fps", 30}, {"videoKbps", 1500}, {"transition", 0}, {"globalKeys", false}, {"replaySeconds", 10}});
        ls->setAudio(LiveMixer::Mic, {{"device", "-"}});
        ls->setAudio(LiveMixer::Desktop, {{"device", "-"}});
        ls->setAudio(LiveMixer::Dj, {{"mute", false}});
        QImage red(320, 180, QImage::Format_RGB32), blue = red;
        red.fill(QColor(220, 20, 20));
        blue.fill(QColor(20, 20, 220));
        ls->testInput("screen:R")->push(red);
        ls->testInput("camera:B")->push(blue);
        const QString first = ls->currentScene();
        const QString s1 = ls->addSource({{"type", "screen"}, {"device", "R"}});
        const QString cam = ls->addSource({{"type", "camera"}, {"device", "B"}, {"fit", 1}, {"x", 0.75}, {"y", 0.75}, {"w", 0.25}, {"h", 0.25}});
        CHECK(!s1.isEmpty() && !cam.isEmpty() && ls->sourceAt(0.9, 0.9) == cam && ls->sourceAt(0.1, 0.1) == s1);
        const QString second = ls->addScene("Kamera");
        ls->addSource({{"type", "camera"}, {"device", "B"}, {"fit", 1}, {"x", 0.0}, {"y", 0.0}, {"w", 1.0}, {"h", 1.0}});
        ls->selectScene(0);
        CHECK(ls->currentScene() == first && ls->programScene() == first);
        ls->setActive(true);
        CHECK(waitFor([&] { return ls->image(false).size() == QSize(640, 360) && qRed(ls->image(false).pixel(100, 100)) > 200; }, 5000));
        CHECK(qBlue(ls->image(false).pixel(600, 330)) > 200);
        CHECK(!ls->startStreaming());   // kein Ziel
        ls->setTarget(-1, {{"platform", "twitch"}});
        CHECK(!ls->startStreaming() && !ls->targets().first().toMap().value("error").toString().isEmpty());   // kein Schlüssel
        ls->setTarget(0, {{"enabled", false}});
        const QString flv = dir.filePath("live.flv");
        ls->setTarget(-1, {{"platform", "custom"}, {"server", QUrl::fromLocalFile(flv).toString()}});
        CHECK(ls->startStreaming() && ls->startRecording());
        ls->setReplay(true);
        QElapsedTimer run;
        run.start();
        double phase = 0;
        std::vector<float> tone(960 * 2);
        const auto feed = [&](double until) {   // Ton wie vom DJ-Modus, im Takt
            static double fed = 0;
            waitFor([&] {
                while (fed < run.elapsed() / 1000.0) {
                    for (int i = 0; i < 960; ++i, phase += 2 * 3.14159265 * 440 / 48000) tone[i * 2] = tone[i * 2 + 1] = 0.3f * static_cast<float>(std::sin(phase));
                    ls->mixer().push(LiveMixer::Dj, tone.data(), 960);
                    fed += 0.02;
                }
                return run.elapsed() / 1000.0 >= until;
            }, 20000);
        };
        feed(2.0);
        ls->setCurrentScene(second);
        feed(4.0);
        CHECK(qBlue(ls->image(false).pixel(100, 100)) > 200);
        const QString rep = ls->saveReplay();
        const QVariantMap st = ls->stats();
        ls->stopRecording();
        ls->stopStreaming();
        ls->setReplay(false);
        CHECK(waitFor([&] { return !ls->busy(); }, 15000));
        const QString rec = ls->lastFile().toLocalFile();
        std::printf("Live: %s, %.0f fps, %.1f ms je Bild, Rückstand %d/%d\n", qPrintable(st.value("encoder").toString()), st.value("fps").toDouble(), st.value("renderMs").toDouble(), st.value("lagged").toInt(), st.value("skipped").toInt());
        for (const QString& f : {flv, rec, rep}) {
            loggx::MediaAsset a;
            CHECK(loggx::probeMedia(f.toStdString(), a));
            std::printf("  %s: %dx%d, %.2f s, Ton %d\n", qPrintable(QFileInfo(f).suffix()), a.width, a.height, a.duration / 1e6, a.hasAudio);
            CHECK(a.width == 640 && a.height == 360 && a.hasAudio && a.duration > 2'800'000 && a.duration < 6'500'000);
            loggx::VideoReader r;
            std::vector<std::uint8_t> px;
            CHECK(r.open(f.toStdString()));
            CHECK(r.frameAt(700'000, 640, 360, px) && px[(100 * 640 + 100) * 4] > 180 && px[(330 * 640 + 600) * 4 + 2] > 180);
            CHECK(r.frameAt(2'700'000, 640, 360, px) && px[(100 * 640 + 100) * 4 + 2] > 180);
            loggx::AudioReader ar;
            std::vector<float> au(48000 * 2);
            CHECK(ar.open(f.toStdString(), 48000));
            ar.seek(1'500'000);
            CHECK(ar.read(au.data(), 48000) == 48000);
            double e = 0;
            for (float v : au) e += v * v;
            CHECK(std::abs(std::sqrt(e / 96000) - 0.3 / std::sqrt(2.0)) < 0.03);
        }
        QFile::remove(rec);
        QFile::remove(rep);
        // Studio-Modus: Vorschau ändert die Sendung erst mit „Auf Sendung“
        ls->setStudioMode(true);
        ls->setCurrentScene(first);
        CHECK(ls->programScene() == second && ls->currentScene() == first);
        CHECK(waitFor([&] { return !ls->image(true).isNull() && qRed(ls->image(true).pixel(100, 100)) > 200; }, 3000) && qBlue(ls->image(false).pixel(100, 100)) > 200);
        ls->takeToProgram();
        CHECK(ls->programScene() == first && ls->currentScene() == second);
        ls->setupGaming(-1, -1);
        CHECK(ls->scenes().size() >= 6);
        const int count = static_cast<int>(ls->scenes().size());
        ls->setTarget(0, {{"key", "geheim-123"}, {"remember", false}});
        delete ls;
        {   // gespeichert, aber ohne den Schlüssel
            QFile f(dir.filePath("live.json"));
            CHECK(f.open(QIODevice::ReadOnly));
            CHECK(!f.readAll().contains("geheim"));
            LiveStudio again(nullptr, nullptr, dir.filePath("live.json"));
            CHECK(again.scenes().size() == count && again.targets().size() == 2 && !again.targets().first().toMap().value("hasKey").toBool());
        }
    }
    return finish("test_app");
}
