// AppController: Vorschauqualität, Projektformat, Dateien hineinziehen,
// Kopieren/Einfügen, Standbild-Export und Mikrofon-Aufnahme.
#include <algorithm>
#include <cmath>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QMediaDevices>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>

#include <QCryptographicHash>
#include <QDateTime>
#include <QStandardPaths>

#include "AppController.h"
#include "Workers.h"
#include "GpuGl.h"
#include "MicRecorder.h"
#include <QAudioSink>
#include <QBuffer>
#include "TitleRenderer.h"
#include "loggx/core/Midi.h"

using namespace loggx;

namespace {

QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }

bool isVideoAsset(const MediaAsset& a) { return a.hasVideo || a.isStill; }

// Spur für ein Medium: gewünschte Spur, wenn sie passt, sonst die übliche
// (Bild auf die unterste Videospur, Ton auf die oberste Audiospur); fehlt
// eine passende Spur, wird sie angelegt.
std::string trackFor(Project& p, const MediaAsset& asset, int wanted) {
    const TrackKind kind = isVideoAsset(asset) ? TrackKind::Video : TrackKind::Audio;
    if (wanted >= 0 && wanted < static_cast<int>(p.tracks.size()) &&
        p.tracks[static_cast<std::size_t>(wanted)].kind == kind)
        return p.tracks[static_cast<std::size_t>(wanted)].id;
    std::string found;
    for (const auto& t : p.tracks) {
        if (t.kind != kind) continue;
        found = t.id;
        if (kind == TrackKind::Audio) break;   // oberste Audiospur
    }
    return found.empty() ? p.addTrack(kind) : found;
}

}  // namespace

// ------------------------------------------------------------- Vorschau

void AppController::setPreviewQuality(int quality) {
    quality = std::clamp(quality, 0, 3);
    if (quality == m_previewQuality) return;
    m_previewQuality = quality;
    QSettings().setValue(QStringLiteral("preview/quality"), quality);
    emit adminChanged();
    requestFrame();
}

void AppController::setViewerSize(int width, int height) {
    if (width < 16 || height < 16 || (width == m_viewerW && height == m_viewerH)) return;
    const bool grew = width > m_viewerW || height > m_viewerH;
    m_viewerW = width;
    m_viewerH = height;
    if (grew || m_previewQuality == 0) requestFrame();
}

void AppController::requestFrame() {
    const double pw = std::max(16, m_project.width), ph = std::max(16, m_project.height);
    double scale = 1.0;
    switch (m_previewQuality) {
    case 1: scale = 1.0; break;
    case 2: scale = 0.5; break;
    case 3: scale = 0.25; break;
    default: {
        // So groß wie die Vorschaufläche, nie größer als das Projekt.
        const double vw = m_viewerW > 0 ? m_viewerW : 1280, vh = m_viewerH > 0 ? m_viewerH : 720;
        scale = std::min({vw / pw, vh / ph, 1.0});
        if (m_playing) scale *= m_playScale;
        break;
    }
    }
    const int w = std::max(2, static_cast<int>(std::lround(pw * scale)) & ~1);
    const int h = std::max(2, static_cast<int>(std::lround(ph * scale)) & ~1);
    m_preview.request(m_shared, m_position, w, h);
    const QString size = QStringLiteral("%1×%2").arg(w).arg(h);
    if (size != m_previewSize) {
        m_previewSize = size;
        emit statsChanged();
    }
}

void AppController::setBeatsPerBar(int beats) {
    beats = std::clamp(beats, 1, 12);
    if (beats == m_project.beatsPerBar) return;
    apply([&](Project& p) {
        p.beatsPerBar = beats;
        return true;
    });
}

// -------------------------------------------------- Dateien hineinziehen

