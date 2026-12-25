// Aufnahme von Bildschirm oder Webcam: Die letzten Bilder kommen aus Qt, ein
// eigener Thread schreibt daraus mit festem Takt eine Videodatei (MKV, damit
// nach einem Absturz noch alles lesbar ist).
#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QMutex>
#include <QThread>
#include <QVideoFrame>
#include <atomic>

class VideoRecorder : public QThread {
    Q_OBJECT
public:
    // clock läuft schon und ist für alle Quellen einer Aufnahme gleich
    VideoRecorder(QString path, int fps, const QElapsedTimer& clock, QObject* parent = nullptr);
    ~VideoRecorder() override;
    void push(const QVideoFrame& frame);
    void push(const QImage& image);
    void finish();                                   // stoppen und Datei schließen
    QString path() const { return m_path; }
    double startSeconds() const { return m_start; }  // erstes Bild, gemessen an clock
    double seconds() const { return m_seconds; }
    int dropped() const { return m_dropped; }        // Takte, für die kein neues Bild geschafft wurde
    QString error() const { return m_error; }

protected:
    void run() override;

private:
    QString m_path, m_error;
    int m_fps;
    QElapsedTimer m_clock;
    QMutex m_mutex;
    QVideoFrame m_frame;
    QImage m_image;
    bool m_fresh = false;
    std::atomic<bool> m_stop{false};
    std::atomic<double> m_start{-1}, m_seconds{0};
    std::atomic<int> m_dropped{0};
};
