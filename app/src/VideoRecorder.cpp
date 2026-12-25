#include "VideoRecorder.h"

#include <QPainter>
#include <algorithm>

#include "loggx/media/Media.h"

VideoRecorder::VideoRecorder(QString path, int fps, const QElapsedTimer& clock, QObject* parent)
    : QThread(parent), m_path(std::move(path)), m_fps(fps), m_clock(clock) {}

VideoRecorder::~VideoRecorder() { finish(); }

void VideoRecorder::push(const QVideoFrame& frame) {
    if (!frame.isValid()) return;
    QMutexLocker lock(&m_mutex);
    m_frame = frame;
    m_image = {};
    m_fresh = true;
}

void VideoRecorder::push(const QImage& image) {
    if (image.isNull()) return;
    QMutexLocker lock(&m_mutex);
    m_image = image;
    m_frame = {};
    m_fresh = true;
}

void VideoRecorder::finish() {
    m_stop = true;
    wait();
}

void VideoRecorder::run() {
    loggx::Exporter out;
    QImage canvas;        // fertiges Bild in Dateigröße
    std::int64_t written = 0;
    qint64 t0 = 0;
    bool open = false;
    while (!m_stop) {
        // auf den nächsten Takt warten (Bild n gehört zu t0 + n/fps)
        if (open) {
            const qint64 due = t0 + written * 1000 / m_fps, now = m_clock.elapsed();
            if (now < due) {
                msleep(static_cast<unsigned long>(std::min<qint64>(due - now, 20)));
                continue;
            }
        }
        QVideoFrame frame;
        QImage image;
        bool fresh = false;
        {
            QMutexLocker lock(&m_mutex);
            if (m_fresh) {
                frame = m_frame;
                image = m_image;
                m_fresh = false;
                fresh = true;
            }
        }
        if (fresh) {
            if (image.isNull()) image = frame.toImage();
            if (!image.isNull()) {
                if (!open) {
                    // höchstens 1440 Zeilen, gerade Maße
                    const double k = std::min(1.0, 1440.0 / std::min(image.width(), image.height()));
                    loggx::ExportSettings s;
                    s.path = m_path.toStdString();
                    s.width = std::max(16, static_cast<int>(image.width() * k)) & ~1;
                    s.height = std::max(16, static_cast<int>(image.height() * k)) & ~1;
                    s.fpsNum = m_fps;
                    s.audio = false;
                    s.quality = 2;
                    s.realtime = true;
                    s.gop = m_fps;
                    std::string error;
                    if (!out.open(s, &error)) {
                        m_error = QString::fromStdString(error);
                        return;
                    }
                    canvas = QImage(s.width, s.height, QImage::Format_RGBA8888);
                    t0 = m_clock.elapsed();
                    m_start = static_cast<double>(t0) / 1000.0;
                    open = true;
                }
                if (image.size() == canvas.size() || (image.width() - canvas.width() <= 1 && image.height() - canvas.height() <= 1 && image.width() >= canvas.width() && image.height() >= canvas.height())) {
                    canvas = image.copy(0, 0, canvas.width(), canvas.height()).convertToFormat(QImage::Format_RGBA8888);
                } else {
                    canvas.fill(Qt::black);
                    QPainter p(&canvas);
                    p.setRenderHint(QPainter::SmoothPixmapTransform);
                    const QSizeF sz = QSizeF(image.size()).scaled(canvas.size(), Qt::KeepAspectRatio);
                    p.drawImage(QRectF((canvas.width() - sz.width()) / 2, (canvas.height() - sz.height()) / 2, sz.width(), sz.height()), image);
                }
            }
        }
        if (!open) {
            msleep(5);
            continue;
        }
        // alle fälligen Takte schreiben (hinterher: Bild wiederholen, damit die Zeit stimmt)
        const std::int64_t want = (m_clock.elapsed() - t0) * m_fps / 1000 + 1;
        bool first = true;
        for (; written < want; ++written) {
            if (!out.writeVideoFrame(canvas.constBits())) {
                m_error = tr("Fehler beim Schreiben (Speicher voll?)");
                out.finish();
                return;
            }
            if (!first) ++m_dropped;
            first = false;
        }
        m_seconds = static_cast<double>(written) / m_fps;
    }
    if (open) {
        std::string error;
        if (!out.finish(&error)) m_error = QString::fromStdString(error);
    }
}
