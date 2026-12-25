#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "LiveStudio.h"

#include <QAbstractNativeEventFilter>
#include <QCamera>
#include <QCameraDevice>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QVideoSink>
#include <algorithm>
#include <thread>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#include <QScreenCapture>
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
#include <QCapturableWindow>
#include <QWindowCapture>
#endif

#include "DjController.h"
#include "loggx/media/Media.h"

using loggx::LiveEncoder;
using loggx::LiveOutputState;

namespace {
QString qstr(const std::string& s) { return QString::fromStdString(s); }

struct Platform {
    const char *id, *name, *server, *help;
};
const Platform kPlatforms[] = {
    {"twitch", "Twitch", "rtmp://live.twitch.tv/app", "Schlüssel: dashboard.twitch.tv → Einstellungen → Stream. Höchstens 6000 kbit/s."},
    {"youtube", "YouTube", "rtmps://a.rtmps.youtube.com/live2", "Schlüssel: studio.youtube.com → Erstellen → Livestream starten → Stream. Der erste Stream muss dort einmalig freigeschaltet werden."},
    {"kick", "Kick", "", "Server und Schlüssel: Kick-Dashboard → Kanal → Stream-URL und Schlüssel."},
    {"facebook", "Facebook", "rtmps://live-api-s.facebook.com:443/rtmp", "Schlüssel: facebook.com/live/producer → Streaming-Software."},
    {"tiktok", "TikTok", "", "Server und Schlüssel bekommst du nur, wenn TikTok dein Konto dafür freigeschaltet hat (TikTok LIVE Producer)."},
    {"custom", "Eigener Server", "", "Jede RTMP- oder RTMPS-Adresse, zum Beispiel ein eigener Server oder Restream."},
};
const Platform& platformOf(const QString& id) {
    for (const Platform& p : kPlatforms)
        if (id == QLatin1String(p.id)) return p;
    return kPlatforms[5];
}
const char* const kChannelNames[] = {"Mikrofon", "Computer-Ton", "DJ-Modus", "Videos"};
}  // namespace

// ------------------------------------------------------------ Geräte

struct LiveStudio::Capture {
    std::shared_ptr<LiveFrameSlot> slot = std::make_shared<LiveFrameSlot>();
    std::unique_ptr<QObject> owner;
    bool test = false, opened = false;
    int retry = 0;
};

// ------------------------------------------------------------ Tasten auch im Spiel (Windows)

#ifdef _WIN32
struct LiveStudio::Hotkeys : QAbstractNativeEventFilter {
    LiveStudio* live;
    std::vector<int> ids;
    explicit Hotkeys(LiveStudio* l) : live(l) {
        qApp->installNativeEventFilter(this);
        const auto add = [&](int id, UINT key) {
            if (RegisterHotKey(nullptr, 0x4C00 + id, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, key)) ids.push_back(id);
        };
        for (int i = 1; i <= 9; ++i) add(i, static_cast<UINT>('0' + i));
        add(10, 'M');
        add(11, 'R');
        add(12, 'A');
    }
    ~Hotkeys() override {
        for (int id : ids) UnregisterHotKey(nullptr, 0x4C00 + id);
        qApp->removeNativeEventFilter(this);
    }
    bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
        const auto* m = static_cast<MSG*>(message);
        if (m->message != WM_HOTKEY || m->hwnd) return false;
        const int id = static_cast<int>(m->wParam) - 0x4C00;
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) return false;
        QMetaObject::invokeMethod(live, [l = live, id] { l->hotkey(id); }, Qt::QueuedConnection);
        return true;
    }
};
#else
struct LiveStudio::Hotkeys {
    explicit Hotkeys(LiveStudio*) {}
};
#endif

void LiveStudio::hotkey(int id) {
    if (id >= 1 && id <= 9) selectScene(id - 1);
    else if (id == 10) setAudio(LiveMixer::Mic, {{QStringLiteral("mute"), !m_mixer.settings(LiveMixer::Mic).mute}});
    else if (id == 11) saveReplay();
    else if (id == 12) recording() ? stopRecording() : static_cast<void>(startRecording());
}

// ------------------------------------------------------------ Aufbau

LiveStudio::LiveStudio(DjController* dj, QObject* parent, const QString& configFile)
    : QObject(parent), m_dj(dj), m_configFile(configFile), m_engine(&m_mixer) {
    if (m_configFile.isEmpty()) m_configFile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/live.json");
    m_settings = {{QStringLiteral("width"), 1920}, {QStringLiteral("height"), 1080}, {QStringLiteral("fps"), 30}, {QStringLiteral("videoKbps"), 6000},
                  {QStringLiteral("audioKbps"), 160}, {QStringLiteral("transition"), 1}, {QStringLiteral("transitionMs"), 300},
                  {QStringLiteral("replaySeconds"), 30}, {QStringLiteral("globalKeys"), true}, {QStringLiteral("chatChannel"), QString()},
                  {QStringLiteral("recordWithStream"), false}, {QStringLiteral("software"), false}};
    // DJ-Ton wäre mit dem Computer-Ton doppelt zu hören
    LiveMixer::Settings off;
    off.mute = DesktopAudio::available();
    m_mixer.set(LiveMixer::Dj, off);
    load();
    connect(&m_engine, &LiveEngine::frameReady, this, &LiveStudio::frameReady);
    connect(&m_engine, &LiveEngine::encodeFailed, this, [this] {
        if (!m_encoder) return;
        setStatus(tr("Der Video-Encoder ist ausgefallen – Ausgabe beendet"));
        m_streaming = false;
        m_replay = false;
        m_recordId = 0;
        m_liveSince = m_recordSince = -1;
        releaseEncoder();
        emit outputChanged();
    });
    connect(&m_chat, &LiveChat::changed, this, [this] {
        pushState();
        emit chatChanged();
    });
    m_tick.setInterval(100);
    connect(&m_tick, &QTimer::timeout, this, &LiveStudio::onTick);
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(800);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { save(); });
}

LiveStudio::~LiveStudio() {
    if (m_saveTimer.isActive()) save();
    m_hotkeys.reset();
    if (m_dj) m_dj->setLiveTap({});
    m_engine.setEncoder(nullptr);
    if (m_encoder) m_encoder->close();
    for (const auto& t : m_threads)   // Dateien fertig schreiben
        if (t) t->wait();
    m_engine.finish();
    m_captures.clear();
}

void LiveStudio::setStatus(const QString& s) {
    m_status = s;
    emit statusChanged();
}

