// AppController: Hochskalieren, Text vorlesen, Akkorde und Arpeggios
#include <algorithm>
#include <chrono>
#include <cmath>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStandardPaths>

#include "AppController.h"
#include "Speech.h"
#include "Workers.h"
#include "loggx/core/Harmony.h"
#include "loggx/media/Media.h"

using namespace loggx;

namespace {
QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }

ChordSettings chordSettings(const QVariantMap& m) {
    ChordSettings s;
    s.root = m.value(QStringLiteral("root"), 0).toInt();
    s.minor = m.value(QStringLiteral("minor"), false).toBool();
    s.progression = m.value(QStringLiteral("progression"), 0).toInt();
    s.sevenths = m.value(QStringLiteral("sevenths"), false).toBool();
    s.beatsPerChord = m.value(QStringLiteral("beats"), 4.0).toDouble();
    s.style = static_cast<ChordStyle>(std::clamp(m.value(QStringLiteral("style"), 0).toInt(), 0, 7));
    s.arpStep = m.value(QStringLiteral("step"), 0.5).toDouble();
    s.octaves = m.value(QStringLiteral("octaves"), 1).toInt();
    s.octave = m.value(QStringLiteral("octave"), 4).toInt();
    s.bass = m.value(QStringLiteral("bass"), true).toBool();
    return s;
}
}  // namespace

// Ordner neben dem Projekt (oder unter Videos/Musik) für erzeugte Dateien
QString AppController::createdFolder(const QString& suffix, bool audio) const {
    const QString folder = m_filePath.isEmpty()
                               ? QStandardPaths::writableLocation(audio ? QStandardPaths::MusicLocation : QStandardPaths::MoviesLocation) + QStringLiteral("/LoggX ") + suffix
                               : QFileInfo(m_filePath).absolutePath() + QLatin1Char('/') + projectName() + QStringLiteral(" – ") + suffix;
    return QDir().mkpath(folder) ? folder : QString();
}

// ------------------------------------------------------------ Hochskalieren

bool AppController::upscaleAi() const { return upscaleAiAvailable(); }

bool AppController::upscaleSelected(int factor, bool ai) {
    if (m_task) return false;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* a = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!a || !a->hasVideo || a->width < 2 || a->height < 2) {
        setStatus(tr("Zuerst einen Video- oder Bildclip auswählen"));
        return false;
    }
    if (ai && !upscaleAiAvailable()) {
        setStatus(tr("Diese Version wurde ohne KI gebaut – „Schnell“ geht trotzdem"));
        return false;
    }
    // Größer als 4096 Pixel kann H.264 nicht
    const double k = std::min<double>(std::clamp(factor, 2, 4), 4096.0 / std::max(a->width, a->height));
    if (k < 1.1) {
        setStatus(tr("Das Bild ist schon %1×%2 groß").arg(a->width).arg(a->height));
        return false;
    }
    const int ow = static_cast<int>(std::lround(a->width * k)) & ~1, oh = static_cast<int>(std::lround(a->height * k)) & ~1;
    const QString folder = createdFolder(tr("Hochskaliert"), false);
    if (folder.isEmpty()) {
        setStatus(tr("Ordner kann nicht angelegt werden"));
        return false;
    }
    const MediaAsset asset = *a;
    const std::string id = c->id;
    const TimeUs from = asset.isStill ? 0 : c->in, to = asset.isStill ? 0 : std::min(c->sourceEnd(), asset.duration);
    QString base = QFileInfo(qstr(asset.path)).completeBaseName(), out;
    for (int n = 1; out.isEmpty() || QFile::exists(out); ++n)
        out = folder + QLatin1Char('/') + base + QStringLiteral(" %1x%2%3").arg(ow).arg(oh).arg(n > 1 ? QStringLiteral(" (%1)").arg(n) : QString()) + (asset.isStill ? QStringLiteral(".png") : QStringLiteral(".mp4"));
    pause();
    auto error = std::make_shared<std::string>();
    auto ok = std::make_shared<bool>(false);
    runTask(tr("Hochskalieren …"),
            [=, this](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                auto last = std::chrono::steady_clock::now();
                if (asset.isStill) {
                    VideoReader r;
                    std::vector<std::uint8_t> px, big;
                    if (!r.open(asset.path, error.get())) return;
                    if (!r.frameAt(0, asset.width, asset.height, px)) {
                        *error = "Bild kann nicht gelesen werden";
                        return;
                    }
                    if (!upscaleImage(px, asset.width, asset.height, ow, oh, ai, big, error.get(), [&](double p) {
                            progress(p);
                            return !cancel.load();
                        }))
                        return;
                    *ok = QImage(big.data(), ow, oh, ow * 4, QImage::Format_RGBA8888).save(out);
                    if (!*ok) *error = "Datei kann nicht geschrieben werden";
                    return;
                }
                *ok = upscaleVideo(asset, from, to, ow, oh, ai, str(out), error.get(), [&](double p, double left) {
                    progress(p);
                    const auto now = std::chrono::steady_clock::now();
                    if (now - last > std::chrono::seconds(2)) {   // Restzeit anzeigen
                        last = now;
                        const QString text = left > 5400 ? tr("Hochskalieren … noch ca. %1 Std.").arg(left / 3600, 0, 'f', 1)
                                             : left > 90 ? tr("Hochskalieren … noch ca. %1 Min.").arg(std::ceil(left / 60))
                                                         : tr("Hochskalieren … noch ca. %1 Sek.").arg(std::ceil(left));
                        QMetaObject::invokeMethod(this, [this, text] {
                            m_workLabel = text;
                            emit workChanged();
                        }, Qt::QueuedConnection);
                    }
                    return !cancel.load();
                });
            },
            [=, this] {
                MediaAsset big;
                if (!*ok || !probeMedia(str(out), big)) {
                    QFile::remove(out);
                    setStatus(*error == "Abgebrochen" ? tr("Abgebrochen") : tr("Hochskalieren nicht möglich: %1").arg(qstr(*error)));
                    return;
                }
                const bool placed = apply([&](Project& p) {
                    Clip* k = p.findClip(id);
                    if (!k) return false;
                    const std::string assetId = p.addAsset(big);
                    k = p.findClip(id);
                    k->assetId = assetId;
                    if (!asset.isStill) {   // die neue Datei beginnt beim alten Einstiegspunkt
                        k->in = std::max<TimeUs>(0, k->in - from);
                        for (StabFrame& f : k->stab.frames) f.src -= from;
                    }
                    return true;
                });
                setStatus(placed ? tr("Hochskaliert auf %1×%2%3 – Rückgängig holt das Original zurück").arg(ow).arg(oh).arg(asset.hdr.empty() ? QString() : tr(" (HDR wurde zu SDR)"))
                                 : tr("Hochskaliert, aber der Clip ist nicht mehr da: %1").arg(out));
            });
    return true;
}

