// Live-Takt: setzt im eigenen Thread jedes Bild zusammen, mischt den Ton dazu und
// gibt beides an den Encoder (zweiter Thread) weiter.
#pragma once

#include <QImage>
#include <QThread>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include "LiveAudio.h"
#include "LiveScene.h"
#include "loggx/media/LiveOutput.h"

class LiveEngine : public QThread {
    Q_OBJECT
public:
    struct State {
        std::shared_ptr<const LiveScene> program, preview;   // preview nur im Studio-Modus
        LiveSlots slotMap;
        QSize size{1920, 1080};
        int fps = 30;
        int transition = 1;        // 0 Schnitt, 1 Blende, 2 Schieben, 3 Wischen
        int transitionMs = 300;
        QString song;
        std::vector<LiveChatLine> chat;
        double liveSince = -1;     // Zeit auf clock(), −1 = nicht live
    };
    explicit LiveEngine(LiveMixer* mixer, QObject* parent = nullptr);
    ~LiveEngine() override;
    void setState(const State& s);
    void finish();
    double clock() const;
    // Encoder einhängen; nullptr wartet, bis alles Wartende kodiert ist
    void setEncoder(std::shared_ptr<loggx::LiveEncoder> encoder);
    QImage image(bool preview) const;
    double fps() const { return m_fps; }
    double renderMs() const { return m_renderMs; }
    int lagged() const { return m_lagged; }     // Bilder, die nicht rechtzeitig fertig waren
    int skipped() const { return m_skipped; }   // Bilder, die der Encoder nicht geschafft hat
    void resetStats() { m_lagged = m_skipped = 0; }

signals:
    void frameReady();
    void encodeFailed();

protected:
    void run() override;

private:
    struct Job {
        QImage image;
        std::vector<float> audio;
    };
    void encodeLoop();
    LiveMixer* m_mixer;
    qint64 m_t0;
    mutable std::mutex m_mutex;
    State m_state;
    QImage m_program, m_preview;
    std::atomic<bool> m_stop{false};
    std::atomic<double> m_fps{0}, m_renderMs{0};
    std::atomic<int> m_lagged{0}, m_skipped{0};

    std::mutex m_jobMutex;
    std::condition_variable m_jobCond, m_idleCond;
    std::deque<Job> m_jobs;
    std::shared_ptr<loggx::LiveEncoder> m_encoder;
    bool m_busy = false, m_encodeStop = false;
    std::thread m_encodeThread;
};