QString LiveStudio::freshId() { return QStringLiteral("l%1").arg(m_next++); }

void LiveStudio::load() {
    QFile f(m_configFile);
    if (f.open(QIODevice::ReadOnly)) {
        const QVariantMap m = QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
        m_next = std::max(1, m.value(QStringLiteral("next"), 1).toInt());
        const QVariantMap saved = m.value(QStringLiteral("settings")).toMap();
        for (auto it = saved.begin(); it != saved.end(); ++it)
            if (m_settings.contains(it.key())) m_settings[it.key()] = it.value();
        for (const QVariant& v : m.value(QStringLiteral("scenes")).toList()) {
            const QVariantMap sm = v.toMap();
            LiveScene s{sm.value(QStringLiteral("id")).toString(), sm.value(QStringLiteral("name")).toString(), {}};
            for (const QVariant& x : sm.value(QStringLiteral("sources")).toList()) s.sources.push_back(LiveSource::fromMap(x.toMap()));
            if (!s.id.isEmpty() && !scene(s.id)) m_scenes.push_back(std::move(s));
        }
        m_current = m.value(QStringLiteral("current")).toString();
        m_studio = m.value(QStringLiteral("studio")).toBool();
        m_micDevice = m.value(QStringLiteral("mic")).toString();
        m_deskDevice = m.value(QStringLiteral("desktop")).toString();
        const QVariantList ch = m.value(QStringLiteral("audio")).toList();
        for (int i = 0; i < std::min<int>(LiveMixer::kChannels, static_cast<int>(ch.size())); ++i) {
            const QVariantMap a = ch[i].toMap();
            m_mixer.set(static_cast<LiveMixer::Channel>(i), {std::clamp(a.value(QStringLiteral("db")).toDouble(), -60.0, 12.0), a.value(QStringLiteral("mute")).toBool(),
                                                             std::clamp(a.value(QStringLiteral("delay")).toDouble(), 0.0, 2000.0), a.value(QStringLiteral("gate")).toBool(),
                                                             std::clamp(a.value(QStringLiteral("gateDb"), -45.0).toDouble(), -80.0, -10.0)});
        }
        QSettings keys;   // Schlüssel getrennt und nur auf Wunsch
        for (const QVariant& v : m.value(QStringLiteral("targets")).toList()) {
            const QVariantMap t = v.toMap();
            Target x;
            x.platform = t.value(QStringLiteral("platform")).toString();
            x.name = t.value(QStringLiteral("name")).toString();
            x.server = t.value(QStringLiteral("server")).toString();
            x.enabled = t.value(QStringLiteral("enabled"), true).toBool();
            x.remember = t.value(QStringLiteral("remember")).toBool();
            if (x.remember) x.key = keys.value(QStringLiteral("live/key%1").arg(m_targets.size())).toString();
            m_targets.push_back(x);
        }
    }
    if (m_scenes.empty()) {
        LiveScene s{freshId(), tr("Szene 1"), {}};
        m_scenes.push_back(s);
    }
    if (!scene(m_current)) m_current = m_scenes.front().id;
    m_program = m_current;
}

void LiveStudio::save() const {
    QVariantList scenes, targets, audio;
    for (const LiveScene& s : m_scenes) {
        QVariantList src;
        for (const LiveSource& x : s.sources) src << x.toMap();
        scenes << QVariantMap{{"id", s.id}, {"name", s.name}, {"sources", src}};
    }
    QSettings keys;
    keys.remove(QStringLiteral("live"));
    for (std::size_t i = 0; i < m_targets.size(); ++i) {
        const Target& t = m_targets[i];
        targets << QVariantMap{{"platform", t.platform}, {"name", t.name}, {"server", t.server}, {"enabled", t.enabled}, {"remember", t.remember}};
        if (t.remember && !t.key.isEmpty()) keys.setValue(QStringLiteral("live/key%1").arg(i), t.key);
    }
    for (int i = 0; i < LiveMixer::kChannels; ++i) {
        const auto s = m_mixer.settings(static_cast<LiveMixer::Channel>(i));
        audio << QVariantMap{{"db", s.db}, {"mute", s.mute}, {"delay", s.delayMs}, {"gate", s.gate}, {"gateDb", s.gateDb}};
    }
    const QVariantMap m{{"next", m_next}, {"settings", m_settings}, {"scenes", scenes}, {"current", m_current}, {"studio", m_studio},
                        {"mic", m_micDevice}, {"desktop", m_deskDevice}, {"audio", audio}, {"targets", targets}};
    QDir().mkpath(QFileInfo(m_configFile).absolutePath());
    QSaveFile f(m_configFile);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(QJsonObject::fromVariantMap(m)).toJson());
        f.commit();
    }
}

// ------------------------------------------------------------ Szenen

LiveScene* LiveStudio::scene(const QString& id) {
    for (LiveScene& s : m_scenes)
        if (s.id == id) return &s;
    return nullptr;
}
const LiveScene* LiveStudio::scene(const QString& id) const { return const_cast<LiveStudio*>(this)->scene(id); }

LiveSource* LiveStudio::sourceIn(const QString& id) {
    if (LiveScene* s = scene(m_current))
        for (LiveSource& x : s->sources)
            if (x.id == id) return &x;
    return nullptr;
}

void LiveStudio::pushState() {
    LiveEngine::State st;
    if (const LiveScene* s = scene(m_program)) st.program = std::make_shared<LiveScene>(*s);
    if (m_studio)
        if (const LiveScene* s = scene(m_current)) st.preview = std::make_shared<LiveScene>(*s);
    for (const auto& [key, c] : m_captures) st.slotMap[key] = c->slot;
    st.size = QSize(m_settings.value(QStringLiteral("width")).toInt(), m_settings.value(QStringLiteral("height")).toInt());
    st.fps = m_settings.value(QStringLiteral("fps")).toInt();
    st.transition = m_settings.value(QStringLiteral("transition")).toInt();
    st.transitionMs = m_settings.value(QStringLiteral("transitionMs")).toInt();
    st.song = m_dj ? m_dj->nowPlaying() : QString();
    st.chat = m_chat.lines();
    st.liveSince = m_liveSince;
    m_engine.setState(st);
}

void LiveStudio::changed(bool sceneList) {
    if (sceneList) emit scenesChanged();
    emit sourcesChanged();
    if (running()) syncInputs();
    pushState();
    m_saveTimer.start();
}