QString AppController::dropFiles(const QList<QUrl>& urls, int trackIndex, double seconds) {
    QString projectPath;
    QStringList midiFiles, mediaFiles;
    for (const QUrl& url : urls) {
        const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
        if (path.isEmpty()) continue;
        const QString ext = QFileInfo(path).suffix().toLower();
        if (ext == QLatin1String("loggx"))
            projectPath = path;
        else if (ext == QLatin1String("mid") || ext == QLatin1String("midi"))
            midiFiles << path;
        else if (QFileInfo(path).isFile())
            mediaFiles << path;
    }

    // Erst prüfen (ohne das Projekt anzufassen), dann alles in einem Schritt.
    struct Item {
        QString path;
        std::string existingId;
        MediaAsset asset;
    };
    std::vector<Item> items;
    QStringList failed;
    for (const QString& path : mediaFiles) {
        Item item{path, {}, {}};
        for (const auto& a : m_project.assets)
            if (qstr(a.path) == path) item.existingId = a.id;
        if (item.existingId.empty()) {
            std::string error;
            if (!probeMedia(str(path), item.asset, &error)) {
                failed << QFileInfo(path).fileName();
                continue;
            }
        }
        items.push_back(std::move(item));
    }

    TimeUs at = seconds < 0 ? m_position : static_cast<TimeUs>(seconds * 1e6);
    int imported = 0, placed = 0;
    std::string lastClip;
    if (!items.empty()) {
        apply([&](Project& p) {
            bool changed = false;
            for (auto& item : items) {
                std::string id = item.existingId;
                if (id.empty()) {
                    id = p.addAsset(item.asset);
                    ++imported;
                    changed = true;
                }
                if (trackIndex < -1) continue;
                const MediaAsset* asset = p.findAsset(id);
                if (!asset) continue;
                const std::string trackId = trackFor(p, *asset, trackIndex);
                const std::string clipId = p.addClip(trackId, id, at);
                if (clipId.empty()) continue;
                at = p.findClip(clipId)->end();   // mehrere Dateien hintereinander
                lastClip = clipId;
                ++placed;
                changed = true;
            }
            return changed;
        });
    }
    for (const QString& path : midiFiles) {
        MidiImportResult res;
        std::string error;
        const TimeUs midiAt = at;
        if (apply([&](Project& p) { return importMidi(str(path), p, midiAt, &res, &error); }))
            ++placed;
        else
            failed << QFileInfo(path).fileName();
    }
    if (!lastClip.empty()) setSelectedClipId(qstr(lastClip));

    if (!failed.isEmpty())
        setStatus(tr("Nicht lesbar: %1").arg(failed.join(QStringLiteral(", "))));
    else if (placed > 0)
        setStatus(tr("%1 Datei(en) in die Timeline gelegt").arg(placed));
    else if (imported > 0)
        setStatus(tr("%1 Datei(en) importiert").arg(imported));
    return projectPath;
}

// ------------------------------------------ Kopieren, Einfügen, Standbild

bool AppController::copySelected() {
    const Track* owner = nullptr;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected), &owner);
    if (!c) {
        setStatus(tr("Zuerst einen Clip auswählen"));
        return false;
    }
    m_clipboard = *c;
    m_clipboardKind = owner->kind;
    emit clipboardChanged();
    setStatus(tr("Clip kopiert"));
    return true;
}

bool AppController::pasteAtPlayhead() {
    if (!m_clipboard) return false;
    // Zielspur: Spur des ausgewählten Clips (wenn passend), sonst die erste passende.
    std::string trackId;
    const Track* owner = nullptr;
    if (!m_selected.isEmpty() && m_project.findClip(str(m_selected), &owner) && owner->kind == m_clipboardKind)
        trackId = owner->id;
    for (const auto& t : m_project.tracks)
        if (trackId.empty() && t.kind == m_clipboardKind) trackId = t.id;
    if (trackId.empty()) {
        setStatus(tr("Keine passende Spur zum Einfügen"));
        return false;
    }
    std::string newId;
    const Clip clip = *m_clipboard;
    const TimeUs at = m_position;
    const bool ok = apply([&](Project& p) {
        newId = p.pasteClip(clip, trackId, at);
        return !newId.empty();
    });
    if (ok) setSelectedClipId(qstr(newId));
    return ok;
}