// ------------------------------------------------------------ Vorlesen

QVariantList AppController::speechVoiceList() const {
    std::vector<SpeechVoice> voices = speechVoices();
    // Deutsch zuerst, dann nach Sprache
    std::stable_sort(voices.begin(), voices.end(), [](const SpeechVoice& a, const SpeechVoice& b) {
        const bool da = a.language.startsWith(QLatin1String("de"), Qt::CaseInsensitive), db = b.language.startsWith(QLatin1String("de"), Qt::CaseInsensitive);
        return da != db ? da : a.language < b.language;
    });
    QVariantList out;
    for (const SpeechVoice& v : voices)
        out << QVariantMap{{QStringLiteral("id"), v.id}, {QStringLiteral("name"), QStringLiteral("%1 (%2)").arg(v.name, v.language)}};
    return out;
}

bool AppController::speakText(const QString& text, const QString& voice, double rate) {
    if (text.trimmed().isEmpty()) {
        setStatus(tr("Zuerst einen Text eingeben"));
        return false;
    }
    return speakParts({{m_position, text.trimmed()}}, voice, rate);
}

bool AppController::speakTitles(const QString& voice, double rate) {
    std::vector<std::pair<TimeUs, QString>> parts;
    for (const Track& t : m_project.tracks)
        for (const Clip& c : t.clips) {
            const QString text = qstr(c.title.text).trimmed();
            if (c.kind == ClipKind::Title && c.title.sticker.empty() && !text.isEmpty()) parts.push_back({c.start, text});
        }
    if (parts.empty()) {
        setStatus(tr("Keine Titel oder Untertitel im Projekt"));
        return false;
    }
    std::sort(parts.begin(), parts.end());
    return speakParts(parts, voice, rate);
}

