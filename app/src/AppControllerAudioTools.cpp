// AppController: Musik-Analyse (Tempo, Tonart), Tonart/Tempo ändern,
// Stimme entfernen/isolieren und Song-weite Änderungen.
#include <algorithm>
#include <cmath>

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include "AppController.h"

#include <QFile>

#include <QTimer>
#include "ModelManager.h"

#include <QSettings>

using namespace loggx;

namespace {
QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }
}  // namespace

void AppController::runTask(const QString& label, TaskWorker::Job job, std::function<void()> finished) {
    m_workLabel = label;
    m_workProgress = 0.0;
    m_task = new TaskWorker(std::move(job), this);
    connect(m_task, &TaskWorker::progress, this, [this](double p) {
        m_workProgress = p;
        emit workChanged();
    }, Qt::QueuedConnection);
    connect(m_task, &QThread::finished, this, [this, finished] {
        // „finished“ kommt kurz vor dem echten Ende des Threads: abwarten,
        // sonst kann ein früh gelöschtes Objekt den noch laufenden Thread treffen
        m_task->wait();
        m_task->deleteLater();
        if (finished) finished();
        m_task = nullptr;
        emit workChanged();
    });
    emit workChanged();
    m_task->start();
}

void AppController::cancelWork() {
    if (m_task) m_task->cancel();
    if (m_downloading && m_models) m_models->cancel();
}

bool AppController::aiAvailable() const { return aiSeparationAvailable(); }

void AppController::setSeparationMethod(int method) {
    method = std::clamp(method, 0, 3);
    if (method == m_separationMethod) return;
    m_separationMethod = method;
    QSettings().setValue(QStringLiteral("ai/method"), method);
    emit workChanged();
}

void AppController::ensureModels(const QStringList& ids, std::function<void()> then, std::function<void(const QString&)> failed) {
    // Läuft schon ein Download (z. B. automatisch im Hintergrund): danach weiter
    if (m_models->busy()) {
        QTimer::singleShot(1000, this, [this, ids, then, failed] { ensureModels(ids, then, failed); });
        return;
    }
    for (const QString& id : ids) {
        const StemModelInfo* model = findStemModel(str(id));
        if (!model || m_models->isReady(*model)) continue;
        // Dieses fehlt: laden, danach den Rest prüfen
        m_downloading = true;
        m_workLabel = tr("Lade KI-Modell „%1“ (%2 MB) …").arg(qstr(model->name)).arg(model->bytes / 1000000);
        m_workProgress = 0.0;
        emit workChanged();
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = connect(m_models, &ModelManager::progress, this, [this](qint64 got, qint64 total) {
            m_workProgress = total > 0 ? static_cast<double>(got) / static_cast<double>(total) : 0.0;
            emit workChanged();
        });
        m_models->download(*model, [this, ids, then, failed, conn](bool ok, const QString& error) {
            disconnect(*conn);
            m_downloading = false;
            emit workChanged();
            emit modelsChanged();
            if (!ok) {
                setStatus(error);
                if (failed) failed(error);
                return;
            }
            ensureModels(ids, then, failed);   // nächstes fehlendes Modell
        });
        return;
    }
    if (then) then();
}

QStringList AppController::keyNames(bool minor) const {
    QStringList list;
    for (int i = 0; i < 12; ++i) list << qstr(keyName(i, minor));
    return list;
}

bool AppController::analyzeSelected() {
    if (m_task) return false;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* asset = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!asset || !asset->hasAudio) {
        setStatus(tr("Zuerst einen Clip mit Ton auswählen"));
        return false;
    }
    const std::string path = asset->path, assetId = asset->id;
    auto beat = std::make_shared<BeatInfo>();
    auto key = std::make_shared<KeyInfo>();
    runTask(tr("Analysiere Tempo und Tonart …"),
            [path, beat, key](const std::function<void(double)>& progress, const std::atomic<bool>&) {
                *beat = detectBeats(path);
                progress(0.5);
                *key = detectKey(path);
                progress(1.0);
            },
            [this, assetId, beat, key] {
                if (m_task && m_task->cancelled()) return;
                for (auto& a : m_project.assets) {
                    if (a.id != assetId) continue;
                    a.bpm = beat->bpm;
                    a.firstBeat = beat->firstBeat;
                    a.key = key->tonic;
                    a.keyMinor = key->minor;
                }
                publish();   // ohne Undo-Schritt: nur Messwerte
                setDirty(true);
                QStringList parts;
                if (beat->bpm > 0) parts << tr("%1 BPM").arg(QString::number(beat->bpm, 'f', 1));
                if (key->tonic >= 0) parts << qstr(keyName(key->tonic, key->minor));
                setStatus(parts.isEmpty() ? tr("Weder Takt noch Tonart sicher erkannt")
                                          : tr("Erkannt: %1").arg(parts.join(QStringLiteral(" · "))));
            });
    return true;
}

void AppController::setClipKey(int tonic) {
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* asset = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!asset || asset->key < 0 || tonic < 0 || tonic > 11) return;
    // Kürzester Weg: −6 … +5 Halbtöne
    int diff = ((tonic - asset->key) % 12 + 12) % 12;
    if (diff > 5) diff -= 12;
    setClipProperty(QStringLiteral("pitch"), diff);
    setStatus(tr("Tonart: %1 (%2%3 Halbtöne)").arg(qstr(keyName(tonic, asset->keyMinor))).arg(diff > 0 ? QStringLiteral("+") : QString()).arg(diff));
}

void AppController::setClipBpm(double bpm) {
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* asset = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!asset || asset->bpm <= 0.0 || bpm <= 0.0) return;
    const double speed = bpm / asset->bpm;
    if (speed < 0.25 || speed > 4.0) {
        setStatus(tr("So weit lässt sich das Tempo nicht ändern (0,25× bis 4×)"));
        return;
    }
    const std::string id = c->id;
    if (!apply([&](Project& p) { return p.setClipSpeed(id, speed); }))
        setStatus(tr("Kein Platz: der Clip würde in den nächsten hineinragen"));
    else
        setStatus(tr("Tempo: %1 BPM (Tonhöhe bleibt)").arg(QString::number(bpm, 'f', 1)));
}

void AppController::matchClipTempo() { setClipBpm(m_project.bpm); }

