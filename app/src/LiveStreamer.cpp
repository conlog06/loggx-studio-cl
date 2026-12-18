#include "LiveStreamer.h"

#include <QFont>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

#include "loggx/media/Media.h"

LiveStreamer::LiveStreamer(const Settings& settings, QObject* parent) : QThread(parent), m_s(settings) {}

LiveStreamer::~LiveStreamer() {
    m_stop = true;
    wait();
}

void LiveStreamer::push(const float* data, std::size_t frames) {
    QMutexLocker lock(&m_mutex);
    // Höchstens 10 s puffern (Encoder hängt): ältestes verwerfen
    const std::size_t cap = static_cast<std::size_t>(m_s.sampleRate) * 10 * 2;
    m_audio.insert(m_audio.end(), data, data + frames * 2);
    if (m_audio.size() > cap) m_audio.erase(m_audio.begin(), m_audio.begin() + static_cast<std::ptrdiff_t>(m_audio.size() - cap));
}

void LiveStreamer::setOverlay(const QString& now, const QString& artist, double bpm, double level, const QStringList& history) {
    QMutexLocker lock(&m_mutex);
    m_now = now;
    m_artist = artist;
    m_bpm = bpm;
    m_level = level;
    m_history = history;
}

QImage LiveStreamer::renderFrame(int w, int h, const QString& title, const QString& now, const QString& artist, double bpm, double level,
                                 const QStringList& history, double t, const QImage& background) {
    QImage img(w, h, QImage::Format_RGBA8888);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const bool video = !background.isNull();
    if (video) {
        // Musikvideo, darüber dunkle Verläufe oben/unten für die Schrift
        p.drawImage(img.rect(), background);
        QLinearGradient top(0, 0, 0, h * 0.35), bottom(0, h * 0.45, 0, h);
        top.setColorAt(0, QColor(0, 0, 0, 170));
        top.setColorAt(1, QColor(0, 0, 0, 0));
        bottom.setColorAt(0, QColor(0, 0, 0, 0));
        bottom.setColorAt(1, QColor(0, 0, 0, 200));
        p.fillRect(QRectF(0, 0, w, h * 0.35), top);
        p.fillRect(QRectF(0, h * 0.45, w, h * 0.55), bottom);
    } else {
        // langsam wandernder Verlauf
        QLinearGradient g(0, 0, w, h);
        const double a = 0.5 + 0.5 * std::sin(t * 0.15);
        g.setColorAt(0, QColor::fromHsvF(std::fmod(0.62 + 0.05 * a, 1.0), 0.65, 0.22));
        g.setColorAt(1, QColor::fromHsvF(std::fmod(0.78 + 0.05 * a, 1.0), 0.70, 0.10));
        p.fillRect(img.rect(), g);
    }
    const double s = h / 720.0;
    // Mit Video: Titel unten statt in der Mitte, keine Balken
    const double dy = video ? 230 * s : 0;
    auto font = [&](double px, bool bold) {
        QFont f;
        f.setPixelSize(std::max(8, static_cast<int>(px * s)));
        f.setBold(bold);
        return f;
    };
    // LIVE-Kennung + Titel
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 59, 92));
    p.drawRoundedRect(QRectF(40 * s, 36 * s, 92 * s, 40 * s), 8 * s, 8 * s);
    p.setPen(Qt::white);
    p.setFont(font(24, true));
    p.drawText(QRectF(40 * s, 36 * s, 92 * s, 40 * s), Qt::AlignCenter, QStringLiteral("LIVE"));
    p.setFont(font(26, false));
    p.setPen(QColor(232, 235, 241));
    p.drawText(QRectF(150 * s, 36 * s, w - 190 * s, 40 * s), Qt::AlignVCenter | Qt::AlignLeft, title);
    // Jetzt läuft
    p.setPen(QColor(154, 162, 177));
    p.setFont(font(22, false));
    p.drawText(QRectF(60 * s, 230 * s + dy, w - 120 * s, 32 * s), Qt::AlignLeft, QStringLiteral("JETZT LÄUFT"));
    p.setPen(Qt::white);
    p.setFont(font(58, true));
    const QString shownTitle = now.isEmpty() ? QStringLiteral("–") : now;
    p.drawText(QRectF(60 * s, 266 * s + dy, w - 120 * s, 80 * s), Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(p.font()).elidedText(shownTitle, Qt::ElideRight, static_cast<int>(w - 120 * s)));
    p.setPen(QColor(200, 205, 215));
    p.setFont(font(34, false));
    p.drawText(QRectF(60 * s, 348 * s + dy, w - 120 * s, 50 * s), Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(p.font()).elidedText(artist, Qt::ElideRight, static_cast<int>(w - 120 * s)));
    if (bpm > 0) {
        p.setPen(QColor(91, 140, 255));
        p.setFont(font(26, true));
        p.drawText(QRectF(60 * s, 404 * s + dy, 300 * s, 40 * s), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("%1 BPM").arg(bpm, 0, 'f', 1));
    }
    // Pegel als Balken unten (mit Bewegung)
    const int bars = video ? 0 : 48;
    const double bw = (w - 120 * s) / bars;
    for (int i = 0; i < bars; ++i) {
        const double v = std::clamp(level * (0.55 + 0.45 * std::sin(i * 0.7 + t * 6.0 + std::sin(i * 1.3) * 2.0)), 0.02, 1.0);
        const double bh = v * 120 * s;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor::fromHsvF(std::fmod(0.6 + i * 0.004, 1.0), 0.6, 0.95, 0.85));
        p.drawRoundedRect(QRectF(60 * s + i * bw, h - 60 * s - bh, bw * 0.7, bh), 3 * s, 3 * s);
    }
    // Zuvor (Tracklist)
    if (!history.isEmpty()) {
        p.setPen(QColor(154, 162, 177));
        p.setFont(font(20, false));
        p.drawText(QRectF(w - 520 * s, 120 * s, 460 * s, 28 * s), Qt::AlignRight, QStringLiteral("ZUVOR"));
        p.setFont(font(20, false));
        for (int i = 0; i < std::min<int>(4, static_cast<int>(history.size())); ++i) {
            p.setPen(QColor(200, 205, 215, 230 - i * 40));
            p.drawText(QRectF(w - 520 * s, (152 + i * 30) * s, 460 * s, 28 * s), Qt::AlignRight,
                       QFontMetrics(p.font()).elidedText(history[i], Qt::ElideLeft, static_cast<int>(460 * s)));
        }
    }
    p.end();
    return img;
}