QVariantList LiveStudio::scenes() const {
    QVariantList out;
    for (const LiveScene& s : m_scenes)
        out << QVariantMap{{"id", s.id}, {"name", s.name}, {"current", s.id == m_current}, {"onAir", s.id == m_program}, {"count", static_cast<int>(s.sources.size())}};
    return out;
}

void LiveStudio::setCurrentScene(const QString& id) {
    if (id == m_current || !scene(id)) return;
    m_current = id;
    if (!m_studio) m_program = id;
    m_selected.clear();
    changed(true);
}

void LiveStudio::selectScene(int i) {
    if (i >= 0 && i < static_cast<int>(m_scenes.size())) setCurrentScene(m_scenes[static_cast<std::size_t>(i)].id);
}

void LiveStudio::takeToProgram() {
    if (m_program == m_current) return;
    const QString old = m_program;
    m_program = m_current;
    m_current = old;   // wie bei OBS: danach liegt die alte Szene in der Vorschau
    m_selected.clear();
    changed(true);
}

QString LiveStudio::addScene(const QString& name) {
    LiveScene s{freshId(), name.trimmed().isEmpty() ? tr("Szene %1").arg(m_scenes.size() + 1) : name.trimmed(), {}};
    const QString id = s.id;
    m_scenes.push_back(std::move(s));
    setCurrentScene(id);
    return id;
}

void LiveStudio::renameScene(const QString& id, const QString& name) {
    if (LiveScene* s = scene(id); s && !name.trimmed().isEmpty()) {
        s->name = name.trimmed();
        changed(true);
    }
}

void LiveStudio::duplicateScene(const QString& id) {
    const LiveScene* s = scene(id);
    if (!s) return;
    LiveScene copy = *s;
    copy.id = freshId();
    copy.name = tr("%1 Kopie").arg(s->name);
    for (LiveSource& x : copy.sources) x.id = freshId();
    m_scenes.push_back(copy);
    setCurrentScene(copy.id);
}

void LiveStudio::removeScene(const QString& id) {
    if (m_scenes.size() < 2) return;
    m_scenes.erase(std::remove_if(m_scenes.begin(), m_scenes.end(), [&](const LiveScene& s) { return s.id == id; }), m_scenes.end());
    if (!scene(m_current)) m_current = m_scenes.front().id;
    if (!scene(m_program)) m_program = m_current;
    m_selected.clear();
    changed(true);
}

void LiveStudio::moveScene(const QString& id, int by) {
    for (int i = 0; i < static_cast<int>(m_scenes.size()); ++i)
        if (m_scenes[static_cast<std::size_t>(i)].id == id) {
            const int k = i + by;
            if (k < 0 || k >= static_cast<int>(m_scenes.size())) return;
            std::swap(m_scenes[static_cast<std::size_t>(i)], m_scenes[static_cast<std::size_t>(k)]);
            changed(true);
            return;
        }
}

void LiveStudio::setStudioMode(bool on) {
    if (on == m_studio) return;
    m_studio = on;
    if (!on) m_current = m_program;   // was auf Sendung ist, bleibt
    emit settingsChanged();
    changed(true);
}

void LiveStudio::changeSettings(const QVariantMap& values) {
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!m_settings.contains(it.key())) continue;
        const bool format = it.key() == QLatin1String("width") || it.key() == QLatin1String("height") || it.key() == QLatin1String("fps") ||
                            it.key() == QLatin1String("videoKbps") || it.key() == QLatin1String("audioKbps") || it.key() == QLatin1String("software");
        if (format && m_encoder) continue;
        m_settings[it.key()] = it.value();
    }
    m_settings[QStringLiteral("width")] = std::clamp(m_settings.value(QStringLiteral("width")).toInt(), 320, 3840) & ~1;
    m_settings[QStringLiteral("height")] = std::clamp(m_settings.value(QStringLiteral("height")).toInt(), 320, 3840) & ~1;
    m_settings[QStringLiteral("fps")] = std::clamp(m_settings.value(QStringLiteral("fps")).toInt(), 10, 60);
    m_settings[QStringLiteral("videoKbps")] = std::clamp(m_settings.value(QStringLiteral("videoKbps")).toInt(), 500, 50000);
    if (values.contains(QStringLiteral("chatChannel"))) joinChat(values.value(QStringLiteral("chatChannel")).toString());
    if (m_encoder && m_replay) m_encoder->setReplaySeconds(m_settings.value(QStringLiteral("replaySeconds")).toDouble());
    if (running()) m_hotkeys = m_settings.value(QStringLiteral("globalKeys")).toBool() ? (m_hotkeys ? std::move(m_hotkeys) : std::make_unique<Hotkeys>(this)) : nullptr;
    emit settingsChanged();
    pushState();
    m_saveTimer.start();
}

// ------------------------------------------------------------ Quellen

QVariantList LiveStudio::sources() const {
    QVariantList out;
    const LiveScene* s = scene(m_current);
    if (!s) return out;
    for (auto it = s->sources.rbegin(); it != s->sources.rend(); ++it) {
        QVariantMap m = it->toMap();
        const auto c = m_captures.find(it->inputKey());
        if (c != m_captures.end()) {
            QMutexLocker lock(&c->second->slot->mutex);
            m[QStringLiteral("error")] = c->second->slot->error;
        } else if ((it->type == QLatin1String("image") || it->type == QLatin1String("video")) && !QFileInfo::exists(it->path)) {
            m[QStringLiteral("error")] = tr("Datei fehlt");
        }
        out << m;
    }
    return out;
}

void LiveStudio::setSelected(const QString& id) {
    if (id == m_selected) return;
    m_selected = id;
    emit sourcesChanged();
}

QVariantMap LiveStudio::source() const {
    const LiveSource* s = const_cast<LiveStudio*>(this)->sourceIn(m_selected);
    return s ? s->toMap() : QVariantMap();
}