bool AppController::separateSelected(bool keepVocals, int method) {
    if (working()) return false;
    if (method < 0) method = m_separationMethod;
    if (method != 2 && !aiSeparationAvailable()) {
        setStatus(tr("Diese Version hat keine KI eingebaut – Trennung ohne KI"));
        method = 2;
    }
    const Track* owner = nullptr;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected), &owner);
    const MediaAsset* asset = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!asset || !asset->hasAudio) {
        setStatus(tr("Zuerst einen Clip mit Musik auswählen"));
        return false;
    }
    // Ziel: neben dem Projekt, sonst im Musikordner
    QString folder = m_filePath.isEmpty()
                         ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/LoggX Stems")
                         : QFileInfo(m_filePath).absolutePath() + QLatin1Char('/') + projectName() + tr(" – Stems");
    if (!QDir().mkpath(folder)) {
        setStatus(tr("Ordner kann nicht angelegt werden: %1").arg(folder));
        return false;
    }
    const QString base = folder + QLatin1Char('/') + QFileInfo(qstr(asset->path)).completeBaseName();
    const QString vocalsPath = base + tr(" – Gesang.wav");
    const QString instPath = base + tr(" – Instrumental.wav");
    const std::string input = asset->path;
    const int rate = m_project.sampleRate;
    const Clip source = *c;
    auto result = std::make_shared<SeparationResult>();
    // 3 HTDemucs (beste Qualität), 0 Kim Vocal 2, 1 MDX-Net schnell, 2 ohne KI
    const StemModelInfo* model = method == 3 ? findStemModel("demucs") : method < 2 ? findStemModel(method == 0 ? "vocals-hq" : "vocals") : nullptr;
    const QString modelPath = model ? m_models->pathFor(*model) : QString();
    const QString label = (keepVocals ? tr("Isoliere Gesang") : tr("Entferne Gesang")) + (model ? tr(" mit KI …") : QStringLiteral(" …"));
    const QStringList needed = model ? QStringList{qstr(model->id)} : QStringList{};
    ensureModels(needed, [=, this] {
    runTask(label,
            [=](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                if (model && model->stem == "demucs4")
                    *result = separateStemsDemucs(input, str(modelPath), str(vocalsPath), {}, {}, {}, str(instPath), progress, &cancel);
                else if (model)
                    *result = separateStemsAi(input, {StemJob{model, str(modelPath), str(vocalsPath)}}, str(instPath), false,
                                              progress, &cancel);
                else
                    *result = separateVocals(input, str(vocalsPath), str(instPath), rate, progress, &cancel);
            },
            [=, this] {
                if (!result->ok) {
                    setStatus(result->error.empty() ? tr("Trennung fehlgeschlagen") : qstr(result->error));
                    return;
                }
                MediaAsset va, ia;
                if (!probeMedia(str(vocalsPath), va) || !probeMedia(str(instPath), ia)) {
                    setStatus(tr("Trennung fertig, aber die Dateien sind nicht lesbar"));
                    return;
                }
                std::string newSelection;
                apply([&](Project& p) {
                    // Zwei neue Spuren mit Clips an exakt derselben Stelle wie das Original.
                    auto place = [&](MediaAsset a, const QString& trackName, bool muted) {
                        const std::string assetId = p.addAsset(std::move(a));
                        const std::string trackId = p.addTrack(TrackKind::Audio, str(trackName));
                        if (Track* t = p.findTrack(trackId)) t->muted = muted;
                        Clip copy = source;
                        copy.assetId = assetId;
                        copy.gain = source.gain > 0.0 ? source.gain : 1.0;
                        copy.keys.erase("gainDb");
                        return p.pasteClip(copy, trackId, source.start);
                    };
                    const std::string inst = place(ia, tr("Instrumental"), keepVocals);
                    const std::string voc = place(va, tr("Gesang"), !keepVocals);
                    newSelection = keepVocals ? voc : inst;
                    // Original verstummen lassen (Bild bleibt)
                    if (Clip* orig = p.findClip(source.id)) orig->gain = 0.0;
                    return true;
                });
                if (!newSelection.empty()) setSelectedClipId(qstr(newSelection));
                setStatus(keepVocals ? tr("Gesang isoliert – Instrumental liegt stumm darunter (Gesangsanteil %1 %)")
                                           .arg(std::lround(result->vocalShare * 100))
                                     : tr("Gesang entfernt – die Gesangsspur liegt stumm darunter (Gesangsanteil %1 %)")
                                           .arg(std::lround(result->vocalShare * 100)));
            });
    }, [=, this](const QString& error) {
        // KI-Modell nicht ladbar (offline, Server weg): ohne KI trennen
        setStatus(tr("KI-Modell nicht verfügbar (%1) – trenne mit der eingebauten Engine").arg(error));
        QTimer::singleShot(0, this, [=, this] { separateSelected(keepVocals, 2); });
    });
    return true;
}

namespace {
const MulticamGroup* currentGroup(const Project& p, const QString& selected) {
    const Clip* c = selected.isEmpty() ? nullptr : p.findClip(selected.toStdString());
    if (c && !c->multicam.empty()) return p.findMulticam(c->multicam);
    return p.multicams.empty() ? nullptr : &p.multicams.front();
}
}  // namespace

QStringList AppController::multicamAngleNames() const {
    QStringList out;
    if (const MulticamGroup* g = currentGroup(m_project, m_selected))
        for (const MulticamAngle& a : g->angles) out << qstr(a.name);
    return out;
}