void LiveStreamer::run() {
    loggx::ExportSettings es;
    es.path = m_s.url.toStdString();
    es.width = m_s.width;
    es.height = m_s.height;
    es.fpsNum = m_s.fps;
    es.sampleRate = m_s.sampleRate;
    es.videoBitrate = static_cast<std::int64_t>(m_s.videoKbps) * 1000;
    es.audioBitrate = m_s.audioKbps * 1000;
    es.gop = m_s.fps * 2;   // Plattformen wollen Schlüsselbilder alle 2 s
    es.realtime = true;
    es.codec = loggx::ExportSettings::Codec::H264;
    if (m_s.url.contains(QStringLiteral("://")) && !m_s.url.startsWith(QStringLiteral("file:"))) es.container = "flv";
    loggx::Exporter e;
    std::string error;
    if (!e.open(es, &error)) {
        emit failed(QString::fromStdString(error));
        return;
    }
    const std::size_t perFrame = static_cast<std::size_t>(m_s.sampleRate / m_s.fps);
    std::vector<float> chunk(perFrame * 2);
    QImage frame;
    std::int64_t frames = 0;
    while (!m_stop) {
        QString now, artist;
        QStringList history;
        double bpm = 0, level = 0;
        bool have = false;
        {
            QMutexLocker lock(&m_mutex);
            if (m_audio.size() >= perFrame * 2) {
                std::copy(m_audio.begin(), m_audio.begin() + static_cast<std::ptrdiff_t>(perFrame * 2), chunk.begin());
                m_audio.erase(m_audio.begin(), m_audio.begin() + static_cast<std::ptrdiff_t>(perFrame * 2));
                have = true;
            }
            m_backlog = static_cast<double>(m_audio.size() / 2) / m_s.sampleRate;
            now = m_now;
            artist = m_artist;
            history = m_history;
            bpm = m_bpm;
            level = m_level;
        }
        if (!have) {
            msleep(5);
            continue;
        }
        const double t = static_cast<double>(frames) / m_s.fps;
        // Hinkt der Encoder hinterher (> 1 s), das letzte Bild wiederverwenden
        if (frame.isNull() || m_backlog < 1.0) {
            const QImage bg = m_background ? m_background(m_s.width, m_s.height) : QImage();
            frame = renderFrame(m_s.width, m_s.height, m_s.title, now, artist, bpm, level, history, t, bg);
        }
        if (!e.writeAudio(chunk.data(), perFrame) || !e.writeVideoFrame(frame.constBits())) {
            emit failed(tr("Verbindung abgebrochen"));
            return;
        }
        ++frames;
        m_seconds = t;
    }
    e.finish(&error);
}
