// Live-Stream (RTMP, z. B. Twitch/YouTube): Ton vom DJ-Master, Bild mit
// Einblendung (jetzt läuft, Tempo, Pegel, Tracklist). Läuft in eigenem Thread;
// die Bildzeit folgt dem Ton, so bleiben Bild und Ton synchron.
#pragma once

#include <QImage>
#include <QMutex>
#include <QStringList>
#include <QThread>
#include <atomic>
#include <functional>
#include <deque>
#include <vector>

class LiveStreamer : public QThread {
    Q_OBJECT
public:
    struct Settings {
        QString url;            // rtmp://…/key oder Datei (Test)
        int width = 1280, height = 720, fps = 30;
        int videoKbps = 3000, audioKbps = 160;
        int sampleRate = 48000;
        QString title;          // Kanal-/Show-Name oben links
    };
    explicit LiveStreamer(const Settings& settings, QObject* parent = nullptr);
    ~LiveStreamer() override;
    // aus dem Audio-Thread: verschachtelte Stereo-Samples
    void push(const float* data, std::size_t frames);
    // aus dem Hauptthread: was eingeblendet wird
    void setOverlay(const QString& now, const QString& artist, double bpm, double level, const QStringList& history);
    void stop() { m_stop = true; }
    // Hintergrundbild (Video-DJ) aus dem Stream-Thread holen; leeres Bild = keins
    void setBackground(std::function<QImage(int w, int h)> background) { m_background = std::move(background); }
    double seconds() const { return m_seconds.load(); }
    double backlogSeconds() const { return m_backlog.load(); }
    // Ein Bild der Einblendung (für Tests/Vorschau)
    static QImage renderFrame(int w, int h, const QString& title, const QString& now, const QString& artist, double bpm, double level,
                              const QStringList& history, double t, const QImage& background = QImage());
signals:
    void failed(const QString& error);

protected:
    void run() override;

private:
    Settings m_s;
    QMutex m_mutex;
    std::vector<float> m_audio;   // wartende Samples
    QString m_now, m_artist;
    QStringList m_history;
    double m_bpm = 0, m_level = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<double> m_seconds{0}, m_backlog{0};
    std::function<QImage(int, int)> m_background;
};