bool AppController::autoSwitchMulticam(double minShotSec, int wideAngle) {
    if (working()) return false;
    const MulticamGroup* g = currentGroup(m_project, m_selected);
    if (!g || g->angles.size() < 2) {
        setStatus(tr("Erst eine Multicam mit mindestens zwei Kameras anlegen"));
        return false;
    }
    struct Cam {
        std::string path;
        TimeUs offset, duration;
        bool audio;
    };
    std::vector<Cam> cams;
    TimeUs length = 0;
    for (const MulticamAngle& a : g->angles) {
        const MediaAsset* asset = m_project.findAsset(a.assetId);
        cams.push_back({asset ? asset->path : std::string(), a.offset, asset ? asset->duration : 0, asset && asset->hasAudio});
        length = std::max(length, a.offset + (asset ? asset->duration : 0));
    }
    const std::string groupId = g->id;
    const TimeUs groupStart = g->start;
    SpeakerCutOptions opt;
    opt.minShot = static_cast<TimeUs>(std::clamp(minShotSec, 0.5, 30.0) * kSecond);
    opt.wideAngle = wideAngle >= 0 && wideAngle < static_cast<int>(cams.size()) ? wideAngle : -1;
    auto cuts = std::make_shared<std::vector<SpeakerCut>>();
    runTask(tr("Sprecher werden erkannt …"),
            [cams, length, opt, cuts](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                const std::size_t n = static_cast<std::size_t>(length / opt.hop) + 1;
                std::vector<std::vector<double>> levels(cams.size(), std::vector<double>(n, -120.0));
                for (std::size_t c = 0; c < cams.size() && !cancel.load(); ++c) {
                    // Die Totale (ohne eigenes Mikrofon-Gewicht) zählt nicht als Sprecher
                    if (!cams[c].audio || static_cast<int>(c) == opt.wideAngle) continue;
                    const TimeUs from = std::max<TimeUs>(0, -cams[c].offset);
                    const std::size_t at = static_cast<std::size_t>(std::max<TimeUs>(0, cams[c].offset) / opt.hop);
                    const std::size_t count = static_cast<std::size_t>((cams[c].duration - from) / opt.hop);
                    const auto l = audioLevelsDb(cams[c].path, from, opt.hop, count);
                    for (std::size_t i = 0; i < l.size() && at + i < n; ++i) levels[c][at + i] = l[i];
                    progress(static_cast<double>(c + 1) / static_cast<double>(cams.size()));
                }
                *cuts = speakerCuts(levels, opt);
            },
            [this, cuts, groupId, groupStart] {
                if (cuts->empty()) {
                    setStatus(tr("Keine Sprecher erkannt"));
                    return;
                }
                int done = 0;
                apply([&](Project& p) {
                    for (const SpeakerCut& c : *cuts) done += p.switchAngle(groupId, c.angle, groupStart + c.t) ? 1 : 0;
                    return done > 0;
                });
                setStatus(tr("Multicam nach Sprecher geschnitten: %1 Schnitte").arg(std::max(0, done - 1)));
            });
    return true;
}

bool AppController::enhanceVoiceSelected(int strength) {
    if (working()) return false;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* asset = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!asset || !asset->hasAudio) {
        setStatus(tr("Zuerst einen Clip mit Sprache auswählen"));
        return false;
    }
    QString folder = m_filePath.isEmpty()
                         ? QStandardPaths::writableLocation(QStandardPaths::MusicLocation) + QStringLiteral("/LoggX Stimme")
                         : QFileInfo(m_filePath).absolutePath() + QLatin1Char('/') + projectName() + tr(" – Stimme");
    if (!QDir().mkpath(folder)) {
        setStatus(tr("Ordner kann nicht angelegt werden: %1").arg(folder));
        return false;
    }
    static const char* const names[] = {"leicht", "normal", "stark"};
    strength = std::clamp(strength, 0, 2);
    QString out = folder + QLatin1Char('/') + QFileInfo(qstr(asset->path)).completeBaseName() + tr(" – Stimme (%1).wav").arg(QLatin1String(names[strength]));
    const std::string input = asset->path, output = str(out);
    const int rate = m_project.sampleRate;
    const Clip source = *c;
    auto result = std::make_shared<VoiceEnhanceResult>();
    VoiceEnhanceOptions opt;
    opt.strength = strength;
    runTask(tr("Stimme wird verbessert …"),
            [=](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                *result = enhanceVoice(input, output, rate, opt, progress, &cancel);
            },
            [=, this] {
                if (!result->ok) {
                    setStatus(result->error.empty() ? tr("Stimme verbessern fehlgeschlagen") : qstr(result->error));
                    return;
                }
                MediaAsset a;
                if (!probeMedia(output, a)) {
                    setStatus(tr("Fertig, aber die Datei ist nicht lesbar"));
                    return;
                }
                std::string placed;
                apply([&](Project& p) {
                    const std::string assetId = p.addAsset(std::move(a));
                    const std::string trackId = p.addTrack(TrackKind::Audio, str(tr("Stimme (verbessert)")));
                    Clip copy = source;
                    copy.assetId = assetId;
                    copy.gain = 1.0;   // Lautheit ist schon eingestellt
                    copy.keys.erase("gainDb");
                    copy.audioOff = false;
                    copy.multicam.clear();
                    copy.angle = -1;
                    placed = p.pasteClip(copy, trackId, source.start);
                    if (Clip* orig = p.findClip(source.id)) orig->gain = 0.0;   // Original stumm, Bild bleibt
                    return !placed.empty();
                });
                if (!placed.empty()) setSelectedClipId(qstr(placed));
                const QString noise = result->noiseBeforeDb > -70.0 && result->noiseAfterDb < result->noiseBeforeDb
                                          ? tr("Rauschen %1 dB leiser, ").arg(result->noiseBeforeDb - result->noiseAfterDb, 0, 'f', 0)
                                          : QString();
                setStatus(tr("Stimme verbessert (%1Lautheit %2 LUFS) – Original stumm, neue Spur „Stimme (verbessert)“")
                              .arg(noise)
                              .arg(result->lufsAfter, 0, 'f', 0));
            });
    return true;
}

bool AppController::setSongTempo(double bpm) {
    const double old = m_project.bpm;
    const bool ok = apply([&](Project& p) { return p.retime(bpm); });
    setStatus(ok ? tr("Song-Tempo: %1 → %2 BPM").arg(QString::number(old, 'f', 1), QString::number(bpm, 'f', 1))
                 : tr("Dieses Tempo geht nicht: ein Audio-Clip würde schneller als 4× oder langsamer als 0,25×"));
    return ok;
}

int AppController::transposeSong(int semitones) {
    int changed = 0;
    apply([&](Project& p) {
        changed = p.transposeAll(semitones);
        return changed > 0;
    });
    setStatus(changed > 0 ? tr("Song um %1%2 Halbtöne transponiert (%3 Clips, Schlagzeug bleibt)")
                                .arg(semitones > 0 ? QStringLiteral("+") : QString())
                                .arg(semitones)
                                .arg(changed)
                          : tr("Nichts zu transponieren"));
    return changed;
}

// ------------------------------------------------------------ KI-Modelle

QVariantList AppController::aiModels() const {
    QVariantList list;
    for (const StemModelInfo& m : stemModels()) {
        list << QVariantMap{{QStringLiteral("id"), qstr(m.id)},
                            {QStringLiteral("name"), qstr(m.name)},
                            {QStringLiteral("stem"), qstr(m.stem)},
                            {QStringLiteral("mb"), static_cast<int>(m.bytes / 1000000)},
                            {QStringLiteral("ready"), m_models->isReady(m)},
                            {QStringLiteral("bundled"), !m_models->bundledPath(m).isEmpty()}};
    }
    return list;
}

