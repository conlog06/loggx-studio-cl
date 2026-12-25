// AppController: Bildschirm-, Webcam- und Mikrofon-Aufnahme auf die Timeline
#include <QCamera>
#include <QCameraDevice>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>
#include <QVideoSink>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#include <QScreenCapture>
#endif

#include "AppController.h"
#include "MicRecorder.h"
#include "VideoRecorder.h"

using namespace loggx;

namespace {
QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }
}  // namespace

struct CaptureSession {
    QElapsedTimer clock;
    QObject owner;   // hält Sitzungen, Senken, Kamera
    std::unique_ptr<VideoRecorder> screen, camera;
    std::unique_ptr<MicRecorder> mic;
    double micStart = 0;
    TimeUs at = 0;
};

bool AppController::screenCaptureAvailable() const {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return true;
#else
    return false;
#endif
}

QStringList AppController::captureScreens() const {
    QStringList out;
    for (const QScreen* s : QGuiApplication::screens())
        out << QStringLiteral("%1 (%2×%3)").arg(s->name()).arg(qRound(s->size().width() * s->devicePixelRatio())).arg(qRound(s->size().height() * s->devicePixelRatio()));
    return out;
}

QStringList AppController::captureCameras() const {
    QStringList out;
    for (const QCameraDevice& c : QMediaDevices::videoInputs()) out << c.description();
    return out;
}