QString LiveStudio::addSource(const QVariantMap& m) {
    LiveScene* sc = scene(m_current);
    LiveSource s = LiveSource::fromMap(m);
    static const QStringList types{"screen", "window", "camera", "image", "video", "text", "color", "chat"};
    if (!sc || !types.contains(s.type)) return {};
    s.id = freshId();
    static const QStringList names{tr("Bildschirm"), tr("Fenster"), tr("Webcam"), tr("Bild"), tr("Video"), tr("Text"), tr("Farbe"), tr("Chat")};
    if (s.name.isEmpty()) s.name = names[types.indexOf(s.type)];
    const bool placed = m.contains(QStringLiteral("w"));
    if (!placed) {   // sinnvolle Startlage
        if (s.type == QLatin1String("camera") && !sc->sources.empty()) s.rect = {0.73, 0.70, 0.25, 0.27};
        else if (s.type == QLatin1String("text")) s.rect = {0.04, 0.04, 0.5, 0.12};
        else if (s.type == QLatin1String("chat")) s.rect = {0.74, 0.08, 0.24, 0.5}, s.fontSize = 0.028;
        else if (s.type == QLatin1String("image") && !sc->sources.empty()) s.rect = {0.35, 0.35, 0.3, 0.3};
    }
    if (s.type == QLatin1String("text") && s.text.isEmpty()) s.text = tr("Mein Stream");
    if (s.type == QLatin1String("color")) {
        if (!m.contains(QStringLiteral("color"))) s.color = QColor(0x15, 0x18, 0x1e);
        sc->sources.insert(sc->sources.begin(), s);   // Hintergrund
    } else {
        sc->sources.push_back(s);
    }
    m_selected = s.id;
    changed(true);
    return s.id;
}

void LiveStudio::changeSource(const QString& id, const QVariantMap& values) {
    LiveSource* s = sourceIn(id);
    if (!s) return;
    QVariantMap m = s->toMap();
    for (auto it = values.begin(); it != values.end(); ++it)
        if (it.key() != QLatin1String("id") && it.key() != QLatin1String("type") && m.contains(it.key())) m[it.key()] = it.value();
    *s = LiveSource::fromMap(m);
    changed(false);
}

void LiveStudio::removeSource(const QString& id) {
    LiveScene* s = scene(m_current);
    if (!s) return;
    s->sources.erase(std::remove_if(s->sources.begin(), s->sources.end(), [&](const LiveSource& x) { return x.id == id; }), s->sources.end());
    if (m_selected == id) m_selected.clear();
    changed(true);
}

void LiveStudio::moveSource(const QString& id, int by) {
    LiveScene* s = scene(m_current);
    if (!s) return;
    const int n = static_cast<int>(s->sources.size());
    for (int i = 0; i < n; ++i)
        if (s->sources[static_cast<std::size_t>(i)].id == id) {
            if (i + by < 0 || i + by >= n) return;
            std::swap(s->sources[static_cast<std::size_t>(i)], s->sources[static_cast<std::size_t>(i + by)]);
            changed(false);
            return;
        }
}

void LiveStudio::placeSource(const QString& id, int where) {
    LiveSource* s = sourceIn(id);
    if (!s) return;
    if (where == 0) s->rect = {0, 0, 1, 1};
    else {
        double w = s->rect.width(), h = s->rect.height();
        if (w > 0.6 || h > 0.6) w = 0.27, h = 0.27;
        const double mx = 0.02, my = 0.03;
        const bool right = where == 2 || where == 4, bottom = where == 3 || where == 4;
        s->rect = where == 5 ? QRectF((1 - w) / 2, (1 - h) / 2, w, h) : QRectF(right ? 1 - w - mx : mx, bottom ? 1 - h - my : my, w, h);
    }
    changed(false);
}

QString LiveStudio::sourceAt(double x, double y) const {
    const LiveScene* s = scene(m_current);
    if (s)
        for (auto it = s->sources.rbegin(); it != s->sources.rend(); ++it)
            if (it->visible && !it->locked && it->rect.contains(x, y)) return it->id;
    return {};
}

int LiveStudio::addFiles(const QList<QUrl>& urls) {
    int n = 0;
    for (const QUrl& u : urls) {
        const QString path = u.toLocalFile();
        if (path.isEmpty()) continue;
        const bool image = !QImageReader::imageFormat(path).isEmpty();
        loggx::MediaAsset a;
        if (!image && (!loggx::probeMedia(path.toStdString(), a) || !a.hasVideo)) continue;
        if (!addSource({{"type", image ? "image" : "video"}, {"path", path}, {"name", QFileInfo(path).completeBaseName()}}).isEmpty()) ++n;
    }
    if (n == 0) setStatus(tr("Nur Bilder und Videos lassen sich hinzufügen"));
    return n;
}

QVariantList LiveStudio::devices(const QString& type) const {
    QVariantList out;
    if (type == QLatin1String("screen")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        for (const QScreen* s : QGuiApplication::screens())
            out << QVariantMap{{"id", s->name()}, {"name", QStringLiteral("%1 (%2×%3)").arg(s->name()).arg(qRound(s->size().width() * s->devicePixelRatio())).arg(qRound(s->size().height() * s->devicePixelRatio()))}};
#endif
    } else if (type == QLatin1String("window")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        for (const QCapturableWindow& w : QWindowCapture::capturableWindows())
            if (!w.description().trimmed().isEmpty()) out << QVariantMap{{"id", w.description()}, {"name", w.description()}};
#endif
    } else if (type == QLatin1String("camera")) {
        for (const QCameraDevice& c : QMediaDevices::videoInputs()) out << QVariantMap{{"id", QString::fromUtf8(c.id())}, {"name", c.description()}};
    }
    return out;
}

void LiveStudio::setupGaming(int screen, int camera) {
    const QVariantList screens = devices(QStringLiteral("screen")), cams = devices(QStringLiteral("camera"));
    const QString sid = screen >= 0 && screen < screens.size() ? screens[screen].toMap().value(QStringLiteral("id")).toString() : QString();
    const QString cid = camera >= 0 && camera < cams.size() ? cams[camera].toMap().value(QStringLiteral("id")).toString() : QString();
    // eine leere erste Szene nicht stehen lassen
    const bool empty = m_scenes.size() == 1 && m_scenes.front().sources.empty();
    const QString first = m_scenes.front().id;
    const auto card = [&](const QString& name, const QString& title, const QString& sub) {
        const QString id = addScene(name);
        addSource({{"type", "color"}, {"name", tr("Hintergrund")}, {"color", "#141824"}});
        addSource({{"type", "color"}, {"name", tr("Balken")}, {"color", "#5b8cff"}, {"x", 0.0}, {"y", 0.96}, {"w", 1.0}, {"h", 0.04}});
        moveSource(m_selected, 1);
        addSource({{"type", "text"}, {"name", tr("Titel")}, {"text", title}, {"x", 0.1}, {"y", 0.34}, {"w", 0.8}, {"h", 0.18}, {"fontSize", 0.12}, {"align", 1}});
        addSource({{"type", "text"}, {"name", tr("Zeile darunter")}, {"text", sub}, {"x", 0.1}, {"y", 0.54}, {"w", 0.8}, {"h", 0.1}, {"fontSize", 0.05}, {"align", 1}, {"color", "#9aa2b1"}});
        return id;
    };
    const QString start = card(tr("Gleich geht's los"), tr("Gleich geht's los"), QStringLiteral("{uhr}"));
    if (empty) removeScene(first);
    addScene(tr("Spiel"));
    if (!sid.isEmpty()) addSource({{"type", "screen"}, {"device", sid}});
    if (!cid.isEmpty()) addSource({{"type", "camera"}, {"device", cid}, {"fit", 1}, {"round", 0.12}});
    if (!cid.isEmpty()) {
        addScene(tr("Nur Webcam"));
        addSource({{"type", "camera"}, {"device", cid}, {"fit", 1}, {"x", 0.0}, {"y", 0.0}, {"w", 1.0}, {"h", 1.0}});
    }
    card(tr("Pause"), tr("Kurze Pause"), tr("Gleich geht es weiter"));
    card(tr("Ende"), tr("Danke fürs Zuschauen!"), tr("Bis zum nächsten Mal"));
    m_selected.clear();
    setCurrentScene(start);
    if (m_studio) takeToProgram();
}

