// Live-Mischpult: sammelt Ton aus Mikrofon, Computer, DJ und Videoquellen und
// mischt ihn im Takt der Bilder. Jeder Kanal: Pegel, Stumm, Verzögerung, Gate.
#pragma once

#include <QAudioDevice>
#include <QIODevice>
#include <QObject>
#include <QString>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

class QAudioSource;

class LiveMixer {
public:
    enum Channel { Mic, Desktop, Dj, Media, kChannels };
    static constexpr int kRate = 48000;
    // aus beliebigem Thread: verschachteltes Stereo mit eigener Abtastrate
    void push(Channel c, const float* stereo, std::size_t frames, int rate = kRate);
    // aus dem Live-Thread: genau frames Samples; Media-Ton kommt direkt dazu
    void mix(float* out, std::size_t frames);
    void clear(Channel c);

    struct Settings {
        double db = 0;          // Regler
        bool mute = false;
        double delayMs = 0;     // z. B. Mikrofon passend zur Webcam
        bool gate = false;      // Hintergrundrauschen in Sprechpausen aus
        double gateDb = -45;
    };
    void set(Channel c, const Settings& s);
    Settings settings(Channel c) const;
    double takePeak(int c);     // 0..1 seit dem letzten Abruf; kChannels = Summe

private:
    struct Line {
        std::vector<float> fifo;
        bool primed = false;
        Settings s;
        double phase = 0;       // Abtastratenwandlung
        float last[2] = {0, 0};
        float gain = 1, gate = 1;
        int hold = 0;
    };
    mutable std::mutex m_mutex;
    Line m_lines[kChannels];
    std::atomic<float> m_peak[kChannels + 1]{};
    float m_limit = 0;
};

// Nimmt einen Audioeingang (Mikrofon, BlackHole, Monitor) auf und füttert das Mischpult
class LiveAudioInput : public QIODevice {
    Q_OBJECT
public:
    LiveAudioInput(LiveMixer* mixer, LiveMixer::Channel channel, QObject* parent = nullptr);
    ~LiveAudioInput() override;
    bool begin(const QAudioDevice& device, QString* error);
    void end();

protected:
    qint64 readData(char*, qint64) override { return -1; }
    qint64 writeData(const char* data, qint64 len) override;

private:
    LiveMixer* m_mixer;
    LiveMixer::Channel m_channel;
    QAudioSource* m_source = nullptr;
    QByteArray m_rest;
    std::vector<float> m_buf;
};

// Alles, was der Computer abspielt (nur Windows: WASAPI-Loopback)
class DesktopAudio {
public:
    static bool available();
    explicit DesktopAudio(LiveMixer* mixer);
    ~DesktopAudio();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