bool AppController::duplicateSelected() {
    const Track* owner = nullptr;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected), &owner);
    if (!c) return false;
    const Clip clip = *c;
    const std::string trackId = owner->id;
    std::string newId;
    const bool ok = apply([&](Project& p) {
        newId = p.pasteClip(clip, trackId, clip.end());
        return !newId.empty();
    });
    if (ok) setSelectedClipId(qstr(newId));
    return ok;
}

bool AppController::exportStill(const QUrl& url) {
    QString path = url.toLocalFile();
    if (path.isEmpty()) return false;
    if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".png");
    Compositor compositor;
    compositor.setTitleRasterizer(qtTitleRasterizer());
    compositor.setProject(m_shared);
    std::vector<std::uint8_t> pixels;
    const int w = m_project.width, h = m_project.height;
    compositor.render(m_position, w, h, pixels);
    if (m_project.hdr) hlgToSdr(pixels.data(), static_cast<std::size_t>(w) * h);
    QImage image(pixels.data(), w, h, w * 4, QImage::Format_RGBA8888);
    const bool ok = image.convertToFormat(QImage::Format_RGB888).save(path);
    setStatus(ok ? tr("Standbild gespeichert (%1×%2)").arg(w).arg(h) : tr("Standbild konnte nicht gespeichert werden"));
    return ok;
}

// ------------------------------------------------------------- Mikrofon

QStringList AppController::audioInputs() const {
    QStringList list;
    for (const QAudioDevice& d : QMediaDevices::audioInputs()) list << d.description();
    return list;
}

void AppController::setAudioInput(int index) {
    if (index == m_audioInput) return;
    m_audioInput = std::max(0, index);
    QSettings().setValue(QStringLiteral("mic/input"), m_audioInput);
    emit micChanged();
}

bool AppController::startMicRecording() {
    if (m_mic || m_recording) return false;
    const QList<QAudioDevice> inputs = QMediaDevices::audioInputs();
    QAudioDevice device = QMediaDevices::defaultAudioInput();
    if (m_audioInput >= 0 && m_audioInput < inputs.size()) device = inputs[m_audioInput];
    if (device.isNull()) {
        setStatus(tr("Kein Mikrofon gefunden"));
        return false;
    }
    // Ordner: neben dem Projekt, sonst im Musikordner.
    QString folder;
    if (!m_filePath.isEmpty())
        folder = QFileInfo(m_filePath).absolutePath() + QLatin1Char('/') + projectName() + tr(" – Aufnahmen");
    else
        folder = QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/LoggX Aufnahmen");
    if (!QDir().mkpath(folder)) {
        setStatus(tr("Ordner für Aufnahmen kann nicht angelegt werden"));
        return false;
    }
    const QString path = folder + QLatin1Char('/') +
                         tr("Aufnahme %1.wav").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")));
    auto* mic = new MicRecorder(this);
    QString error;
    if (!mic->start(device, path, &error)) {
        delete mic;
        setStatus(tr("Aufnahme nicht möglich: %1").arg(error));
        return false;
    }
    m_mic = mic;
    m_micStart = m_position;
    m_micAutoLatency = mic->bufferSeconds();
    auto* meter = new QTimer(mic);
    connect(meter, &QTimer::timeout, this, [this] {
        if (!m_mic) return;
        m_micLevel = m_mic->takePeak();
        emit micLevelChanged();
    });
    meter->start(50);
    emit micChanged();
    play();   // Projekt läuft mit (Kopfhörer verhindern Rückkopplung)
    // Ab hier ist die Projektzeit hörbar: so viel hat das Mikrofon schon geliefert
    m_micFramesAtPlay = mic->frames();
    if (m_sink) {
        const QAudioFormat f = m_sink->format();
        if (f.bytesPerFrame() > 0 && f.sampleRate() > 0)
            m_micAutoLatency += static_cast<double>(m_sink->bufferSize()) / f.bytesPerFrame() / f.sampleRate();
    }
    setStatus(tr("Mikrofon nimmt auf: %1").arg(device.description()));
    return true;
}