// ------------------------------------------------------------ Aufnahmegeräte

std::shared_ptr<LiveFrameSlot> LiveStudio::testInput(const QString& key) {
    auto& c = m_captures[key];
    if (!c) c = std::make_shared<Capture>();
    c->owner.reset();
    c->test = true;
    pushState();
    return c->slot;
}

void LiveStudio::syncInputs() {
    std::vector<QString> want;
    if (running())
        for (const LiveScene& s : m_scenes)
            for (const LiveSource& x : s.sources)
                if (const QString k = x.inputKey(); !k.isEmpty()) want.push_back(k);
    for (auto it = m_captures.begin(); it != m_captures.end();)
        it = it->second->test || std::find(want.begin(), want.end(), it->first) != want.end() ? std::next(it) : m_captures.erase(it);
    for (const QString& k : want) {
        auto& c = m_captures[k];
        if (c) continue;
        c = std::make_shared<Capture>();
        openInput(k, c);
    }
}

void LiveStudio::openInput(const QString& key, const std::shared_ptr<Capture>& c) {
    const QString type = key.section(QLatin1Char(':'), 0, 0), device = key.section(QLatin1Char(':'), 1);
    const auto fail = [slot = c->slot, this](const QString& text) {
        {
            QMutexLocker lock(&slot->mutex);
            if (slot->error == text) return;
            slot->error = text;
        }
        QMetaObject::invokeMethod(this, &LiveStudio::sourcesChanged, Qt::QueuedConnection);
    };
    c->opened = false;
    c->owner = std::make_unique<QObject>();
    QObject* owner = c->owner.get();
    auto* session = new QMediaCaptureSession(owner);
    auto* sink = new QVideoSink(owner);
    connect(sink, &QVideoSink::videoFrameChanged, owner, [slot = c->slot](const QVideoFrame& f) { slot->push(f); });
    if (type == QLatin1String("screen")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const auto screens = QGuiApplication::screens();
        QScreen* found = nullptr;
        for (QScreen* s : screens)
            if (s->name() == device) found = s;
        if (!found) return fail(tr("Bildschirm nicht angeschlossen"));
        auto* cap = new QScreenCapture(owner);
        cap->setScreen(found);
        connect(cap, &QScreenCapture::errorOccurred, owner, [fail](QScreenCapture::Error, const QString& e) { fail(e); });
        session->setScreenCapture(cap);
        session->setVideoSink(sink);
        cap->start();
        c->opened = true;
#else
        fail(tr("Bildschirmaufnahme braucht Qt 6.5 oder neuer"));
#endif
    } else if (type == QLatin1String("window")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        const auto windows = QWindowCapture::capturableWindows();
        // Titel ändern sich („Dokument – Programm“): sonst nach dem Programm hinter dem letzten Strich suchen
        const QString program = device.section(QStringLiteral(" - "), -1).trimmed();
        int found = -1;
        for (int i = 0; i < windows.size(); ++i)
            if (windows[i].description() == device) found = i;
        for (int i = 0; i < windows.size() && found < 0; ++i)
            if (program.size() > 2 && windows[i].description().endsWith(program)) found = i;
        if (found < 0) return fail(tr("Fenster ist nicht offen"));
        auto* cap = new QWindowCapture(owner);
        cap->setWindow(windows[found]);
        connect(cap, &QWindowCapture::errorOccurred, owner, [fail, c = std::weak_ptr<Capture>(c)](QWindowCapture::Error, const QString& e) {
            if (const auto x = c.lock()) x->opened = false;   // Fenster zu: später wieder suchen
            fail(e);
        });
        session->setWindowCapture(cap);
        session->setVideoSink(sink);
        cap->start();
        c->opened = true;
#else
        fail(tr("Fensteraufnahme braucht Qt 6.6 oder neuer"));
#endif
    } else if (type == QLatin1String("camera")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const QCameraPermission perm;
        const auto status = qApp->checkPermission(perm);
        if (status == Qt::PermissionStatus::Undetermined) {
            qApp->requestPermission(perm, this, [this, key](const QPermission& p) {
                const auto it = m_captures.find(key);
                if (it != m_captures.end() && p.status() == Qt::PermissionStatus::Granted) openInput(key, it->second);
            });
            c->opened = true;   // nicht alle paar Sekunden neu fragen
            return fail(tr("Wartet auf die Erlaubnis für die Kamera"));
        }
        if (status == Qt::PermissionStatus::Denied) return fail(tr("Kein Zugriff auf die Kamera – in den Systemeinstellungen erlauben"));
#endif
        QCameraDevice dev;
        for (const QCameraDevice& x : QMediaDevices::videoInputs())
            if (QString::fromUtf8(x.id()) == device) dev = x;
        if (dev.isNull()) return fail(tr("Kamera nicht angeschlossen"));
        auto* cam = new QCamera(dev, owner);
        QCameraFormat best;
        for (const QCameraFormat& f : dev.videoFormats()) {
            const QSize s = f.resolution(), b = best.resolution();
            if (s.height() > 1080 || f.maxFrameRate() < 24) continue;
            if (best.isNull() || s.width() * s.height() > b.width() * b.height() || (s == b && f.maxFrameRate() > best.maxFrameRate())) best = f;
        }
        if (!best.isNull()) cam->setCameraFormat(best);
        connect(cam, &QCamera::errorOccurred, owner, [fail](QCamera::Error e, const QString& text) {
            if (e != QCamera::NoError) fail(text);
        });
        session->setCamera(cam);
        session->setVideoSink(sink);
        cam->start();
        c->opened = true;
    }
}