QString AppController::aiModelFolder() const { return m_models->folder(); }

void AppController::setAiAutoDownload(bool on) {
    m_aiAutoDownload = on;
    QSettings().setValue(QStringLiteral("ai/autoDownload"), on);
    emit modelsChanged();
    if (on) downloadAllModels();
}

void AppController::downloadAllModels() {
    if (!aiAvailable()) return;
    QStringList ids;
    for (const StemModelInfo& m : stemModels())
        if (!m_models->isReady(m) && m.id != "cutout-human") ids << qstr(m.id);   // 176 MB nur bei Bedarf
    if (ids.isEmpty()) {
        setStatus(tr("Alle KI-Modelle sind bereit"));
        return;
    }
    ensureModels(ids, [this] {
        setStatus(tr("Alle KI-Modelle geladen – Stems und Vocal Remover laufen jetzt offline"));
        emit modelsChanged();
    });
}

void AppController::deleteModel(const QString& id) {
    const StemModelInfo* model = findStemModel(str(id));
    if (!model) return;
    QFile::remove(m_models->pathFor(*model));
    emit modelsChanged();
}

// ------------------------------------------------------------ Allgemein

int AppController::startMode() const { return QSettings().value(QStringLiteral("general/startMode"), 0).toInt(); }

void AppController::setStartMode(int mode) {
    QSettings().setValue(QStringLiteral("general/startMode"), std::clamp(mode, 0, 2));
    emit generalChanged();
}