void AppController::stopMicRecording() {
    if (!m_mic) return;
    pause();
    const double seconds = m_mic->seconds();
    const int micRate = m_mic->sampleRate();
    const QString path = m_mic->stop();
    m_mic->deleteLater();
    m_mic = nullptr;
    m_micLevel = 0.0;
    emit micLevelChanged();
    emit micChanged();
    if (seconds < 0.1) {
        QFile::remove(path);
        setStatus(tr("Aufnahme zu kurz – verworfen"));
        return;
    }
    MediaAsset asset;
    std::string error;
    if (!probeMedia(str(path), asset, &error)) {
        setStatus(tr("Aufnahme gespeichert, aber nicht lesbar: %1").arg(qstr(error)));
        return;
    }
    // Zielspur: ausgewählte Audiospur, sonst die erste Audiospur mit Platz,
    // sonst eine neue Spur „Aufnahme“.
    const Track* owner = nullptr;
    std::string wanted;
    if (!m_selected.isEmpty() && m_project.findClip(str(m_selected), &owner) && owner->kind == TrackKind::Audio)
        wanted = owner->id;
    // Latenzausgleich: Anfang der Datei überspringen, damit das Gesungene/Gespielte
    // dort liegt, wo es beim Hören hingehörte
    const double latency = m_recordLatencyMs >= 0 ? m_recordLatencyMs / 1000.0 : m_micAutoLatency;
    const double offsetSec = micOffsetSeconds(m_micFramesAtPlay, micRate, latency);
    const TimeUs offset = static_cast<TimeUs>(offsetSec * kSecond);
    const TimeUs start = m_micStart + std::max<TimeUs>(0, -offset);
    std::string clipId;
    apply([&](Project& p) {
        const std::string assetId = p.addAsset(asset);
        const TimeUs duration = p.findAsset(assetId)->duration;
        std::string trackId;
        if (const Track* t = wanted.empty() ? nullptr : p.findTrack(wanted); t && p.rangeFree(*t, start, duration))
            trackId = t->id;
        for (const auto& t : p.tracks)
            if (trackId.empty() && t.kind == TrackKind::Audio && p.rangeFree(t, start, duration)) trackId = t.id;
        if (trackId.empty()) trackId = p.addTrack(TrackKind::Audio, tr("Aufnahme").toStdString());
        clipId = p.addClip(trackId, assetId, start);
        if (Clip* c = p.findClip(clipId); c && offset > 0 && c->duration > offset + kMinClipDuration) {
            c->in += offset;
            c->duration -= offset;
        }
        return true;
    });
    if (!clipId.empty()) setSelectedClipId(qstr(clipId));
    setStatus(tr("Aufnahme eingefügt (%1 s, Latenz ausgeglichen: %2 ms)").arg(QString::number(seconds, 'f', 1)).arg(std::lround(offsetSec * 1000)));
}

double AppController::micOffsetSeconds(qint64 f0, int rate, double latencySec) {
    return (rate > 0 ? static_cast<double>(f0) / rate : 0.0) + latencySec;
}

void AppController::setRecordLatencyMs(int ms) {
    m_recordLatencyMs = std::clamp(ms, -1, 1000);
    QSettings().setValue(QStringLiteral("mic/latencyMs"), m_recordLatencyMs);
    emit micChanged();
}

int AppController::recordLatencyAutoMs() const {
    // Schätzung ohne laufende Aufnahme: Ausgabepuffer (100 ms) + typischer Eingangspuffer
    if (m_micAutoLatency > 0) return static_cast<int>(std::lround(m_micAutoLatency * 1000));
    return 120;
}

