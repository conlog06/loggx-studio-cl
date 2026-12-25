// AppController: Beispielprojekt, Einführung, Export-Warteschlange
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <algorithm>
#include <cmath>

#include "AppController.h"
#include "Workers.h"

using namespace loggx;

namespace {
QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }
}  // namespace

// ------------------------------------------------------------ Einführung

bool AppController::tourDone() const {
    // Wer schon Projekte hat, braucht die Einführung nicht von allein
    return QSettings().value(QStringLiteral("ui/tourDone"), !recentProjects().isEmpty()).toBool();
}
void AppController::setTourDone() { QSettings().setValue(QStringLiteral("ui/tourDone"), true); }

void AppController::newSampleProject() {
    newFromTemplate(false, 1920, 1080, 30, 120);
    Project& p = m_project;
    p.name = str(tr("Beispielprojekt"));
    const TimeUs beat = p.beatDuration();   // 0,5 s
    auto firstTrack = [&](TrackKind k) -> std::string {
        for (const Track& t : p.tracks)
            if (t.kind == k) return t.id;
        return p.addTrack(k);
    };
    // Titel im Takt, mit Bewegung und Übergängen
    const std::string video = firstTrack(TrackKind::Video);
    struct T {
        QString text;
        std::uint32_t color;
        double size;
    };
    const std::vector<T> titles = {{tr("Hallo!"), 0xFFFFFFFFu, 0.22},
                                   {tr("Das ist dein\nerstes Projekt"), 0xFF5B8CFFu, 0.13},
                                   {tr("Klick mich an\nund ändere den Text"), 0xFFFFC857u, 0.11},
                                   {tr("Jetzt du."), 0xFFFF5B8Cu, 0.18}};
    TimeUs t = 0;
    for (std::size_t i = 0; i < titles.size(); ++i) {
        const std::string id = p.addTitleClip(video, t, str(titles[i].text));
        Clip* c = p.findClip(id);
        if (!c) continue;
        c->duration = 8 * beat;
        c->title.size = titles[i].size;
        c->title.color = titles[i].color;
        c->fadeIn = c->fadeOut = 0;   // Übergänge übernehmen das; erstes Bild nicht schwarz
        c->keys["scale"] = {{0, 0.85}, {beat, 1.0}, {8 * beat, 1.08}};
        if (i > 0) {
            c->transition = i == 2 ? TransitionType::Slide : TransitionType::Crossfade;
            c->transitionDuration = beat;
        }
        t += 8 * beat;
    }
    // Musik: Schlagzeug, Bass, Akkorde (Am – F – C – G)
    const TimeUs length = t;
    auto midi = [&](const std::string& name, InstrumentType type, double gain) -> Clip* {
        const std::string id = p.addTrack(TrackKind::Instrument, name);
        Track* tr = p.findTrack(id);
        tr->instrument = type;
        tr->gain = gain;
        const std::string clip = p.addMidiClip(id, 0, length);
        return p.findClip(clip);
    };
    const int beats = static_cast<int>(length / beat);
    if (Clip* d = midi("Schlagzeug", InstrumentType::Drums, 0.8))
        for (int b = 0; b < beats; ++b) {
            d->notes.push_back({b % 2 == 0 ? 36 : 38, b * beat, beat / 2, 0.9});
            for (int h = 0; h < 2; ++h) d->notes.push_back({42, b * beat + h * beat / 2, beat / 4, h ? 0.4 : 0.6});
        }
    const int roots[4] = {57, 53, 48, 55};
    const int thirds[4] = {3, 4, 4, 4};
    if (Clip* b = midi("Bass", InstrumentType::Bass, 0.8))
        for (int k = 0; k < beats; ++k) b->notes.push_back({roots[(k / 4) % 4] - 12, k * beat, beat * 3 / 4, 0.8});
    if (Clip* a = midi("Akkorde", InstrumentType::ElectricPiano, 0.6))
        for (int bar = 0; bar < beats / 4; ++bar)
            for (int n : {0, thirds[bar % 4], 7}) a->notes.push_back({roots[bar % 4] + n, bar * 4 * beat, 4 * beat - 50'000, 0.6});
    // Leere Instrumentspur der Vorlage entfernen
    for (std::size_t i = p.tracks.size(); i-- > 0;)
        if (p.tracks[i].kind == TrackKind::Instrument && p.tracks[i].clips.empty()) p.removeTrack(p.tracks[i].id);
    publish();
    setDirty(false);
    seekUs(0);
    setStatus(tr("Beispielprojekt – Leertaste zum Abspielen"));
}

// ------------------------------------------------------------ Export-Warteschlange

QVariantList AppController::exportQueue() const {
    QVariantList out;
    for (const QueuedExport& q : m_queue)
        out << QVariantMap{{QStringLiteral("name"), QFileInfo(qstr(q.settings.path)).fileName()},
                           {QStringLiteral("info"), QStringLiteral("%1×%2").arg(q.settings.width).arg(q.settings.height)},
                           {QStringLiteral("state"), q.state},   // 0 wartet, 1 läuft, 2 fertig, 3 Fehler
                           {QStringLiteral("message"), q.message}};
    return out;
}

bool AppController::enqueue(const Project& project, const QString& path, int width, int height, int codec, int quality, bool hdr) {
    ExportSettings s;
    if (project.duration() <= 0 || !videoSettings(project, path, width, height, codec, quality, hdr, s)) return false;
    // Zwei Aufträge dürfen nicht dieselbe Datei schreiben
    for (int n = 2; std::any_of(m_queue.begin(), m_queue.end(), [&](const QueuedExport& q) { return q.state < 2 && q.settings.path == s.path; }); ++n) {
        const QFileInfo fi(path);
        s.path = str(fi.path() + QLatin1Char('/') + fi.completeBaseName() + QStringLiteral(" (%1).").arg(n) + QFileInfo(qstr(s.path)).suffix());
    }
    m_queue.push_back({project, s, 0, {}});
    emit queueChanged();
    return true;
}

bool AppController::queueVideo(const QUrl& url, int width, int height, int codec, int quality, bool hdr) {
    const QString path = url.toLocalFile();
    if (path.isEmpty() || !enqueue(m_project, path, width, height, codec, quality, hdr)) return false;
    setStatus(tr("In der Warteschlange: %1").arg(QFileInfo(path).fileName()));
    return true;
}

int AppController::queueProjects(const QList<QUrl>& projects, const QUrl& folder, int shortSide, int codec, int quality) {
    int added = 0;
    QStringList failed;
    for (const QUrl& u : projects) {
        const QString file = u.toLocalFile();
        Project p;
        std::string error;
        bool ok = Project::loadFile(str(file), p, &error);
        // Fehlende Medien würden stillschweigend schwarze Bilder ergeben
        for (const MediaAsset& a : p.assets) ok = ok && QFileInfo::exists(qstr(a.path));
        int w = p.width, h = p.height;
        if (shortSide > 0) {
            const double k = static_cast<double>(shortSide) / std::max(1, std::min(w, h));
            w = static_cast<int>(std::lround(w * k / 2)) * 2;
            h = static_cast<int>(std::lround(h * k / 2)) * 2;
        }
        const QString out = folder.toLocalFile() + QLatin1Char('/') + QFileInfo(file).completeBaseName() + QStringLiteral(".mp4");
        if (ok && enqueue(p, out, w, h, codec, quality, p.hdr && codec >= 1)) ++added;
        else failed << QFileInfo(file).fileName();
    }
    setStatus(failed.isEmpty() ? tr("%1 Projekt(e) in der Warteschlange").arg(added)
                               : tr("%1 Projekt(e) in der Warteschlange, nicht möglich (leer oder Medien fehlen): %2").arg(added).arg(failed.join(QStringLiteral(", "))));
    return added;
}

void AppController::startQueue() {
    if (m_exportWorker || m_queueRunning) return;
    m_queueRunning = true;
    emit queueChanged();
    runNextInQueue();
}

void AppController::runNextInQueue() {
    const auto next = std::find_if(m_queue.begin(), m_queue.end(), [](const QueuedExport& q) { return q.state == 0; });
    if (!m_queueRunning || next == m_queue.end()) {
        const bool was = m_queueRunning;
        m_queueRunning = false;
        emit queueChanged();
        if (was) {
            const auto count = [&](int s) { return static_cast<int>(std::count_if(m_queue.begin(), m_queue.end(), [&](const QueuedExport& q) { return q.state == s; })); };
            setStatus(count(3) > 0 ? tr("Warteschlange: %1 fertig, %2 fehlgeschlagen").arg(count(2)).arg(count(3)) : tr("Warteschlange fertig: %1 Datei(en)").arg(count(2)));
        }
        return;
    }
    next->state = 1;
    emit queueChanged();
    runExport(next->project, next->settings, ExportWorker::Video, {}, [this](bool ok, bool cancelled, const QString& message) {
        for (QueuedExport& q : m_queue)
            if (q.state == 1) {
                q.state = cancelled ? 0 : ok ? 2 : 3;   // abgebrochen: bleibt in der Liste
                q.message = message;
            }
        if (cancelled) m_queueRunning = false;
        emit queueChanged();
        if (m_queueRunning) runNextInQueue();
        else setStatus(tr("Warteschlange angehalten"));
    });
}

void AppController::removeFromQueue(int index) {
    if (index < 0 || index >= static_cast<int>(m_queue.size()) || m_queue[static_cast<std::size_t>(index)].state == 1) return;
    m_queue.erase(m_queue.begin() + index);
    emit queueChanged();
}

void AppController::clearQueue() {
    m_queue.erase(std::remove_if(m_queue.begin(), m_queue.end(), [](const QueuedExport& q) { return q.state != 1; }), m_queue.end());
    emit queueChanged();
}

// ------------------------------------------------------------ Bewegung

bool AppController::stabilizeSelected(int strength) {
    if (m_task) return false;
    const Clip* c = m_selected.isEmpty() ? nullptr : m_project.findClip(str(m_selected));
    const MediaAsset* a = c && c->kind == ClipKind::Media ? m_project.findAsset(c->assetId) : nullptr;
    if (!a || !a->hasVideo || a->isStill) {
        setStatus(tr("Zuerst einen Videoclip auswählen"));
        return false;
    }
    const std::string id = c->id;
    if (strength < 0) {
        apply([&](Project& p) {
            Clip* k = p.findClip(id);
            const bool had = !k->stab.frames.empty();
            k->stab = {};
            return had;
        });
        setStatus(tr("Stabilisierung entfernt"));
        return true;
    }
    if (c->sourceEnd() - c->in > 15 * 60 * kSecond) {
        setStatus(tr("Bitte zuerst kürzen: Stabilisieren geht bis 15 Minuten je Clip"));
        return false;
    }
    auto snapshot = std::make_shared<const Project>(m_project);
    auto result = std::make_shared<StabilizeResult>();
    runTask(tr("Bewegung wird analysiert …"),
            [=](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                *result = stabilizeClip(*snapshot, id, strength, [&](double p) {
                    progress(p);
                    return !cancel.load();
                });
            },
            [=, this] {
                if (!result->ok) {
                    setStatus(result->cancelled ? tr("Abgebrochen") : tr("Stabilisieren nicht möglich: %1").arg(qstr(result->error)));
                    return;
                }
                apply([&](Project& p) {
                    Clip* k = p.findClip(id);
                    if (!k) return false;
                    k->stab = result->stab;
                    return true;
                });
                const double less = result->shakeBefore > 0 ? 100.0 * (1.0 - result->shakeAfter / result->shakeBefore) : 0.0;
                setStatus(tr("Stabilisiert: %1 % weniger Zittern, Bild um %2 % vergrößert").arg(std::max(0.0, less), 0, 'f', 0).arg((result->stab.zoom - 1) * 100, 0, 'f', 0));
            });
    return true;
}

bool AppController::setSpeedRamp(int shape, double slow) {
    if (m_selected.isEmpty()) return false;
    const std::string id = str(m_selected);
    const Clip* c = m_project.findClip(id);
    const TimeUs want = c ? c->sourceEnd() : 0;
    if (!apply([&](Project& p) { return p.setSpeedRamp(id, shape, slow); })) {
        setStatus(tr("Tempo-Rampe geht nur mit Video- oder Tonclips"));
        return false;
    }
    c = m_project.findClip(id);
    if (shape > 0 && c && want - c->sourceEnd() > 50'000)
        setStatus(tr("Rampe gesetzt – am Ende gekürzt, weil direkt danach ein Clip liegt"));
    else
        setStatus(shape == 0 ? tr("Tempo-Rampe entfernt") : tr("Tempo-Rampe gesetzt"));
    return true;
}

void AppController::setSmoothSlow(bool on) {
    if (m_selected.isEmpty()) return;
    apply([&](Project& p) {
        Clip* c = p.findClip(str(m_selected));
        if (!c || c->kind != ClipKind::Media || c->smoothSlow == on) return false;
        c->smoothSlow = on;
        return true;
    });
}