// ------------------------------------------------------------ Ton

void LiveStudio::syncAudio() {
    const auto find = [](const QString& id) {
        for (const QAudioDevice& d : QMediaDevices::audioInputs())
            if (QString::fromUtf8(d.id()) == id) return d;
        return QAudioDevice();
    };
    // Mikrofon: „“ = Standard, „-“ = aus
    const QString mic = running() ? (m_micDevice.isEmpty() ? QStringLiteral("*") : m_micDevice) : QStringLiteral("-");
    if (mic != m_micOpen) {
        m_micOpen = mic;
        m_micInput.reset();
        m_mixer.clear(LiveMixer::Mic);
        if (mic != QLatin1String("-")) {
            m_micInput = std::make_unique<LiveAudioInput>(&m_mixer, LiveMixer::Mic);
            QString error;
            if (!m_micInput->begin(mic == QLatin1String("*") ? QMediaDevices::defaultAudioInput() : find(mic), &error)) {
                m_micInput.reset();
                setStatus(tr("Mikrofon: %1").arg(error));
            }
        }
    }
    const QString desk = running() ? (m_deskDevice.isEmpty() ? (DesktopAudio::available() ? QStringLiteral("*") : QStringLiteral("-")) : m_deskDevice) : QStringLiteral("-");
    if (desk != m_deskOpen) {
        m_deskOpen = desk;
        m_deskInput.reset();
        m_desktop.reset();
        m_mixer.clear(LiveMixer::Desktop);
        if (desk == QLatin1String("*")) {
            m_desktop = std::make_unique<DesktopAudio>(&m_mixer);
        } else if (desk != QLatin1String("-")) {
            m_deskInput = std::make_unique<LiveAudioInput>(&m_mixer, LiveMixer::Desktop);
            QString error;
            if (!m_deskInput->begin(find(desk), &error)) {
                m_deskInput.reset();
                setStatus(tr("Computer-Ton: %1").arg(error));
            }
        }
    }
    if (m_dj && running() != m_djTap) {
        m_djTap = running();
        if (m_djTap) m_dj->setLiveTap([m = &m_mixer](const float* d, std::size_t n, int rate) { m->push(LiveMixer::Dj, d, n, rate); });
        else m_dj->setLiveTap({});
    }
}

QVariantList LiveStudio::audio() const {
    QVariantList out;
    for (int i = 0; i < LiveMixer::kChannels; ++i) {
        const auto s = m_mixer.settings(static_cast<LiveMixer::Channel>(i));
        out << QVariantMap{{"name", tr(kChannelNames[i])}, {"db", s.db}, {"mute", s.mute}, {"delay", s.delayMs}, {"gate", s.gate}, {"gateDb", s.gateDb},
                           {"device", i == LiveMixer::Mic ? m_micDevice : i == LiveMixer::Desktop ? m_deskDevice : QString()},
                           {"hasDevice", i == LiveMixer::Mic || i == LiveMixer::Desktop}};
    }
    return out;
}

void LiveStudio::setAudio(int ch, const QVariantMap& v) {
    if (ch < 0 || ch >= LiveMixer::kChannels) return;
    const auto c = static_cast<LiveMixer::Channel>(ch);
    auto s = m_mixer.settings(c);
    if (v.contains(QStringLiteral("db"))) s.db = std::clamp(v.value(QStringLiteral("db")).toDouble(), -60.0, 12.0);
    if (v.contains(QStringLiteral("mute"))) s.mute = v.value(QStringLiteral("mute")).toBool();
    if (v.contains(QStringLiteral("delay"))) s.delayMs = std::clamp(v.value(QStringLiteral("delay")).toDouble(), 0.0, 2000.0);
    if (v.contains(QStringLiteral("gate"))) s.gate = v.value(QStringLiteral("gate")).toBool();
    if (v.contains(QStringLiteral("gateDb"))) s.gateDb = std::clamp(v.value(QStringLiteral("gateDb")).toDouble(), -80.0, -10.0);
    m_mixer.set(c, s);
    if (v.contains(QStringLiteral("device"))) {
        (ch == LiveMixer::Mic ? m_micDevice : m_deskDevice) = v.value(QStringLiteral("device")).toString();
        syncAudio();
    }
    emit audioChanged();
    m_saveTimer.start();
}

QVariantList LiveStudio::audioInputs() const {
    QVariantList out;
    for (const QAudioDevice& d : QMediaDevices::audioInputs()) out << QVariantMap{{"id", QString::fromUtf8(d.id())}, {"name", d.description()}};
    return out;
}

// ------------------------------------------------------------ Ziele

QVariantList LiveStudio::platforms() const {
    QVariantList out;
    for (const Platform& p : kPlatforms)
        out << QVariantMap{{"id", p.id}, {"name", tr(p.name)}, {"server", p.server}, {"help", tr(p.help)}};
    return out;
}

QVariantList LiveStudio::targets() const {
    std::vector<LiveOutputState> states;
    if (m_encoder) states = m_encoder->states();
    QVariantList out;
    for (const Target& t : m_targets) {
        QVariantMap m{{"platform", t.platform}, {"name", t.name}, {"server", t.server}, {"enabled", t.enabled}, {"remember", t.remember},
                      {"hasKey", !t.key.isEmpty()}, {"ready", !t.server.isEmpty() && (!t.key.isEmpty() || t.platform == QLatin1String("custom"))}, {"phase", "off"}, {"error", t.error}, {"kbps", 0}};
        for (const LiveOutputState& s : states) {
            if (s.id != t.outputId || t.outputId == 0) continue;
            static const char* const names[] = {"connecting", "live", "reconnecting", "failed", "off"};
            m[QStringLiteral("phase")] = names[static_cast<int>(s.phase)];
            m[QStringLiteral("error")] = qstr(s.error);
            m[QStringLiteral("kbps")] = qRound(s.kbps);
            m[QStringLiteral("dropped")] = s.droppedFrames;
        }
        out << m;
    }
    return out;
}