void AppController::setAutosaveMinutes(int minutes) {
    m_autosaveMinutes = std::clamp(minutes, 0, 30);
    QSettings().setValue(QStringLiteral("general/autosaveMinutes"), m_autosaveMinutes);
    m_autosaveTimer.stop();
    if (m_autosaveMinutes > 0) {
        m_autosaveTimer.setInterval(m_autosaveMinutes * 60'000);
        m_autosaveTimer.start();
    }
    emit generalChanged();
}

void AppController::clearRecent() {
    QSettings().remove(QStringLiteral("recent"));
    emit recentChanged();
}

// ------------------------------------------------------------ Masken-Tracking

bool AppController::trackSelectedMask() {
    if (m_task) return false;
    const Clip* c = m_project.findClip(str(m_selected));
    if (!c || c->mask.shape == MaskShape::None) {
        setStatus(tr("Erst eine Maske auf den Clip legen"));
        return false;
    }
    const std::string id = c->id;
    const TimeUs from = std::clamp(m_position, c->start, c->end() - 1);
    auto snapshot = std::make_shared<const Project>(m_project);
    auto result = std::make_shared<MaskTrackResult>();
    runTask(tr("Verfolge Maske …"),
            [snapshot, id, from, result](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                *result = trackMask(*snapshot, id, from, [&](double p) {
                    progress(p);
                    return !cancel.load();
                });
            },
            [this, id, from, result] {
                if (!result->error.empty()) {
                    setStatus(qstr(result->error));
                    return;
                }
                if (result->x.size() < 2) {
                    setStatus(tr("Nichts zu verfolgen"));
                    return;
                }
                apply([&](Project& p) {
                    Clip* clip = p.findClip(id);
                    if (!clip) return false;
                    // Keyframes ab dem Startpunkt ersetzen, davor behalten
                    const TimeUs rel = from - clip->start;
                    for (const char* param : {"maskX", "maskY"}) {
                        auto& keys = clip->keys[param];
                        keys.erase(std::remove_if(keys.begin(), keys.end(), [rel](const Keyframe& k) { return k.t >= rel; }), keys.end());
                        const auto& add = std::string(param) == "maskX" ? result->x : result->y;
                        keys.insert(keys.end(), add.begin(), add.end());
                        std::sort(keys.begin(), keys.end(), [](const Keyframe& a, const Keyframe& b) { return a.t < b.t; });
                    }
                    return true;
                });
                setStatus(result->lost ? tr("Maske über %1 Bilder verfolgt – danach verloren (verdeckt oder Schnitt)").arg(result->frames)
                                       : tr("Maske über %1 Bilder verfolgt").arg(result->frames));
            });
    return true;
}

// ------------------------------------------------------------ KI-Freistellung

int AppController::cutoutQuality() const { return QSettings().value(QStringLiteral("ai/cutoutQuality"), 0).toInt(); }

void AppController::updateCutoutModel() {
    // Gewähltes Modell, sonst das schnelle (wenn vorhanden)
    const StemModelInfo* want = findStemModel(cutoutQuality() == 1 ? "cutout-human" : "cutout");
    const StemModelInfo* fast = findStemModel("cutout");
    std::string path;
    if (want && m_models->isReady(*want)) path = str(m_models->pathFor(*want));
    else if (fast && m_models->isReady(*fast)) path = str(m_models->pathFor(*fast));
    if (path == cutoutModel()) return;
    setCutoutModel(path);
    publish();   // Vorschau neu zeichnen
}

void AppController::setCutoutQuality(int q) {
    QSettings().setValue(QStringLiteral("ai/cutoutQuality"), std::clamp(q, 0, 1));
    const QString id = q == 1 ? QStringLiteral("cutout-human") : QStringLiteral("cutout");
    const StemModelInfo* m = findStemModel(str(id));
    if (m && !m_models->isReady(*m) && aiAvailable()) ensureModels({id}, [this] { updateCutoutModel(); emit modelsChanged(); });
    updateCutoutModel();
    emit selectionChanged();
}

void AppController::setAiCutout(bool on) {
    if (on && !aiAvailable()) {
        setStatus(tr("Diese Version wurde ohne KI gebaut"));
        return;
    }
    setClipProperty(QStringLiteral("aiCutout"), on ? 1 : 0);
    if (!on) return;
    const QString id = cutoutQuality() == 1 ? QStringLiteral("cutout-human") : QStringLiteral("cutout");
    const StemModelInfo* m = findStemModel(str(id));
    if (m && !m_models->isReady(*m)) {
        ensureModels({id}, [this] {
            updateCutoutModel();
            setStatus(tr("KI-Freistellung bereit"));
            emit modelsChanged();
        });
    } else {
        updateCutoutModel();
        setStatus(tr("KI-Freistellung aktiv – Hintergrund wird entfernt (darunterliegende Spur scheint durch)"));
    }
}

// ------------------------------------------------------------ Auto-Reframe

bool AppController::autoReframe(int width, int height, bool onlySelected, int mode) {
    mode = std::clamp(mode, 0, 2);
    if (m_task) return false;
    if (width > 0 && height > 0 && (width != m_project.width || height != m_project.height))
        setProjectFormat(width, height, m_project.fpsNum, m_project.fpsDen);
    std::vector<std::string> ids;
    for (const Track& tr : m_project.tracks)
        for (const Clip& c : tr.clips) {
            const MediaAsset* a = m_project.findAsset(c.assetId);
            if (!a || !a->hasVideo || a->width <= 0 || !c.bgOf.empty()) continue;
            if (onlySelected && c.id != str(m_selected)) continue;
            ids.push_back(c.id);
        }
    if (ids.empty()) {
        setStatus(onlySelected ? tr("Erst einen Videoclip wählen") : tr("Keine Videoclips im Projekt"));
        return false;
    }
    auto snapshot = std::make_shared<const Project>(m_project);
    auto results = std::make_shared<std::vector<std::pair<std::string, ReframeResult>>>();
    const int w = m_project.width, h = m_project.height;
    runTask(tr("Auto-Reframe …"),
            [snapshot, ids, w, h, results, mode](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                for (std::size_t i = 0; i < ids.size() && !cancel.load(); ++i) {
                    ReframeResult r = loggx::autoReframe(*snapshot, ids[i], w, h, [&](double p) {
                        progress((static_cast<double>(i) + p) / static_cast<double>(ids.size()));
                        return !cancel.load();
                    }, mode == 0 ? 1.0 : mode == 1 ? 0.5 : 0.0);
                    if (!r.cancelled && r.error.empty()) results->emplace_back(ids[i], std::move(r));
                }
            },
            [this, results] {
                if (results->empty()) return;
                bool ai = false;
                apply([&](Project& p) {
                    for (auto& [id, r] : *results) {
                        Clip* c = p.findClip(id);
                        if (!c) continue;
                        applyReframe(p, id, r);
                        ai = ai || r.usedAi;
                    }
                    return true;
                });
                setStatus(tr("Auto-Reframe: %1 Clip(s) angepasst%2").arg(results->size()).arg(ai ? tr(" (Motiv per KI erkannt)") : QString()));
            });
    return true;
}

// ------------------------------------------------------------ Untertitel

namespace {

const char* const kWhisperIds[] = {"whisper-base", "whisper-small", "whisper-turbo"};

// Aussehen und Aufteilung je Stil, passend zum Bildformat
std::pair<Title, CaptionStyle> subtitleLook(int style, int width, int height) {
    const bool portrait = height > width;
    Title t;
    t.shadow = false;
    CaptionStyle cs;
    if (style == 0) {   // Klassisch: unten, halbtransparenter Balken, 2 Zeilen
        t.size = portrait ? 0.03 : 0.05;
        t.posY = portrait ? 0.78 : 0.86;
        t.box = 0.6;
        t.bold = false;
        cs.maxChars = portrait ? 26 : 42;
        cs.maxLines = 2;
    } else {            // Reels: 1–3 Wörter, groß, fett, Kontur
        t.size = portrait ? 0.048 : 0.085;
        t.posY = portrait ? 0.68 : 0.78;
        t.outline = 0.16;
        t.bold = true;
        if (style == 2) t.color = 0xFFFFD60A;
        cs.maxChars = portrait ? 16 : 22;
        cs.maxLines = 1;
        cs.maxWords = 3;
        cs.upper = true;
        cs.minDuration = 250'000;
        cs.maxDuration = 2 * kSecond;
    }
    return {t, cs};
}

}  // namespace

bool AppController::subtitlesAvailable() const { return transcribeAvailable(); }

QVariantList AppController::subtitleModels() const {
    QVariantList list;
    for (const StemModelInfo& m : transcribeModels())
        list << QVariantMap{{QStringLiteral("id"), qstr(m.id)},
                            {QStringLiteral("name"), qstr(m.name)},
                            {QStringLiteral("mb"), static_cast<int>(m.bytes / 1000000)},
                            {QStringLiteral("ready"), m_models->isReady(m)}};
    return list;
}

int AppController::subtitleCount() const { return static_cast<int>(projectCaptions(m_project).size()); }

bool AppController::autoSubtitles(int style, const QString& language, int quality, bool onlySelected, bool translate) {
    if (m_task) return false;
    if (!transcribeAvailable()) {
        setStatus(tr("Diese Version wurde ohne Spracherkennung gebaut"));
        return false;
    }
    struct Src {
        std::string clipId, path;
        TimeUs from, to;
    };
    std::vector<Src> srcs;
    for (const Track& tr : m_project.tracks) {
        if (tr.muted) continue;
        for (const Clip& c : tr.clips) {
            if (c.kind != ClipKind::Media || c.audioOff || !c.bgOf.empty()) continue;
            const MediaAsset* a = m_project.findAsset(c.assetId);
            if (!a || !a->hasAudio) continue;
            if (onlySelected && c.id != str(m_selected)) continue;
            const double speed = c.speed > 0 ? c.speed : 1.0;
            srcs.push_back({c.id, a->path, c.in, c.in + static_cast<TimeUs>(static_cast<double>(c.duration) * speed)});
        }
    }
    if (srcs.empty()) {
        setStatus(onlySelected ? tr("Erst einen Clip mit Ton wählen") : tr("Keine Clips mit Ton im Projekt"));
        return false;
    }
    quality = std::clamp(quality, 0, 2);
    const QString modelId = QString::fromLatin1(kWhisperIds[quality]);
    const std::string lang = language.isEmpty() ? std::string("auto") : str(language);
    ensureModels({modelId}, [this, srcs, modelId, lang, style, translate] {
        const std::string modelPath = str(m_models->pathFor(*findStemModel(str(modelId))));
        auto snapshot = std::make_shared<const Project>(m_project);
        auto segments = std::make_shared<std::vector<TranscriptSegment>>();
        auto info = std::make_shared<std::pair<std::string, std::string>>();   // Sprache, Fehler
        runTask(tr("Untertitel werden erkannt …"),
                [srcs, modelPath, lang, translate, snapshot, segments, info](const std::function<void(double)>& progress,
                                                                            const std::atomic<bool>& cancel) {
                    for (std::size_t i = 0; i < srcs.size() && !cancel.load(); ++i) {
                        TranscribeOptions o;
                        o.language = lang;
                        o.translate = translate;
                        o.from = srcs[i].from;
                        o.to = srcs[i].to;
                        const TranscribeResult r = transcribe(srcs[i].path, modelPath, o, [&](double p) {
                            progress((static_cast<double>(i) + p) / static_cast<double>(srcs.size()));
                            return !cancel.load();
                        });
                        if (!r.ok) {
                            if (!r.cancelled) info->second = r.error;
                            continue;
                        }
                        if (info->first.empty()) info->first = r.language;
                        const Clip* c = snapshot->findClip(srcs[i].clipId);
                        if (!c) continue;
                        auto mapped = segmentsOnTimeline(*c, r.segments);
                        segments->insert(segments->end(), mapped.begin(), mapped.end());
                    }
                    std::sort(segments->begin(), segments->end(),
                              [](const TranscriptSegment& a, const TranscriptSegment& b) { return a.start < b.start; });
                },
                [this, segments, info, style] {
                    if (segments->empty()) {
                        setStatus(info->second.empty() ? tr("Keine Sprache erkannt") : qstr(info->second));
                        return;
                    }
                    const auto [look, cs] = subtitleLook(style, m_project.width, m_project.height);
                    const auto caps = buildCaptions(*segments, cs);
                    m_lastSegments = *segments;
                    apply([&](Project& p) {
                        applyCaptions(p, caps, look);
                        return true;
                    });
                    setStatus(tr("%1 Untertitel erstellt (Sprache: %2) – Text anklicken zum Korrigieren").arg(caps.size()).arg(qstr(info->first)));
                });
    }, [this](const QString& error) { setStatus(tr("Sprachmodell nicht verfügbar: %1").arg(error)); });
    return true;
}

bool AppController::removePauses(double minPauseSec, double keepSec, double thresholdDb, bool fillers, bool onlySelected) {
    if (m_task) return false;
    struct Src {
        std::string clipId, path;
        TimeUs from, to;
    };
    // Quellen: gewählter Clip; sonst Clips mit Ton auf Bildspuren (Kameraton), ohne sie die Tonspuren
    std::vector<Src> srcs;
    for (int pass = 0; pass < 2 && srcs.empty(); ++pass)
        for (const Track& tr : m_project.tracks) {
            if (tr.muted) continue;
            if (!onlySelected && (pass == 0) != (tr.kind == TrackKind::Video)) continue;
            for (const Clip& c : tr.clips) {
                if (c.kind != ClipKind::Media || c.audioOff || !c.bgOf.empty()) continue;
                const MediaAsset* a = m_project.findAsset(c.assetId);
                if (!a || !a->hasAudio) continue;
                if (onlySelected && c.id != str(m_selected)) continue;
                const double speed = c.speed > 0 ? c.speed : 1.0;
                srcs.push_back({c.id, a->path, c.in, c.in + static_cast<TimeUs>(static_cast<double>(c.duration) * speed)});
            }
        }
    if (srcs.empty()) {
        setStatus(onlySelected ? tr("Erst einen Clip mit Ton wählen") : tr("Keine Clips mit Ton im Projekt"));
        return false;
    }
    SilenceOptions opt;
    opt.minPause = static_cast<TimeUs>(std::clamp(minPauseSec, 0.1, 10.0) * kSecond);
    opt.keep = static_cast<TimeUs>(std::clamp(keepSec, 0.0, 2.0) * kSecond);
    opt.thresholdDb = thresholdDb;
    opt.fillers = fillers;
    auto run = [this, srcs, opt](const std::string& modelPath) {
        auto snapshot = std::make_shared<const Project>(m_project);
        auto ranges = std::make_shared<std::vector<TimeRange>>();
        auto err = std::make_shared<std::string>();
        runTask(opt.fillers ? tr("Pausen und Füllwörter werden gesucht …") : tr("Pausen werden gesucht …"),
                [srcs, opt, modelPath, snapshot, ranges, err](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                    for (std::size_t i = 0; i < srcs.size() && !cancel.load(); ++i) {
                        std::vector<TranscriptWord> words;
                        if (opt.fillers && !modelPath.empty()) {
                            TranscribeOptions to;
                            to.from = srcs[i].from;
                            to.to = srcs[i].to;
                            to.beam = false;
                            // Whisper lässt Füllwörter sonst weg: Vorgabe-Text mit „ähm“ hält sie drin
                            to.prompt = "Ähm, also, äh, ich meine, ähm, ja. Um, uh, so, like, um.";
                            const TranscribeResult r = transcribe(srcs[i].path, modelPath, to, [&](double p) {
                                progress((static_cast<double>(i) + 0.8 * p) / static_cast<double>(srcs.size()));
                                return !cancel.load();
                            });
                            for (const auto& s : r.segments) words.insert(words.end(), s.words.begin(), s.words.end());
                        }
                        const Clip* c = snapshot->findClip(srcs[i].clipId);
                        if (!c) continue;
                        const auto found = findSilences(srcs[i].path, srcs[i].from, srcs[i].to, opt, words, err.get());
                        const double speed = c->speed > 0 ? c->speed : 1.0;
                        for (const auto& r : found) {
                            const TimeUs a = c->start + static_cast<TimeUs>(static_cast<double>(r.start - c->in) / speed);
                            const TimeUs b = c->start + static_cast<TimeUs>(static_cast<double>(r.end - c->in) / speed);
                            const TimeUs ca = std::max(a, c->start), cb = std::min(b, c->end());
                            if (cb - ca >= 40'000) ranges->push_back({ca, cb});
                        }
                        progress(static_cast<double>(i + 1) / static_cast<double>(srcs.size()));
                    }
                    std::sort(ranges->begin(), ranges->end(), [](const TimeRange& a, const TimeRange& b) { return a.start < b.start; });
                    std::vector<TimeRange> merged;
                    for (const auto& r : *ranges) {
                        if (!merged.empty() && r.start <= merged.back().end) merged.back().end = std::max(merged.back().end, r.end);
                        else merged.push_back(r);
                    }
                    *ranges = std::move(merged);
                },
                [this, ranges, err] {
                    if (ranges->empty()) {
                        setStatus(err->empty() ? tr("Keine Pausen gefunden") : qstr(*err));
                        return;
                    }
                    TimeUs removed = 0;
                    apply([&](Project& p) {
                        for (auto it = ranges->rbegin(); it != ranges->rend(); ++it) removed += p.rippleDeleteRange(it->start, it->end);
                        return true;
                    });
                    setStatus(tr("%1 Stellen entfernt – %2 s kürzer (Rückgängig: Strg+Z)").arg(ranges->size()).arg(removed / 1e6, 0, 'f', 1));
                });
    };
    if (!fillers) {
        run({});
        return true;
    }
    if (!transcribeAvailable()) {
        setStatus(tr("Füllwörter brauchen die Spracherkennung – diese Version hat keine"));
        return false;
    }
    ensureModels({QStringLiteral("whisper-small")}, [this, run] { run(str(m_models->pathFor(*findStemModel("whisper-small")))); },
                 [this](const QString& error) { setStatus(tr("Sprachmodell nicht verfügbar: %1").arg(error)); });
    return true;
}

QVariantList AppController::duckDefaultMusicTracks() const {
    QVariantList out;
    for (std::size_t i = 0; i < m_project.tracks.size(); ++i) {
        const Track& t = m_project.tracks[i];
        if (t.kind != TrackKind::Audio) continue;
        const QString n = qstr(t.name).toLower();
        if (n.contains(QLatin1String("aufnahme")) || n.contains(QLatin1String("sprach")) || n.contains(QLatin1String("stimme")) ||
            n.contains(QLatin1String("voice")) || n.contains(QLatin1String("mikro")) || n == QLatin1String("vo"))
            continue;
        out << static_cast<int>(i);
    }
    return out;
}

bool AppController::autoDuck(const QVariantList& musicTracks, double duckDb, double attackSec, double releaseSec) {
    if (m_task) return false;
    std::vector<bool> isMusic(m_project.tracks.size(), false);
    const QVariantList chosen = musicTracks.isEmpty() ? duckDefaultMusicTracks() : musicTracks;
    for (const QVariant& v : chosen) {
        const int i = v.toInt();
        if (i >= 0 && i < static_cast<int>(isMusic.size())) isMusic[static_cast<std::size_t>(i)] = true;
    }
    struct Src {
        std::string clipId, path;
        TimeUs from, to;
    };
    std::vector<Src> speech;
    std::vector<std::string> musicClips;
    for (std::size_t ti = 0; ti < m_project.tracks.size(); ++ti) {
        const Track& tr = m_project.tracks[ti];
        if (tr.muted || tr.kind == TrackKind::Instrument) continue;
        for (const Clip& c : tr.clips) {
            if (c.kind != ClipKind::Media || c.audioOff || !c.bgOf.empty()) continue;
            const MediaAsset* a = m_project.findAsset(c.assetId);
            if (!a || !a->hasAudio) continue;
            if (isMusic[ti]) {
                musicClips.push_back(c.id);
                continue;
            }
            const double speed = c.speed > 0 ? c.speed : 1.0;
            speech.push_back({c.id, a->path, c.in, c.in + static_cast<TimeUs>(static_cast<double>(c.duration) * speed)});
        }
    }
    if (musicClips.empty()) {
        setStatus(tr("Keine Musik zum Absenken gefunden – Musik auf eine eigene Tonspur legen"));
        return false;
    }
    if (speech.empty()) {
        setStatus(tr("Keine Sprache gefunden (Clips mit Ton auf den anderen Spuren)"));
        return false;
    }
    auto snapshot = std::make_shared<const Project>(m_project);
    auto ranges = std::make_shared<std::vector<TimeRange>>();
    const TimeUs attack = static_cast<TimeUs>(std::clamp(attackSec, 0.02, 2.0) * kSecond);
    const TimeUs release = static_cast<TimeUs>(std::clamp(releaseSec, 0.05, 4.0) * kSecond);
    const double duck = std::clamp(duckDb, -40.0, -1.0);
    runTask(tr("Sprache wird gesucht …"),
            [speech, snapshot, ranges](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                for (std::size_t i = 0; i < speech.size() && !cancel.load(); ++i) {
                    const Clip* c = snapshot->findClip(speech[i].clipId);
                    if (!c) continue;
                    SilenceOptions o;
                    o.minPause = 300'000;
                    o.keep = 0;
                    const auto sil = findSilences(speech[i].path, speech[i].from, speech[i].to, o);
                    const double speed = c->speed > 0 ? c->speed : 1.0;
                    for (const auto& r : speechRanges(sil, speech[i].from, speech[i].to)) {
                        const TimeUs a = c->start + static_cast<TimeUs>(static_cast<double>(r.start - c->in) / speed);
                        const TimeUs b = c->start + static_cast<TimeUs>(static_cast<double>(r.end - c->in) / speed);
                        if (b > a) ranges->push_back({std::max(a, c->start), std::min(b, c->end())});
                    }
                    progress(static_cast<double>(i + 1) / static_cast<double>(speech.size()));
                }
                std::sort(ranges->begin(), ranges->end(), [](const TimeRange& a, const TimeRange& b) { return a.start < b.start; });
            },
            [this, ranges, musicClips, duck, attack, release] {
                if (ranges->empty()) {
                    setStatus(tr("Keine Sprache erkannt"));
                    return;
                }
                int changed = 0;
                apply([&](Project& p) {
                    for (const auto& id : musicClips) {
                        Clip* c = p.findClip(id);
                        if (!c) continue;
                        const double base = c->baseValue("gainDb");
                        auto keys = duckingKeys(*ranges, c->start, c->end(), base, duck, attack, release);
                        c->keys.erase("gainDb");
                        if (!keys.empty()) {
                            c->keys["gainDb"] = std::move(keys);
                            ++changed;
                        }
                    }
                    return changed > 0;
                });
                setStatus(changed ? tr("Musik wird bei Sprache um %1 dB leiser (%2 Clips) – Kurve im Clip unter „Lautstärke“").arg(duck, 0, 'f', 0).arg(changed)
                                  : tr("Musik und Sprache überschneiden sich nicht"));
            });
    return true;
}

int AppController::subtitlesFromTranscript(int style) {
    // Wörter zu Sätzen gruppieren (Satzende, Absatz oder Pause > 0,8 s)
    const auto placed = placeTextWords(m_project, m_project.transcript);
    std::vector<TranscriptSegment> segs;
    for (std::size_t k = 0; k < placed.size(); ++k) {
        const TextWord& w = m_project.transcript[static_cast<std::size_t>(placed[k].index)];
        const bool brk = segs.empty() || w.paragraph || placed[k].start - placed[k - 1].end > 800'000 ||
                         (!segs.back().text.empty() && std::string(".!?").find(segs.back().text.back()) != std::string::npos);
        if (brk) segs.push_back({});
        TranscriptSegment& s = segs.back();
        if (s.words.empty()) s.start = placed[k].start;
        s.end = placed[k].end;
        s.text += (s.text.empty() ? "" : " ") + w.text;
        s.words.push_back({" " + w.text, placed[k].start, placed[k].end});
    }
    if (segs.empty()) {
        setStatus(tr("Kein Text da – erst im Text-Tab erkennen"));
        return 0;
    }
    const auto [look, cs] = subtitleLook(style, m_project.width, m_project.height);
    const auto caps = buildCaptions(segs, cs);
    m_lastSegments = segs;
    apply([&](Project& p) {
        applyCaptions(p, caps, look);
        return true;
    });
    setStatus(tr("%1 Untertitel aus dem Text gesetzt").arg(caps.size()));
    return static_cast<int>(caps.size());
}

bool AppController::restyleSubtitles(int style) {
    // Neu aufteilen geht nur mit den Wortzeiten der letzten Erkennung; sonst nur Aussehen ändern
    const auto [look, cs] = subtitleLook(style, m_project.width, m_project.height);
    std::vector<Caption> caps;
    if (!m_lastSegments.empty()) caps = buildCaptions(m_lastSegments, cs);
    else caps = projectCaptions(m_project);
    if (caps.empty()) return false;
    apply([&](Project& p) {
        applyCaptions(p, caps, look);
        return true;
    });
    return true;
}

bool AppController::exportSubtitles(const QString& path) {
    const auto caps = projectCaptions(m_project);
    QString file = path.startsWith(QStringLiteral("file:")) ? QUrl(path).toLocalFile() : path;
    if (caps.empty() || file.isEmpty()) {
        setStatus(tr("Keine Untertitel im Projekt"));
        return false;
    }
    if (!file.endsWith(QStringLiteral(".srt"), Qt::CaseInsensitive)) file += QStringLiteral(".srt");
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly)) return false;
    const std::string srt = captionsToSrt(caps);
    f.write(srt.data(), static_cast<qint64>(srt.size()));
    setStatus(tr("%1 Untertitel als SRT gespeichert").arg(caps.size()));
    return true;
}

