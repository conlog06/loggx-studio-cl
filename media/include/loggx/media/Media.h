// LoggX Studio – Medienzugriff über FFmpeg: Analyse, Video-/Audio-Decoder
// und Export. Die FFmpeg-Typen bleiben hinter Impl-Zeigern verborgen.
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "loggx/core/Project.h"

namespace loggx {

// Liest Dauer, Auflösung und Spuren einer Datei. Füllt alle Felder von
// MediaAsset außer id.
bool probeMedia(const std::string& path, MediaAsset& out, std::string* error = nullptr);

// Titel/Interpret usw. aus den Metadaten (ID3, Vorbis-Kommentare, MP4-Tags).
struct MediaTags {
    std::string title, artist, album, genre;
};
bool readTags(const std::string& path, MediaTags& out);

// Liefert das Bild zu einem beliebigen Zeitpunkt. Sequenzielles Abspielen
// dekodiert nur vorwärts; Sprünge lösen einen Seek auf das Keyframe davor aus.
// Hardware-Dekodierung über den Videochip der Grafikkarte (VideoToolbox am Mac,
// D3D11VA unter Windows, VAAPI unter Linux). Gilt für danach geöffnete Videos;
// klappt es nicht, wird automatisch in Software dekodiert.
void setHardwareDecoding(bool on);
bool hardwareDecoding();
// Name des Hardware-Dekoders dieses Systems („videotoolbox“, „d3d11va“, „vaapi“)
// oder leer, wenn keiner verfügbar ist (wird beim ersten Aufruf geprüft).
std::string hardwareDecoderName();

// ---- Farbräume (HDR)
// Arbeitsfarbraum für Bilder: SDR (BT.709, Gamma 2.4) oder HLG-Signal (BT.2020,
// SDR-Weiß bei 75 % nach BT.2408). HDR-Quellen (PQ/HLG) werden beim Lesen
// passend umgerechnet (für SDR mit Tone-Mapping).
enum class ColorTarget { Sdr = 0, Hlg = 1 };
// RGBA in place: HLG-Signal (BT.2020) → SDR (BT.709, Tone-Mapping); Alpha bleibt
void hlgToSdr(std::uint8_t* rgba, std::size_t pixels);
// RGBA in place: SDR (BT.709) → HLG-Signal (BT.2020, SDR-Weiß = 75 %)
void sdrToHlg(std::uint8_t* rgba, std::size_t pixels);

class VideoReader {
public:
    VideoReader();
    ~VideoReader();
    VideoReader(const VideoReader&) = delete;
    VideoReader& operator=(const VideoReader&) = delete;

    bool open(const std::string& path, std::string* error = nullptr);
    bool isOpen() const;
    bool hasAlpha() const;
    bool hardwareAccelerated() const;   // dekodiert gerade auf der Grafikkarte?
    // Ziel-Farbraum der gelieferten Bilder (Standard SDR)
    void setColorTarget(ColorTarget target);
    // Übertragungskurve der Quelle: "PQ", "HLG" oder leer (SDR)
    std::string hdrTransfer() const;
    // Schreibt w*h*4 Bytes RGBA (nicht vormultipliziert) nach `rgba`.
    bool frameAt(TimeUs t, int w, int h, std::vector<std::uint8_t>& rgba);
    // Beginn und Ende (Quellzeit) des zuletzt gelieferten Bildes
    TimeUs frameTime() const;
    TimeUs frameEnd() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Liefert Stereo-Float-Samples (interleaved) in der gewünschten Abtastrate.
class AudioReader {
public:
    AudioReader();
    ~AudioReader();
    AudioReader(const AudioReader&) = delete;
    AudioReader& operator=(const AudioReader&) = delete;