void LiveStudio::setTarget(int i, const QVariantMap& v) {
    if (i >= static_cast<int>(m_targets.size())) return;
    if (i < 0) {
        m_targets.emplace_back();
        i = static_cast<int>(m_targets.size()) - 1;
    }
    Target& t = m_targets[static_cast<std::size_t>(i)];
    if (v.contains(QStringLiteral("platform"))) t.platform = v.value(QStringLiteral("platform")).toString();
    if (v.contains(QStringLiteral("name"))) t.name = v.value(QStringLiteral("name")).toString().trimmed();
    if (v.contains(QStringLiteral("server"))) t.server = v.value(QStringLiteral("server")).toString().trimmed();
    if (v.contains(QStringLiteral("key")) && !v.value(QStringLiteral("key")).toString().trimmed().isEmpty()) t.key = v.value(QStringLiteral("key")).toString().trimmed();
    if (v.contains(QStringLiteral("remember"))) t.remember = v.value(QStringLiteral("remember")).toBool();
    if (v.contains(QStringLiteral("enabled"))) t.enabled = v.value(QStringLiteral("enabled")).toBool();
    if (t.name.isEmpty()) t.name = tr(platformOf(t.platform).name);
    if (t.server.isEmpty()) t.server = QLatin1String(platformOf(t.platform).server);
    t.error.clear();
    emit targetsChanged();
    m_saveTimer.start();
}

void LiveStudio::removeTarget(int i) {
    if (i < 0 || i >= static_cast<int>(m_targets.size()) || m_streaming) return;
    m_targets.erase(m_targets.begin() + i);
    emit targetsChanged();
    m_saveTimer.start();
}

// ------------------------------------------------------------ Ausgabe

QString LiveStudio::folder() const {
    const QString f = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/LoggX Aufnahmen");
    return QDir().mkpath(f) ? f : QString();
}

bool LiveStudio::ensureEncoder() {
    if (m_encoder) return true;
    loggx::LiveSettings s;
    s.width = m_settings.value(QStringLiteral("width")).toInt();
    s.height = m_settings.value(QStringLiteral("height")).toInt();
    s.fps = m_settings.value(QStringLiteral("fps")).toInt();
    s.videoBitrate = static_cast<std::int64_t>(m_settings.value(QStringLiteral("videoKbps")).toInt()) * 1000;
    s.audioBitrate = m_settings.value(QStringLiteral("audioKbps")).toInt() * 1000;
#ifdef _WIN32
    const char* software = "h264_mf";
#else
    const char* software = "libx264";
#endif
    if (m_settings.value(QStringLiteral("software")).toBool()) s.encoder = software;
    auto e = std::make_shared<LiveEncoder>();
    std::string error;
    if (!e->open(s, &error)) {
        setStatus(tr("Encoder startet nicht: %1").arg(qstr(error)));
        return false;
    }
    m_encoder = e;
    m_engine.resetStats();
    pushState();
    if (!m_engine.isRunning()) m_engine.start(QThread::HighPriority);
    syncInputs();
    syncAudio();
    pushState();
    m_tick.start();
    m_engine.setEncoder(e);
    return true;
}

// Encoder schließen, wenn ihn niemand mehr braucht (im Hintergrund: Netz und Datei dürfen dauern)
void LiveStudio::releaseEncoder() {
    if (!m_encoder || m_streaming || m_recordId > 0 || m_replay) return;
    m_engine.setEncoder(nullptr);
    std::shared_ptr<LiveEncoder> e = std::move(m_encoder);
    m_encoder.reset();
    ++m_closing;
    QThread* t = QThread::create([e] { e->close(); });
    connect(t, &QThread::finished, this, [this, t] {
        t->wait();
        t->deleteLater();
        --m_closing;
        emit outputChanged();
    });
    m_threads << t;
    t->start();
    if (!m_active) setActive(false);   // Geräte freigeben
}

bool LiveStudio::startStreaming() {
    if (m_streaming) return false;
    int ready = 0;
    for (Target& t : m_targets) {
        t.outputId = 0;
        t.error.clear();
        if (!t.enabled) continue;
        const bool scheme = t.server.startsWith(QLatin1String("rtmp://")) || t.server.startsWith(QLatin1String("rtmps://")) || t.server.startsWith(QLatin1String("file:"));
        if (!scheme) t.error = tr("Server-Adresse fehlt oder beginnt nicht mit rtmp:// oder rtmps://");
        else if (t.key.isEmpty() && t.platform != QLatin1String("custom")) t.error = tr("Stream-Schlüssel fehlt");
        else if (t.server.startsWith(QLatin1String("rtmps:")) && !loggx::liveProtocolAvailable("rtmps")) t.error = tr("Diese Version kann kein RTMPS – bitte die rtmp://-Adresse nehmen");
        else ++ready;
    }
    emit targetsChanged();
    if (ready == 0) {
        setStatus(m_targets.empty() ? tr("Zuerst ein Ziel anlegen (Twitch, YouTube …)") : tr("Kein Ziel ist bereit – Schlüssel und Server prüfen"));
        return false;
    }
    if (!ensureEncoder()) return false;
    for (Target& t : m_targets) {
        if (!t.enabled || !t.error.isEmpty()) continue;
        QString url = t.server;
        if (!t.key.isEmpty()) url += (url.endsWith(QLatin1Char('/')) ? QString() : QStringLiteral("/")) + t.key;
        if (url.startsWith(QLatin1String("file:"))) url = QUrl(url).toLocalFile();   // Test
        t.outputId = m_encoder->addOutput(url.toStdString(), "flv");
    }
    m_streaming = true;
    m_liveSince = m_engine.clock();
    pushState();
    if (m_settings.value(QStringLiteral("recordWithStream")).toBool() && !recording()) startRecording();
    emit outputChanged();
    emit targetsChanged();
    setStatus(ready == 1 ? tr("Verbinde …") : tr("Verbinde mit %1 Zielen …").arg(ready));
    return true;
}

void LiveStudio::stopStreaming() {
    if (!m_streaming) return;
    m_streaming = false;
    m_liveSince = -1;
    std::vector<int> ids;
    for (Target& t : m_targets) {
        if (t.outputId) ids.push_back(t.outputId);
        t.outputId = 0;
    }
    if (m_recordId > 0 || m_replay) {
        ++m_closing;
        QThread* th = QThread::create([e = m_encoder, ids] {
            for (int id : ids) e->removeOutput(id);
        });
        connect(th, &QThread::finished, this, [this, th] {
            th->wait();
            th->deleteLater();
            --m_closing;
            releaseEncoder();
            emit outputChanged();
        });
        m_threads << th;
        th->start();
    }
    releaseEncoder();
    pushState();
    emit outputChanged();
    emit targetsChanged();
    setStatus(tr("Stream beendet"));
}