// Messung über Lautsprecher und Mikrofon: 6 Klicks, Aufnahme, Einsätze suchen.
// Ergebnis = gleiche Rechnung wie bei der Aufnahme, nur aufgelöst nach der Latenz.
bool AppController::measureRecordLatency() {
    if (m_latencyProbe || m_mic || m_recording) return false;
    const QList<QAudioDevice> inputs = QMediaDevices::audioInputs();
    QAudioDevice in = QMediaDevices::defaultAudioInput();
    if (m_audioInput >= 0 && m_audioInput < inputs.size()) in = inputs[m_audioInput];
    const QAudioDevice out = QMediaDevices::defaultAudioOutput();
    if (in.isNull() || out.isNull()) {
        setStatus(tr("Für die Messung braucht es Mikrofon und Lautsprecher"));
        return false;
    }
    stopAudio();
    auto* probe = new QObject(this);
    m_latencyProbe = probe;
    emit micChanged();
    const QString path = QDir::temp().filePath(QStringLiteral("lxstudio-latenz.wav"));
    auto* mic = new MicRecorder(probe);
    QString error;
    if (!mic->start(in, path, &error)) {
        delete probe;
        m_latencyProbe = nullptr;
        emit micChanged();
        setStatus(tr("Messung nicht möglich: %1").arg(error));
        return false;
    }
    // Klickfolge: 0,3 s Stille, dann alle 0,4 s ein 2-ms-Klick (Stereo Float, 48 kHz)
    QAudioFormat f;
    f.setSampleRate(48000);
    f.setChannelCount(2);
    f.setSampleFormat(QAudioFormat::Float);
    if (!out.isFormatSupported(f)) f = out.preferredFormat();
    const int rate = f.sampleRate(), ch = f.channelCount();
    std::vector<double> clickAt;
    QByteArray pcm;
    {
        const int total = rate * 3;
        std::vector<float> buf(static_cast<std::size_t>(total) * ch, 0.0f);
        for (int k = 0; k < 6; ++k) {
            const int at = static_cast<int>(rate * (0.3 + 0.4 * k));
            clickAt.push_back(static_cast<double>(at) / rate);
            for (int i = 0; i < rate / 500; ++i)
                for (int c = 0; c < ch; ++c) buf[(static_cast<std::size_t>(at) + i) * ch + c] = (i % 2 ? -0.9f : 0.9f);
        }
        if (f.sampleFormat() == QAudioFormat::Float) {
            pcm = QByteArray(reinterpret_cast<const char*>(buf.data()), static_cast<qsizetype>(buf.size() * sizeof(float)));
        } else {
            std::vector<qint16> s16(buf.size());
            for (std::size_t i = 0; i < buf.size(); ++i) s16[i] = static_cast<qint16>(buf[i] * 32767);
            pcm = QByteArray(reinterpret_cast<const char*>(s16.data()), static_cast<qsizetype>(s16.size() * 2));
        }
    }
    auto* buffer = new QBuffer(probe);
    buffer->setData(pcm);
    buffer->open(QIODevice::ReadOnly);
    auto* sink = new QAudioSink(out, f, probe);
    sink->setBufferSize(static_cast<qsizetype>(rate / 10) * f.bytesPerFrame());   // wie die Wiedergabe
    QTimer::singleShot(250, probe, [this, probe, mic, sink, buffer, clickAt, path] {
        const qint64 f0 = mic->frames();
        sink->start(buffer);
        QTimer::singleShot(3300, probe, [this, probe, mic, sink, f0, clickAt, path] {
            sink->stop();
            const int micRate = mic->sampleRate();
            mic->stop();
            // Aufnahme lesen (Mono-Mix)
            std::vector<float> mono;
            {
                loggx::AudioReader r;
                if (r.open(str(path), micRate)) {
                    std::vector<float> b(8192 * 2);
                    for (;;) {
                        const std::size_t got = r.read(b.data(), 8192);
                        for (std::size_t i = 0; i < got; ++i) mono.push_back(0.5f * (b[i * 2] + b[i * 2 + 1]));
                        if (got < 8192) break;
                    }
                }
            }
            QFile::remove(path);
            const auto found = findClicks(mono.data(), mono.size(), micRate, 0.2);
            std::vector<double> lat;
            // jedem gefundenen Klick den passenden gesendeten zuordnen (Latenz 0…600 ms)
            for (double t : found)
                for (double c : clickAt) {
                    const double l = t - static_cast<double>(f0) / micRate - c;
                    if (l > -0.02 && l < 0.6) {
                        lat.push_back(l);
                        break;
                    }
                }
            probe->deleteLater();
            m_latencyProbe = nullptr;
            if (lat.size() < 3) {
                emit micChanged();
                setStatus(tr("Messung fehlgeschlagen – Klicks nicht gehört. Lautsprecher (keine Kopfhörer) etwas lauter stellen und noch einmal."));
                return;
            }
            std::sort(lat.begin(), lat.end());
            const int ms = static_cast<int>(std::lround(std::max(0.0, lat[lat.size() / 2]) * 1000));
            setRecordLatencyMs(ms);
            setStatus(tr("Latenz gemessen: %1 ms – wird bei jeder Aufnahme ausgeglichen").arg(ms));
        });
    });
    setStatus(tr("Latenz wird gemessen … (Klicks über die Lautsprecher)"));
    return true;
}