    bool open(const std::string& path, int sampleRate, std::string* error = nullptr);
    bool isOpen() const;
    void seek(TimeUs t);
    // Gibt die Anzahl gelesener Frames zurück; weniger als angefordert = Dateiende.
    std::size_t read(float* interleaved, std::size_t frames);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

struct ExportSettings {
    std::string path;
    int width = 1920;
    int height = 1080;
    int fpsNum = 30;
    int fpsDen = 1;
    int sampleRate = 48000;
    std::int64_t videoBitrate = 0;   // 0 = automatisch aus Auflösung und Qualität
    // ProRes: Schnittformat (MOV, 10 Bit, Ton als PCM); 4444 mit Alpha-Kanal
    enum class Codec { H264, H265, ProRes422HQ, ProRes4444, AV1 } codec = Codec::H264;
    int quality = 1;                 // 0 klein, 1 normal, 2 hoch, 3 sehr hoch
    // HDR (HLG nach BT.2100/BT.2408): BT.2020, 10 Bit; SDR-Weiß = 75 % HLG.
    // Nur H.265 und ProRes.
    bool hdr = false;
    // Die übergebenen Bilder sind schon HLG-Signal (HDR-Projekt): bei HDR
    // unverändert schreiben, bei SDR-Export nach SDR umrechnen
    bool inputHlg = false;
    int audioBitrate = 192000;
    bool audio = true;
    // false = reine Audiodatei. Der Codec folgt dann der Dateiendung:
    // .wav (PCM), .flac, .mp3, .m4a/.aac, .ogg (Vorbis), .opus
    bool video = true;
    int audioBits = 16;              // WAV/FLAC: 16 oder 24 Bit
    bool audioTail = true;           // Audio-Export: Ausklang nach dem Projektende
    int mastering = 0;               // Audio-Export: 0 aus, 1 Streaming, 2 Club, 3 Podcast, 4 wie Referenz
    std::string masteringReference;  // bei 4: Referenz-Track (Klang und Lautheit angleichen)
    // Leer = automatisch (Software-Encoder, sonst Hardware-Encoder).
    std::string videoEncoder;
    int gop = 0;                     // Abstand der Schlüsselbilder (0 = alle 2 s)
    // Live-Stream: Container erzwingen (z. B. "flv" für rtmp://…) und in Echtzeit kodieren
    std::string container;
    bool realtime = false;
};

// Für die Systeminfo: FFmpeg-Version und verfügbare Encoder.
std::string ffmpegVersion();
// RAW-Fotos: Endung erkennen, mit LibRaw einmal zu 16-Bit-TIFF entwickeln
// (Zwischenspeicher). probeMedia() macht das automatisch.
bool rawSupported();
bool isRawPhoto(const std::string& path);
void setRawCacheDir(const std::string& dir);
std::string developRaw(const std::string& path, std::string* error = nullptr);

std::vector<std::string> availableEncoders();

// ---- Proxy: kleine Schnittkopie (H.264, maxHeight Zeilen, kurze GOP, ohne Ton)
bool makeProxy(const std::string& input, const std::string& output, int maxHeight = 540, const std::function<void(double)>& progress = {},
               const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);

// ---- HLS (.m3u8): Video-/Audio-Streams als Datei oder Adresse
// true, wenn die Datei/Adresse eine HLS-Liste ist (#EXT-X-… bzw. .m3u8-URL)
bool isHlsSource(const std::string& pathOrUrl);
struct RemuxResult {
    bool ok = false;
    std::string error;
    bool live = false;       // Live-Stream: mitgeschnitten bis Abbruch/Höchstlänge
    double seconds = 0.0;    // Länge der Datei
    std::string path;        // geschriebene Datei (.mkv statt .mp4, wenn ein Codec nicht in MP4 passt)
};
// Ohne Neukodieren in MP4 kopieren (Video + Ton; passt ein Codec nicht in MP4: MKV). Bei Live-Streams wird bis
// maxSeconds oder zum Abbruch mitgeschnitten. progress: 0..1
RemuxResult remuxToMp4(const std::string& input, const std::string& output, const std::function<void(double)>& progress = {},
                       const std::atomic<bool>* cancel = nullptr, double maxSeconds = 4 * 3600.0);

// Schreibt eine MP4/MOV/MKV-Datei (Container nach Dateiendung) mit H.264
// oder H.265 und AAC.
class Exporter {
public:
    Exporter();
    ~Exporter();
    Exporter(const Exporter&) = delete;
    Exporter& operator=(const Exporter&) = delete;

    bool open(const ExportSettings& settings, std::string* error = nullptr);
    bool writeVideoFrame(const std::uint8_t* rgba);   // width*height*4 Bytes
    bool writeAudio(const float* interleaved, std::size_t frames);
    bool finish(std::string* error = nullptr);
    std::string videoEncoderName() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

}  // namespace loggx