bool LiveStudio::startRecording() {
    if (recording()) return false;
    const QString dir = folder();
    if (dir.isEmpty()) {
        setStatus(tr("Ordner für Aufnahmen kann nicht angelegt werden"));
        return false;
    }
    if (!ensureEncoder()) return false;
    m_recordPath = dir + QStringLiteral("/Live ") + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")) + QStringLiteral(".mkv");
    m_recordId = m_encoder->addOutput(m_recordPath.toStdString());
    m_recordSince = m_engine.clock();
    emit outputChanged();
    setStatus(tr("Aufnahme läuft"));
    return true;
}

void LiveStudio::stopRecording() {
    if (!recording()) return;
    const int id = m_recordId;
    m_recordId = 0;
    m_recordSince = -1;
    const QString path = m_recordPath;
    ++m_closing;
    QThread* th = QThread::create([e = m_encoder, id] { e->removeOutput(id); });
    connect(th, &QThread::finished, this, [this, th, path] {
        th->wait();
        th->deleteLater();
        --m_closing;
        if (QFileInfo(path).size() > 0) {
            m_lastFile = QUrl::fromLocalFile(path);
            setStatus(tr("Aufnahme gespeichert: %1").arg(QDir::toNativeSeparators(path)));
        }
        releaseEncoder();
        emit outputChanged();
    });
    m_threads << th;
    th->start();
    emit outputChanged();
}

void LiveStudio::setReplay(bool on) {
    if (on == m_replay) return;
    if (on && !ensureEncoder()) return;
    m_replay = on;
    if (m_encoder) m_encoder->setReplaySeconds(on ? m_settings.value(QStringLiteral("replaySeconds")).toDouble() : 0);
    if (!on) releaseEncoder();
    emit outputChanged();
}

QString LiveStudio::saveReplay() {
    if (!m_replay || !m_encoder) {
        setStatus(tr("Der Replay-Puffer ist aus"));
        return {};
    }
    const QString path = folder() + QStringLiteral("/Replay ") + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")) + QStringLiteral(".mp4");
    std::string error;
    if (!m_encoder->saveReplay(path.toStdString(), &error)) {
        setStatus(tr("Replay: %1").arg(qstr(error)));
        return {};
    }
    m_lastFile = QUrl::fromLocalFile(path);
    emit outputChanged();
    setStatus(tr("Replay gespeichert: %1").arg(QDir::toNativeSeparators(path)));
    return path;
}

// ------------------------------------------------------------ Laufzeit

void LiveStudio::setActive(bool on) {
    const bool changedActive = on != m_active;
    m_active = on;
    if (running()) {
        syncInputs();
        syncAudio();
        pushState();
        if (!m_engine.isRunning()) m_engine.start(QThread::HighPriority);
        m_tick.start();
        if (!m_hotkeys && m_settings.value(QStringLiteral("globalKeys")).toBool()) m_hotkeys = std::make_unique<Hotkeys>(this);
        const QString chat = m_settings.value(QStringLiteral("chatChannel")).toString();
        if (!chat.isEmpty()) m_chat.join(chat);
    } else {   // niemand schaut zu, nichts läuft: Kamera und Mikrofon aus
        m_tick.stop();
        m_engine.finish();
        m_hotkeys.reset();
        syncInputs();
        syncAudio();
        m_chat.join({});
        pushState();
    }
    if (changedActive) emit activeChanged();
}

void LiveStudio::joinChat(const QString& channel) {
    m_settings[QStringLiteral("chatChannel")] = LiveChat::cleanChannel(channel);
    if (running()) m_chat.join(channel);
    emit settingsChanged();
    m_saveTimer.start();
}

QVariantList LiveStudio::chat() const {
    QVariantList out;
    for (const LiveChatLine& l : m_chat.lines()) out << QVariantMap{{"name", l.name}, {"text", l.text}, {"color", l.color.name()}};
    return out;
}

void LiveStudio::onTick() {
    static int count = 0;
    ++count;
    m_levels.clear();
    for (int i = 0; i <= LiveMixer::kChannels; ++i) m_levels << m_mixer.takePeak(i);
    if (count % 10 == 0) {
        // Fenster oder Gerät war nicht da: ab und zu noch einmal suchen
        if (count % 30 == 0)
            for (const auto& [key, c] : m_captures)
                if (!c->opened && !c->test) openInput(key, c);
        const double now = m_engine.clock();
        double kbps = 0;
        int dropped = 0, reconnects = 0;
        if (m_encoder) {
            for (const LiveOutputState& s : m_encoder->states()) {
                if (s.id == m_recordId) {
                    if (s.phase == LiveOutputState::Phase::Failed) {
                        setStatus(tr("Aufnahme abgebrochen: %1").arg(qstr(s.error)));
                        QTimer::singleShot(0, this, &LiveStudio::stopRecording);
                    }
                    continue;
                }
                kbps += s.kbps;
                dropped += s.droppedFrames;
                reconnects += s.reconnects;
            }
        }
        m_stats = {{"fps", m_engine.fps()}, {"renderMs", m_engine.renderMs()}, {"lagged", m_engine.lagged()}, {"skipped", m_engine.skipped()},
                   {"kbps", qRound(kbps)}, {"dropped", dropped}, {"reconnects", reconnects},
                   {"live", m_liveSince >= 0 ? now - m_liveSince : 0.0}, {"record", m_recordSince >= 0 ? now - m_recordSince : 0.0},
                   {"encoder", m_encoder ? qstr(m_encoder->encoderName()) : QString()}, {"replay", m_encoder ? m_encoder->replayBuffered() : 0.0},
                   {"freeGb", m_recordId > 0 ? static_cast<double>(QStorageInfo(QFileInfo(m_recordPath).absolutePath()).bytesAvailable()) / 1e9 : 0.0}};
        if (m_streaming) {
            emit targetsChanged();
            if (m_status.startsWith(tr("Verbinde")))
                for (const LiveOutputState& s : m_encoder->states())
                    if (s.id != m_recordId && s.phase == LiveOutputState::Phase::Live) {
                        setStatus(tr("Du bist live!"));
                        break;
                    }
        }
        pushState();   // Liedtitel
    }
    emit tick();
}