bool AppController::importSubtitles(const QString& path, int style) {
    const QString file = path.startsWith(QStringLiteral("file:")) ? QUrl(path).toLocalFile() : path;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray data = f.readAll();
    const auto caps = parseSrt(std::string(data.constData(), static_cast<std::size_t>(data.size())));
    if (caps.empty()) {
        setStatus(tr("Keine Untertitel in der Datei gefunden"));
        return false;
    }
    m_lastSegments.clear();
    const auto look = subtitleLook(style, m_project.width, m_project.height).first;
    apply([&](Project& p) {
        applyCaptions(p, caps, look);
        return true;
    });
    setStatus(tr("%1 Untertitel importiert").arg(caps.size()));
    return true;
}

// ------------------------------------------------------------ Multicam

bool AppController::createMulticam(const QStringList& assetIds) {
    if (m_task) return false;
    std::vector<std::string> ids, paths;
    for (const QString& id : assetIds) {
        const MediaAsset* a = m_project.findAsset(str(id));
        if (!a || !a->hasVideo || a->isStill) continue;
        ids.push_back(a->id);
        paths.push_back(a->path);
    }
    if (ids.size() < 2) {
        setStatus(tr("Für Multicam mindestens zwei Videos wählen"));
        return false;
    }
    auto results = std::make_shared<std::vector<AudioSyncResult>>();
    runTask(tr("Synchronisiere Kameras über den Ton …"),
            [paths, results](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                *results = syncByAudio(paths, 10 * 60 * kSecond, [&](double p) {
                    progress(p);
                    return !cancel.load();
                });
            },
            [this, ids, results] {
                if (results->size() != ids.size()) return;
                std::vector<MulticamAngle> angles;
                int unsynced = 0;
                for (std::size_t i = 0; i < ids.size(); ++i) {
                    const auto& r = (*results)[i];
                    if (!r.ok) ++unsynced;
                    angles.push_back({ids[i], r.ok ? r.offset : 0, {}});
                }
                std::string groupId;
                const int n = static_cast<int>(m_project.multicams.size()) + 1;
                apply([&](Project& p) {
                    groupId = p.createMulticam(str(tr("Multicam %1").arg(n)), angles, m_position);
                    return !groupId.empty();
                });
                emit multicamChanged();
                setStatus(groupId.empty() ? tr("Multicam konnte nicht angelegt werden")
                          : unsynced > 0 ? tr("Multicam mit %1 Kameras – %2 ohne passenden Ton (bei 0 angelegt, bitte prüfen). Tasten 1–9 schalten um.").arg(ids.size()).arg(unsynced)
                                         : tr("Multicam mit %1 Kameras synchronisiert. Tasten 1–9 schalten um – auch beim Abspielen.").arg(ids.size()));
            });
    return true;
}