// ------------------------------------------------------------ Spuren

bool AppController::deleteTrack(int trackIndex) {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(m_project.tracks.size())) return false;
    const QString name = qstr(m_project.tracks[static_cast<std::size_t>(trackIndex)].name);
    const bool ok = apply([&](Project& p) {
        p.tracks.erase(p.tracks.begin() + trackIndex);
        return true;
    });
    if (ok) {
        if (!m_selected.isEmpty() && !m_project.findClip(str(m_selected))) setSelectedClipId(QString());
        setStatus(tr("Spur „%1“ gelöscht (Strg+Z holt sie zurück)").arg(name));
    }
    return ok;
}

bool AppController::renameTrack(int trackIndex, const QString& name) {
    const QString clean = name.trimmed();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(m_project.tracks.size()) || clean.isEmpty()) return false;
    return apply([&](Project& p) {
        p.tracks[static_cast<std::size_t>(trackIndex)].name = str(clean.left(60));
        return true;
    });
}

bool AppController::moveTrack(int trackIndex, int direction) {
    const int target = trackIndex + (direction < 0 ? -1 : 1);
    const int n = static_cast<int>(m_project.tracks.size());
    if (trackIndex < 0 || trackIndex >= n || target < 0 || target >= n) return false;
    return apply([&](Project& p) {
        std::swap(p.tracks[static_cast<std::size_t>(trackIndex)], p.tracks[static_cast<std::size_t>(target)]);
        return true;
    });
}

bool AppController::cutSelected() {
    if (!copySelected()) return false;
    deleteSelected(false);
    setStatus(tr("Clip ausgeschnitten"));
    return true;
}

bool AppController::openAudioInMusicEditor(const QString& path, double bpm) {
    if (!QFileInfo(path).isFile()) {
        setStatus(tr("Datei nicht gefunden: %1").arg(path));
        return false;
    }
    newFromTemplate(true, 1920, 1080, 30, bpm > 0 ? bpm : 120.0);
    m_project.name = str(QFileInfo(path).completeBaseName());
    dropFiles({QUrl::fromLocalFile(path)}, -1, 0.0);
    // Projekt-Tempo = Tempo des Songs: Raster passt sofort
    setDirty(true);
    emit fileChanged();
    setStatus(tr("„%1“ im Musik-Editor geöffnet").arg(QFileInfo(path).completeBaseName()));
    return true;
}

// ------------------------------------------------------------ Grafikkarte