bool AppController::startCapture(int screen, int camera, bool microphone, int fps) {
    if (m_capture || m_mic || m_recording) return false;
    if (screen < 0 && camera < 0 && !microphone) {
        setStatus(tr("Nichts zum Aufnehmen gewählt"));
        return false;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (camera >= 0) {   // Mac fragt nach Erlaubnis; danach geht es von allein weiter
        const QCameraPermission perm;
        const auto status = qApp->checkPermission(perm);
        if (status == Qt::PermissionStatus::Undetermined) {
            qApp->requestPermission(perm, this, [this, screen, camera, microphone, fps](const QPermission& p) {
                if (p.status() == Qt::PermissionStatus::Granted) startCapture(screen, camera, microphone, fps);
                else setStatus(tr("Kein Zugriff auf die Kamera"));
            });
            return true;
        }
        if (status == Qt::PermissionStatus::Denied) {
            setStatus(tr("Kein Zugriff auf die Kamera – in den Systemeinstellungen erlauben"));
            return false;
        }
    }
#endif
    const QString folder = m_filePath.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/LoggX Aufnahmen")
                                                : QFileInfo(m_filePath).absolutePath() + QLatin1Char('/') + projectName() + tr(" – Aufnahmen");
    if (!QDir().mkpath(folder)) {
        setStatus(tr("Ordner für Aufnahmen kann nicht angelegt werden"));
        return false;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss"));
    fps = std::clamp(fps, 10, 60);
    pause();
    auto cap = std::make_shared<CaptureSession>();
    cap->at = m_position;
    cap->clock.start();
    const auto fail = [this](const QString& what) {
        // Fehler einer Quelle beendet die ganze Aufnahme (sonst fehlt am Ende still etwas)
        QTimer::singleShot(0, this, [this, what] {
            if (!m_capture) return;
            stopCapture();
            setStatus(tr("Aufnahme beendet: %1").arg(what));
        });
    };
    if (microphone) {
        const QList<QAudioDevice> inputs = QMediaDevices::audioInputs();
        const QAudioDevice device = m_audioInput >= 0 && m_audioInput < inputs.size() ? inputs[m_audioInput] : QMediaDevices::defaultAudioInput();
        cap->mic = std::make_unique<MicRecorder>();
        QString error = tr("kein Mikrofon gefunden");
        if (device.isNull() || !cap->mic->start(device, folder + QLatin1Char('/') + tr("Mikrofon %1.wav").arg(stamp), &error)) {
            setStatus(tr("Aufnahme nicht möglich: %1").arg(error));
            return false;
        }
        cap->micStart = cap->clock.elapsed() / 1000.0 - cap->mic->bufferSeconds();
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (screen >= 0) {
        const auto screens = QGuiApplication::screens();
        auto* session = new QMediaCaptureSession(&cap->owner);
        auto* sink = new QVideoSink(&cap->owner);
        auto* source = new QScreenCapture(&cap->owner);
        source->setScreen(screens[std::min<qsizetype>(screen, screens.size() - 1)]);
        session->setScreenCapture(source);
        session->setVideoSink(sink);
        cap->screen = std::make_unique<VideoRecorder>(folder + QLatin1Char('/') + tr("Bildschirm %1.mkv").arg(stamp), fps, cap->clock);
        connect(sink, &QVideoSink::videoFrameChanged, cap->screen.get(), [r = cap->screen.get()](const QVideoFrame& f) { r->push(f); });
        connect(source, &QScreenCapture::errorOccurred, this, [fail](QScreenCapture::Error, const QString& e) { fail(e); });
        cap->screen->start();
        source->start();
    }
#else
    if (screen >= 0) {
        setStatus(tr("Bildschirmaufnahme braucht Qt 6.5 oder neuer"));
        return false;
    }
#endif
    if (camera >= 0) {
        const auto cameras = QMediaDevices::videoInputs();
        if (camera >= cameras.size()) {
            setStatus(tr("Kamera nicht gefunden"));
            return false;
        }
        auto* session = new QMediaCaptureSession(&cap->owner);
        auto* sink = new QVideoSink(&cap->owner);
        auto* source = new QCamera(cameras[camera], &cap->owner);
        // beste Auflösung bis 1080p mit genug Bildern
        QCameraFormat best;
        for (const QCameraFormat& f : cameras[camera].videoFormats()) {
            const QSize s = f.resolution(), b = best.resolution();
            if (s.height() > 1080 || f.maxFrameRate() < 24) continue;
            if (best.isNull() || s.width() * s.height() > b.width() * b.height() || (s == b && f.maxFrameRate() > best.maxFrameRate())) best = f;
        }
        if (!best.isNull()) source->setCameraFormat(best);
        session->setCamera(source);
        session->setVideoSink(sink);
        cap->camera = std::make_unique<VideoRecorder>(folder + QLatin1Char('/') + tr("Webcam %1.mkv").arg(stamp), std::min(fps, 30), cap->clock);
        connect(sink, &QVideoSink::videoFrameChanged, cap->camera.get(), [r = cap->camera.get()](const QVideoFrame& f) { r->push(f); });
        connect(source, &QCamera::errorOccurred, this, [fail](QCamera::Error e, const QString& text) { if (e != QCamera::NoError) fail(text); });
        cap->camera->start();
        source->start();
    }
    m_capture = std::move(cap);
    auto* tick = new QTimer(&m_capture->owner);
    connect(tick, &QTimer::timeout, this, &AppController::captureChanged);
    tick->start(250);
    emit captureChanged();
    setStatus(tr("Aufnahme läuft …"));
    return true;
}

double AppController::captureSeconds() const { return m_capture ? m_capture->clock.elapsed() / 1000.0 : 0.0; }

void AppController::stopCapture() {
    if (!m_capture) return;
    const auto cap = std::move(m_capture);
    m_capture.reset();
    std::vector<CapturedFile> files;
    QStringList errors;
    if (cap->mic) {
        const double s = cap->mic->seconds();
        const QString path = cap->mic->stop();
        if (s > 0.1) files.push_back({path, cap->micStart, 2});
    }
    for (int k = 0; k < 2; ++k) {
        VideoRecorder* r = k == 0 ? cap->screen.get() : cap->camera.get();
        if (!r) continue;
        r->finish();
        if (!r->error().isEmpty()) errors << r->error();
        if (r->startSeconds() >= 0) files.push_back({r->path(), r->startSeconds(), k});
        else errors << (k == 0 ? tr("vom Bildschirm kam kein Bild (Erlaubnis in den Systemeinstellungen?)") : tr("von der Kamera kam kein Bild"));
    }
    emit captureChanged();
    const int n = placeCaptured(files, cap->at);
    if (n > 0 && errors.isEmpty()) setStatus(tr("Aufnahme eingefügt (%1 Spur(en))").arg(n));
    else setStatus(tr("Aufnahme: %1 Spur(en) eingefügt – %2").arg(n).arg(errors.join(QStringLiteral(", "))));
}

// kind 0 Bildschirm (Vollbild), 1 Webcam (klein unten rechts, wenn es auch einen Bildschirm gibt), 2 Mikrofon
int AppController::placeCaptured(const std::vector<CapturedFile>& files, TimeUs at) {
    if (files.empty()) return 0;
    double first = 1e9;
    bool hasScreen = false;
    for (const CapturedFile& f : files) first = std::min(first, f.start), hasScreen = hasScreen || f.kind == 0;
    int placed = 0;
    std::string select;
    apply([&](Project& p) {
        for (const CapturedFile& f : files) {
            MediaAsset a;
            if (!probeMedia(str(f.path), a)) continue;
            const TimeUs start = at + static_cast<TimeUs>((f.start - first) * kSecond);
            const TrackKind kind = f.kind == 2 ? TrackKind::Audio : TrackKind::Video;
            const std::string assetId = p.addAsset(a);
            const TimeUs length = p.findAsset(assetId)->duration;
            // Bildschirm und Ton auf die erste freie Spur (Video: von unten), Webcam immer darüber
            std::string track;
            if (f.kind != 1 || !hasScreen) {
                if (kind == TrackKind::Video) {
                    for (auto t = p.tracks.rbegin(); t != p.tracks.rend() && track.empty(); ++t)
                        if (t->kind == kind && p.rangeFree(*t, start, length)) track = t->id;
                } else {
                    for (const Track& t : p.tracks)
                        if (track.empty() && t.kind == kind && p.rangeFree(t, start, length)) track = t.id;
                }
            }
            if (track.empty()) track = p.addTrack(kind, str(f.kind == 0 ? tr("Bildschirm") : f.kind == 1 ? tr("Webcam") : tr("Aufnahme")));
            const std::string id = p.addClip(track, assetId, start);
            Clip* c = p.findClip(id);
            if (!c) continue;
            if (f.kind == 1 && hasScreen) {   // Bild im Bild
                c->scale = 0.28;
                c->x = 0.34;
                c->y = 0.34;
            }
            if (select.empty() || f.kind == 0) select = id;
            ++placed;
        }
        return placed > 0;
    });
    if (!select.empty()) setSelectedClipId(qstr(select));
    return placed;
}