QVariantMap AppController::multicam() const {
    QVariantMap m;
    if (m_project.multicams.empty()) return m;
    const MulticamGroup* g = &m_project.multicams.front();
    for (const auto& grp : m_project.multicams)
        if (m_project.angleAt(grp.id, m_position) >= 0) g = &grp;
    QVariantList angles;
    for (std::size_t i = 0; i < g->angles.size(); ++i) {
        const MediaAsset* a = m_project.findAsset(g->angles[i].assetId);
        const TimeUs s = g->start + g->angles[i].offset, e = s + (a ? a->duration : 0);
        angles << QVariantMap{{QStringLiteral("name"), qstr(g->angles[i].name)},
                              {QStringLiteral("file"), a ? qstr(a->name) : QString()},
                              {QStringLiteral("available"), m_position >= s && m_position < e}};
    }
    m[QStringLiteral("id")] = qstr(g->id);
    m[QStringLiteral("name")] = qstr(g->name);
    m[QStringLiteral("angles")] = angles;
    m[QStringLiteral("current")] = m_project.angleAt(g->id, m_position);
    return m;
}

bool AppController::switchAngle(int angle) {
    const QVariantMap mc = multicam();
    if (mc.isEmpty()) return false;
    std::string error;
    const std::string gid = str(mc.value(QStringLiteral("id")).toString());
    const TimeUs at = m_position;
    const bool ok = apply([&](Project& p) { return p.switchAngle(gid, angle, at, &error); });
    if (!ok && !error.empty()) setStatus(qstr(error));
    emit multicamChanged();
    return ok;
}
