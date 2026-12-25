// Live-Ausgabe: einmal kodieren, an beliebig viele Ziele schicken (RTMP/RTMPS,
// Datei), dazu ein Sofort-Replay-Puffer. Jedes Ziel hat einen eigenen Thread mit
// Warteschlange; bricht eins ab, laufen die anderen weiter.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace loggx {

struct LiveSettings {
    int width = 1920, height = 1080, fps = 30;
    int sampleRate = 48000;
    std::int64_t videoBitrate = 6'000'000;   // konstant (CBR)
    int audioBitrate = 160'000;
    std::string encoder;                     // leer = automatisch (Grafikkarte zuerst)
};

struct LiveOutputState {
    enum class Phase { Connecting, Live, Reconnecting, Failed, Closed };
    int id = 0;
    Phase phase = Phase::Connecting;
    std::string error;           // ohne Adresse und Schlüssel
    std::int64_t bytes = 0;
    double kbps = 0;             // letzte Sekunden
    double seconds = 0;          // seit Beginn
    int droppedFrames = 0;       // weil die Leitung nicht nachkam
    int reconnects = 0;
};

class LiveEncoder {
public:
    LiveEncoder();
    ~LiveEncoder();
    LiveEncoder(const LiveEncoder&) = delete;
    LiveEncoder& operator=(const LiveEncoder&) = delete;

    bool open(const LiveSettings& settings, std::string* error = nullptr);
    std::string encoderName() const;
    // Ein Takt: Bild (BGRA, width*height*4) oder nullptr (Bild auslassen, Zeit läuft weiter)
    // und der Ton dazu (verschachteltes Stereo). Immer aus demselben Thread.
    bool write(const std::uint8_t* bgra, const float* audio, std::size_t frames);
    void close();                            // Rest schreiben, alle Ziele beenden

    // Ziele; aus jedem Thread. container "flv" für RTMP, leer = nach Endung
    int addOutput(const std::string& url, const std::string& container = {});
    void removeOutput(int id);               // wartet, bis die Datei fertig ist (Netz: höchstens ein paar Sekunden)
    std::vector<LiveOutputState> states() const;

    void setReplaySeconds(double seconds);   // 0 = aus
    double replayBuffered() const;
    bool saveReplay(const std::string& path, std::string* error = nullptr);

private:
    bool openHere(const LiveSettings& settings, std::string* error);
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Kann dieses FFmpeg das Protokoll (z. B. "rtmps")?
bool liveProtocolAvailable(const std::string& name);
// Verschlüsselte Verbindung aufbauen und wieder schließen (Diagnose)
bool liveTlsProbe(const std::string& host, int port, std::string* error = nullptr);

}  // namespace loggx