bool AppController::speakParts(const std::vector<std::pair<TimeUs, QString>>& parts, const QString& voice, double rate) {
    if (m_task) return false;
    const QString folder = createdFolder(tr("Sprecher"), true);
    if (folder.isEmpty()) {
        setStatus(tr("Ordner kann nicht angelegt werden"));
        return false;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss-zzz"));
    auto files = std::make_shared<std::vector<std::pair<TimeUs, QString>>>();
    auto error = std::make_shared<QString>();
    runTask(tr("Text wird gesprochen …"),
            [=](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                for (std::size_t i = 0; i < parts.size() && !cancel; ++i) {
                    const QString file = folder + QStringLiteral("/Sprecher %1 %2.wav").arg(stamp).arg(i + 1, 3, 10, QLatin1Char('0'));
                    if (!speakToFile(parts[i].second, voice, rate, file, error.get())) return;
                    files->push_back({parts[i].first, file});
                    progress(static_cast<double>(i + 1) / static_cast<double>(parts.size()));
                }
            },
            [=, this] {
                int placed = 0, late = 0;
                std::string select;
                if (!files->empty())
                    apply([&](Project& p) {
                        const std::string name = str(tr("Sprecher"));
                        std::string track;
                        for (const Track& t : p.tracks)
                            if (t.kind == TrackKind::Audio && t.name == name) track = t.id;
                        if (track.empty()) track = p.addTrack(TrackKind::Audio, name);
                        TimeUs free = 0;
                        for (const auto& [at, file] : *files) {
                            MediaAsset a;
                            if (!probeMedia(str(file), a)) continue;
                            // Dauert der vorige Satz länger, rückt dieser nach hinten
                            TimeUs start = std::max(at, free);
                            if (start > at + 100'000) ++late;
                            const std::string asset = p.addAsset(a);
                            const Track* t = p.findTrack(track);
                            for (const Clip& c : t->clips)
                                if (start < c.end() && c.start < start + a.duration) start = c.end();
                            const std::string id = p.addClip(track, asset, start);
                            if (id.empty()) continue;
                            free = start + p.findClip(id)->duration;
                            if (select.empty()) select = id;
                            ++placed;
                        }
                        return placed > 0;
                    });
                if (!select.empty()) setSelectedClipId(qstr(select));
                if (placed == 0) setStatus(tr("Vorlesen nicht möglich: %1").arg(error->isEmpty() ? tr("abgebrochen") : *error));
                else if (late > 0) setStatus(tr("%1 Texte gesprochen – %2 davon beginnen später, weil der Satz davor länger dauert (Tempo erhöhen hilft)").arg(placed).arg(late));
                else setStatus(tr("%1 Text(e) gesprochen, auf der Spur „Sprecher“").arg(placed));
            });
    return true;
}

// ------------------------------------------------------------ Akkorde

QStringList AppController::chordPresets() const {
    QStringList out;
    for (const ChordProgression& p : chordProgressions()) out << qstr(p.name);
    return out;
}

QString AppController::chordPreview(const QVariantMap& settings) const {
    QStringList out;
    for (const std::string& n : chordNames(chordSettings(settings))) out << qstr(n);
    return out.join(QStringLiteral(" – "));
}

// Tonart eines schon analysierten Musikstücks im Projekt: {root, minor} oder leer
QVariantMap AppController::projectKey() const {
    for (const MediaAsset& a : m_project.assets)
        if (a.key >= 0) return {{QStringLiteral("root"), a.key}, {QStringLiteral("minor"), a.keyMinor}};
    return {};
}

bool AppController::insertChords(const QVariantMap& settings) {
    const ChordSettings s = chordSettings(settings);
    const bool replace = settings.value(QStringLiteral("replace"), true).toBool();
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const TimeUs beat = m_project.beatDuration();
    if (!c || c->kind != ClipKind::Midi) {
        if (!addMidiClip()) return false;
        // neuer Clip: genau so lang wie die Akkordfolge
        const auto chords = static_cast<double>(chordNames(s).size());
        const std::string id = str(m_selected);
        const TimeUs want = static_cast<TimeUs>(chords * s.beatsPerChord * static_cast<double>(beat));
        m_project.trimClipEnd(id, m_project.findClip(id)->start + want);
    }
    const std::string id = str(m_selected);
    std::size_t count = 0;
    const bool ok = apply([&](Project& p) {
        Clip* k = p.findClip(id);
        if (!k || k->kind != ClipKind::Midi) return false;
        const std::vector<Note> notes = makeChords(s, beat, k->in, k->duration);
        count = notes.size();
        if (replace) k->notes = notes;
        else k->notes.insert(k->notes.end(), notes.begin(), notes.end());
        return count > 0;
    });
    if (ok) setStatus(tr("%1 Noten eingefügt: %2").arg(count).arg(chordPreview(settings)));
    return ok;
}

bool AppController::arpeggiateSelected(int style, double stepBeats, int octaves) {
    const std::string id = str(m_selected);
    const auto step = static_cast<TimeUs>(std::clamp(stepBeats, 0.0625, 4.0) * static_cast<double>(m_project.beatDuration()));
    return apply([&](Project& p) {
        Clip* c = p.findClip(id);
        if (!c || c->kind != ClipKind::Midi || c->notes.empty()) return false;
        c->notes = arpeggiate(c->notes, static_cast<ChordStyle>(std::clamp(style, 4, 7)), step, octaves);
        return true;
    });
}

bool AppController::snapNotesToKey(int root, bool minor) {
    const std::string id = str(m_selected);
    int changed = 0;
    apply([&](Project& p) {
        Clip* c = p.findClip(id);
        if (c && c->kind == ClipKind::Midi) changed = snapToScale(c->notes, root, minor);
        return changed > 0;
    });
    setStatus(changed > 0 ? tr("%1 Noten in die Tonart geschoben").arg(changed) : tr("Alle Noten passen schon zur Tonart"));
    return changed > 0;
}