bool AppController::gpuRenderingOn() const { return loggx::gpuRendering(); }
void AppController::setGpuRenderingOn(bool on) {
    loggx::setGpuRendering(on);
    QSettings().setValue(QStringLiteral("gpu/render"), on);
    emit gpuChanged();
    requestFrame();
}
bool AppController::previewProxies() const { return PreviewWorker::useProxies(); }
void AppController::setPreviewProxies(bool on) {
    PreviewWorker::setUseProxies(on);
    QSettings().setValue(QStringLiteral("preview/proxies"), on);
    emit gpuChanged();
    requestFrame();
    if (on) createProxies(false);
}

int AppController::createProxies(bool all) {
    if (m_task) return 0;
    struct Job {
        std::string assetId, path, out;
    };
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/proxies");
    QDir().mkpath(folder);
    std::vector<Job> jobs;
    for (const MediaAsset& a : m_project.assets) {
        if (!a.hasVideo || a.isStill || a.height <= 0) continue;
        if (!all && a.height <= 1440 && a.width <= 2560) continue;
        if (!a.proxy.empty() && QFileInfo::exists(qstr(a.proxy))) continue;
        const QFileInfo fi(qstr(a.path));
        // Name aus Pfad, Größe und Änderungszeit: gleiche Datei → gleicher Proxy
        const QByteArray key = (fi.absoluteFilePath() + QString::number(fi.size()) + QString::number(fi.lastModified().toSecsSinceEpoch())).toUtf8();
        const QString out = folder + QLatin1Char('/') + QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex().left(16)) +
                            QStringLiteral(".mp4");
        jobs.push_back({a.id, a.path, str(out)});
    }
    if (jobs.empty()) {
        if (all) setStatus(tr("Alle Videos haben schon einen Proxy"));
        return 0;
    }
    auto done = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
    runTask(tr("Proxys werden erstellt …"),
            [jobs, done](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                for (std::size_t i = 0; i < jobs.size() && !cancel.load(); ++i) {
                    // schon vorhanden (anderes Projekt)? sonst erstellen
                    bool ok = QFileInfo::exists(QString::fromStdString(jobs[i].out));
                    if (!ok) {
                        const std::string tmp = jobs[i].out + ".part.mp4";
                        ok = makeProxy(jobs[i].path, tmp, 540, [&](double p) {
                            progress((static_cast<double>(i) + p) / static_cast<double>(jobs.size()));
                        }, &cancel);
                        ok = ok && QFile::rename(QString::fromStdString(tmp), QString::fromStdString(jobs[i].out));
                        if (!ok) QFile::remove(QString::fromStdString(tmp));
                    }
                    if (ok) done->push_back({jobs[i].assetId, jobs[i].out});
                }
            },
            [this, done] {
                if (done->empty()) {
                    setStatus(tr("Keine Proxys erstellt"));
                    return;
                }
                apply([&](Project& p) {
                    for (const auto& [id, path] : *done)
                        for (MediaAsset& a : p.assets)
                            if (a.id == id) a.proxy = path;
                    return true;
                });
                setStatus(tr("%1 Proxy(s) erstellt – die Vorschau läuft jetzt flüssiger, der Export nutzt die Originale").arg(done->size()));
            });
    return static_cast<int>(jobs.size());
}

void AppController::deleteProxies() {
    int n = 0;
    for (const MediaAsset& a : m_project.assets)
        if (!a.proxy.empty()) n += QFile::remove(qstr(a.proxy)) ? 1 : 0;
    apply([](Project& p) {
        bool any = false;
        for (MediaAsset& a : p.assets) any = any || !a.proxy.empty(), a.proxy.clear();
        return any;
    });
    setStatus(tr("%1 Proxy(s) gelöscht").arg(n));
}

bool AppController::hwDecodingOn() const { return loggx::hardwareDecoding(); }
void AppController::setHwDecodingOn(bool on) {
    loggx::setHardwareDecoding(on);
    QSettings().setValue(QStringLiteral("gpu/decode"), on);
    emit gpuChanged();
}
QString AppController::gpuName() const { return gpuRendererName(); }
QString AppController::hwDecoderName() const {
    static const QString name = QString::fromStdString(loggx::hardwareDecoderName());
    return name;
}
