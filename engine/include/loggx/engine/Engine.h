// LoggX Studio – Render-Engine: Bildkomposition, Audio-Mix und Export
// eines Projekts. Vorschau und Export benutzen exakt denselben Code.
#pragma once

#include <atomic>
#include <cstdint>
#include <complex>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "loggx/core/Project.h"
#include "loggx/media/Media.h"

namespace loggx {

struct Lut3D;

// Zeichnet einen Titel als RGBA-Bild (transparent, Größe w×h). Die Engine
// selbst kennt keine Schriften; die Oberfläche liefert dafür Qt.
using TitleRasterizer =
    std::function<void(const Title& title, int w, int h, std::vector<std::uint8_t>& rgba)>;

// Setzt alle Videospuren für einen Zeitpunkt zu einem RGBA-Bild zusammen
// (CPU, mehrere Kerne). Nicht thread-sicher: pro Thread eine Instanz.
// ---- Rechnen auf der Grafikkarte
// Eine Ebene, fertig zum Zusammensetzen auf der GPU. Farbkorrektur und
// Unschärfe macht die GPU, wenn grade/blurRadius gesetzt sind; alles andere
// ist schon in rgba eingerechnet (gerade Farben, nicht vormultipliziert).
struct GpuLayer {
    const std::uint8_t* rgba = nullptr;
    int lw = 0, lh = 0;
    std::uint64_t cacheKey = 0;          // ≠ 0: gleicher Inhalt wie beim letzten Mal (Titel) – nicht neu hochladen
    double cx = 0, cy = 0;               // Mittelpunkt im Ausgabebild (Pixel)
    double outW = 0, outH = 0;           // Größe im Ausgabebild (Pixel)
    double angle = 0;                    // Bogenmaß
    float opacity = 1.0f;
    bool masked = false;
    Mask mask;                           // Lage in Anteilen des Ausgabebilds
    bool grade = false;
    ColorGrade color;
    // 3D-LUT (nur wenn das Backend alle Effekte kann): size^3*3 Floats, Rot am schnellsten
    int lutSize = 0;
    const float* lutData = nullptr;
    float lutMin[3] = {0, 0, 0}, lutMax[3] = {1, 1, 1};
    std::uint64_t lutKey = 0;            // gleiche LUT wie zuletzt → nicht neu hochladen
    double blurRadius = 0;               // in Ebenen-Pixeln (wie applyBlur)
    // Weitere Effekte (Backend mit allEffects(); Reihenfolge wie auf der CPU:
    // Farbe → Chroma Key → Spiegeln → Verpixeln → Unschärfe → Schärfen → Leuchten
    // → Farbversatz → Sepia → Negativ → Vignette → Korn)
    bool fx = false;                     // false: Effekte sind schon in rgba eingerechnet
    Effects effects;
    int pixelBlock = 0;                  // Verpixeln: Blockgröße in Ebenen-Pixeln
    double sharpenRadius = 0, glowRadius = 0;   // in Ebenen-Pixeln
    int rgbShift = 0;                    // Farbversatz in Ebenen-Pixeln
    std::uint32_t grainSeed = 0;
};
class GpuBackend {
public:
    virtual ~GpuBackend() = default;
    virtual bool beginFrame(int w, int h) = 0;   // schwarz, deckend
    virtual bool drawLayer(const GpuLayer& layer) = 0;
    virtual bool endFrame(std::vector<std::uint8_t>& rgba) = 0;   // w*h*4, oben zuerst
    virtual std::string name() const = 0;
    // Kann das Backend alle Effekte, LUTs und Übergänge? (sonst rechnet die CPU sie vor)
    virtual bool allEffects() const { return false; }
    // Übergang: Ebenen danach landen in Puffer A (slot 0) bzw. B (slot 1),
    // endTransition mischt beide und legt das Ergebnis über das Bild.
    virtual bool beginTransition(int /*slot*/) { return false; }
    virtual bool endTransition(TransitionType /*type*/, double /*progress*/) { return false; }
};
// Erzeugt ein Backend für den aufrufenden Thread (nullptr = keine GPU).
// Die App setzt das beim Start; Tests und Werkzeuge rechnen ohne auf der CPU.
using GpuBackendFactory = std::function<std::unique_ptr<GpuBackend>()>;
void setGpuBackendFactory(GpuBackendFactory factory);
void setGpuRendering(bool on);   // Schalter in den Einstellungen
bool gpuRendering();

class Compositor {
public:
    Compositor();
    ~Compositor();

    void setProject(std::shared_ptr<const Project> project);
    void setTitleRasterizer(TitleRasterizer rasterizer) { m_titles = std::move(rasterizer); }
    // Vorschau: Proxy-Dateien statt Originale lesen (Export nie)
    void setUseProxies(bool on) { m_useProxies = on; }
    // Freier Hintergrund statt Schwarz (für zusammengefasste Clips): Ergebnis mit
    // geraden Farben und Alpha, immer auf der CPU
    void setTransparent(bool on) { m_transparent = on; }
    // Schreibt w*h*4 Bytes, deckend, schwarzer Hintergrund.
    void render(TimeUs t, int w, int h, std::vector<std::uint8_t>& rgba);

private:
    struct Source;
    struct TitleCache {
        std::string key;
        std::vector<std::uint8_t> rgba;
    };
    std::shared_ptr<Lut3D> lut(const std::string& path);
    // Zeichnet einen Clip zum Zeitpunkt t in ein (vormultipliziertes) Ziel.
    void drawClip(const Clip& clip, TimeUs t, int w, int h, std::vector<std::uint8_t>& dst,
                  double extraOpacity, GpuBackend* gpu = nullptr);
    bool renderGpu(TimeUs t, int w, int h, std::vector<std::uint8_t>& rgba);
    std::unique_ptr<GpuBackend> m_gpu;
    std::shared_ptr<Lut3D> m_gpuLutKeep;
    bool m_gpuTried = false, m_gpuBroken = false;
    std::uint64_t m_gpuFactoryGen = 0;
public:
    // Rechnet dieser Compositor gerade auf der Grafikkarte? (Name des Backends oder leer)
    std::string gpuName() const { return m_gpu && !m_gpuBroken ? m_gpu->name() : std::string(); }
private:
    static void unpremultiply(std::vector<std::uint8_t>& px);
    void mixTransition(TransitionType type, double p, int w, int h);

    std::shared_ptr<const Project> m_project;
    std::map<std::string, std::unique_ptr<Source>> m_sources;   // nach Clip-id
    bool m_useProxies = false, m_transparent = false;
    std::map<std::string, std::unique_ptr<Compositor>> m_nested;   // je zusammengefasstem Clip
    std::map<std::string, TitleCache> m_titleCache;             // nach Clip-id
    std::map<std::string, std::shared_ptr<Lut3D>> m_luts;       // nach Pfad
    TitleRasterizer m_titles;
    std::vector<std::uint8_t> m_layer;
    std::vector<std::uint8_t> m_bufA, m_bufB;   // Ebenen für Übergänge
};

// KI-Freistellung (U²-Net): Modellpfad setzen (leer = aus), Maske berechnen.
// Thread-sicher; eine Sitzung für alle Compositor-Instanzen.
void setCutoutModel(const std::string& path);
std::string cutoutModel();
bool cutoutMask(const std::uint8_t* rgba, int w, int h, std::vector<std::uint8_t>& alpha, std::string* error = nullptr);

// Stabilisieren: Kamerabahn schätzen und glätten. strength 0 leicht … 2 stark
// (mehr Glättung, mehr Zoom). Ergebnis gehört in Clip::stab.
struct StabilizeResult {
    bool ok = false, cancelled = false;
    std::string error;
    Stabilization stab;
    double shakeBefore = 0, shakeAfter = 0;   // Zittern (Bildbreiten je Bild²)
};
StabilizeResult stabilizeClip(const Project& project, const std::string& clipId, int strength, const std::function<bool(double)>& progress = {});

// Zwischenbilder zwischen zwei Bildern (Bewegung wird verfolgt, nicht überblendet)
class FrameInterpolator {
public:
    FrameInterpolator();
    ~FrameInterpolator();
    void setPair(std::vector<std::uint8_t> a, std::vector<std::uint8_t> b, int w, int h);
    void render(double tau, std::vector<std::uint8_t>& out) const;   // tau 0 = a … 1 = b
    const std::vector<std::uint8_t>& second() const;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Masken-Tracking: verfolgt den Inhalt unter der Maske ab „from“ bis zum
// Clip-Ende. Ergebnis: Keyframes (relativ zum Clip-Anfang) für maskX/maskY.
// progress(0..1) gibt false zurück, um abzubrechen.
struct MaskTrackResult {
    std::vector<Keyframe> x, y;
    int frames = 0;
    bool lost = false, cancelled = false;
    std::string error;
};
MaskTrackResult trackMask(const Project& project, const std::string& clipId, TimeUs from,
                          const std::function<bool(double)>& progress = {});

// Auto-Reframe: Zoom (scale) und Keyframes für x/y, damit der Clip ein Ziel
// im anderen Seitenverhältnis füllt und das Motiv im Bild bleibt.
// fill: 1 = Ziel ganz füllen (Rand wird abgeschnitten), 0 = ganzes Bild zeigen
// (nichts abgeschnitten, Rest bleibt frei – z. B. für unscharfen Hintergrund),
// dazwischen ein Kompromiss (Zoom = Füll-Zoom ^ fill), der dem Motiv folgt.
struct ReframeResult {
    double scale = 1.0;
    double fillScale = 1.0;   // Zoom, bei dem das Ziel ganz gefüllt wäre
    std::vector<Keyframe> x, y;   // relativ zum Clip-Anfang
    bool usedAi = false, cancelled = false;
    std::string error;
};
ReframeResult autoReframe(const Project& project, const std::string& clipId, int targetW, int targetH,
                          const std::function<bool(double)>& progress = {}, double fill = 1.0);
// Ergebnis übernehmen: Zoom + Keyframes setzen; wenn das Ziel nicht ganz gefüllt
// ist, füllt eine unscharfe, abgedunkelte, stumme Kopie den Rand (Spur darunter).
void applyReframe(Project& project, const std::string& clipId, const ReframeResult& r);

// Multicam: Dateien über den Ton synchronisieren. offset = wie viel später
// Datei i gegenüber Datei 0 beginnt (negativ: früher). Datei 0 hat offset 0.
struct AudioSyncResult {
    TimeUs offset = 0;
    double confidence = 0;
    bool ok = false;
    std::string error;
};
std::vector<AudioSyncResult> syncByAudio(const std::vector<std::string>& paths, TimeUs maxDuration = 10 * 60 * 1'000'000LL,
                                         const std::function<bool(double)>& progress = {});

// Multicam nach Sprecher: je Kamera die Lautstärke (dB, Fenster hop) in Gruppenzeit;
// −120 = keine Aufnahme. Gewählt wird die Kamera, deren Mikrofon im Verhältnis zu
// ihrem eigenen Sprechpegel am lautesten ist (wer nah dran spricht).
struct SpeakerCut {
    TimeUs t = 0;
    int angle = 0;
};
struct SpeakerCutOptions {
    TimeUs hop = 100'000;
    TimeUs minShot = 2'000'000;    // kürzeste Einstellung
    TimeUs confirm = 600'000;      // so lange muss jemand sprechen, bevor geschnitten wird
    int wideAngle = -1;            // Totale bei Durcheinander/Stille (−1 = aus)
    TimeUs wideAfter = 4'000'000;  // nach so langer Unklarheit auf die Totale
};
std::vector<SpeakerCut> speakerCuts(const std::vector<std::vector<double>>& levelsDb, const SpeakerCutOptions& options = {});
// Lautstärke-Verlauf einer Datei ab Quellzeit from (dB je hop), count Werte
std::vector<double> audioLevelsDb(const std::string& path, TimeUs from, TimeUs hop, std::size_t count);

// Prüft, ob eine .cube-Datei als 3D-LUT lesbar ist.
bool validateLut(const std::string& path, std::string* error = nullptr);

// Pegel für die Anzeige im Mixer (Spitzenwert seit dem letzten Abholen).
struct MeterLevels {
    std::map<std::string, float> tracks;   // nach Spur-id, linear 0..1+
    float master = 0.0f;
    float reduction = 0.0f;                // Pegelreduktion des Limiters in dB
};

// Mischt alle Audioquellen (Audiospuren, Ton der Videoclips und
// Instrumentspuren) zu Stereo-Float, mit Spureffekten und Master-Limiter.
// Thread-sicher, damit der Audio-Thread rendern kann, während die
// Oberfläche das Projekt austauscht.
class AudioPlugin;

class AudioMixer {
public:
    AudioMixer();
    ~AudioMixer();

    void setProject(std::shared_ptr<const Project> project);
    // position: Timeline-Position in Samples (Abtastrate des Projekts).
    void render(std::int64_t position, float* interleaved, std::size_t frames);
    MeterLevels takeLevels();

    // true, wenn Pitch-Shift und Time-Stretch einkompiliert sind.
    static bool hasStretcher();

    // Laufende Plugin-Instanz (für Oberfläche/Parameter), nach PluginRef::uid
    std::shared_ptr<AudioPlugin> plugin(const std::string& uid) const;
    // Fehler beim Laden (uid → Text)
    std::map<std::string, std::string> pluginErrors() const;

private:
    struct Source;
    struct TrackState;
    struct PluginSlot {
        std::shared_ptr<AudioPlugin> plugin;
        std::map<std::string, double> applied;
        std::string appliedState;
    };
    mutable std::mutex m_pluginMutex;   // nur Haupt-Thread-Seite
    std::map<std::string, PluginSlot> m_plugins;
    std::map<std::string, std::string> m_pluginErrors;
    void syncPlugins(const Project& project);
    std::mutex m_mutex;
    std::shared_ptr<const Project> m_project;
    std::map<std::string, std::unique_ptr<Source>> m_sources;
    std::map<std::string, std::unique_ptr<TrackState>> m_trackStates;
    std::vector<float> m_scratch, m_trackBuf;
    struct Nested {
        std::shared_ptr<const Project> project;
        std::unique_ptr<AudioMixer> mixer;
    };
    std::map<std::string, Nested> m_nested;   // Ton zusammengefasster Clips
    std::int64_t m_expectedPosition = -1;
    float m_limiterGain = 1.0f;
    MeterLevels m_levels;
};

// Mastering-Assistent: Lautheit messen (LUFS) und auf ein Ziel bringen
enum class MasteringPreset { Off = 0, Streaming = 1, Club = 2, Podcast = 3, Reference = 4 };   // −14 / −9 / −16 LUFS / wie Referenz
struct MasteringResult {
    double lufsBefore = -70, lufsAfter = -70, gainDb = 0, maxReductionDb = 0;
    std::vector<double> eqDb;   // Referenz: Anpassung je Oktavband (31,5 Hz … 16 kHz)
};
// Klangbild eines Referenz-Tracks: Pegel je Oktavband (relativ zur Lautheit) und Lautheit
struct ReferenceProfile {
    bool ok = false;
    std::string error;
    std::vector<double> bandsDb;   // 10 Oktavbänder 31,5 Hz … 16 kHz
    double lufs = -14;
};
ReferenceProfile analyzeReference(const std::string& path, int sampleRate);
std::vector<double> octaveBandsDb(const std::vector<float>& stereo, int sampleRate);
double measureLufs(const std::vector<float>& stereo, int sampleRate);
MasteringResult masterAudio(std::vector<float>& stereo, int sampleRate, MasteringPreset preset, const ReferenceProfile* reference = nullptr);

// ---- Stimme verbessern (Sprache): Brummen/Rumpeln weg (Hochpass), Rauschen
// spektral mindern, Klang (weniger Mulm, mehr Präsenz), Kompressor, Lautheit
struct VoiceEnhanceOptions {
    int strength = 1;        // 0 leicht, 1 normal, 2 stark
    bool loudness = true;    // auf −16 LUFS (Podcast/Sprache) bringen
};
struct VoiceEnhanceResult {
    bool ok = false;
    std::string error;
    double noiseBeforeDb = -90, noiseAfterDb = -90;   // Pegel in den Sprechpausen
    double lufsAfter = -70;
};
// Stereo-Daten (verschachtelt) direkt bearbeiten
VoiceEnhanceResult enhanceVoiceBuffer(std::vector<float>& stereo, int sampleRate, const VoiceEnhanceOptions& options,
                                      const std::atomic<bool>* cancel = nullptr, const std::function<void(double)>& progress = {});
// Datei → WAV (24 Bit)
VoiceEnhanceResult enhanceVoice(const std::string& input, const std::string& output, int sampleRate, const VoiceEnhanceOptions& options,
                                const std::function<void(double)>& progress = {}, const std::atomic<bool>* cancel = nullptr);

struct RenderResult {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::string videoEncoder;
    std::int64_t frames = 0;
    MasteringResult mastering;   // nur Audio-Export mit Mastering
};

// Rendert das ganze Projekt in eine Datei. settings.fps/sampleRate werden
// aus dem Projekt übernommen. progress erhält Werte von 0 bis 1.
RenderResult renderProject(const Project& project, ExportSettings settings,
                           const std::function<void(double)>& progress = {},
                           const std::atomic<bool>* cancel = nullptr,
                           TitleRasterizer titles = {});

// Rendert nur den Ton (WAV, FLAC, MP3, M4A, OGG, Opus – nach Dateiendung).
// tail: nach dem Projektende weiterrendern, bis Hall und Ausklang verstummt
// sind (höchstens 5 s).
RenderResult renderAudio(const Project& project, ExportSettings settings,
                         const std::function<void(double)>& progress = {},
                         const std::atomic<bool>* cancel = nullptr, bool tail = true);

// Rendert jede klingende Spur einzeln in den Ordner `folder` (Dateiname
// "01 Spurname.<endung>"). files erhält die geschriebenen Pfade.
RenderResult renderStems(const Project& project, const std::string& folder,
                         const std::string& extension, int audioBits,
                         std::vector<std::string>* files = nullptr,
                         const std::function<void(double)>& progress = {},
                         const std::atomic<bool>* cancel = nullptr);

// Tempo-Erkennung für Musik (Onset-Autokorrelation).
struct BeatInfo {
    double bpm = 0.0;          // 0 = nicht erkannt
    TimeUs firstBeat = 0;      // Lage des ersten Schlags im Material
    double confidence = 0.0;   // 0..1
};
BeatInfo detectBeats(const std::string& path, TimeUs maxDuration = 120 * kSecond, double minBpm = 70.0,
                     double maxBpm = 180.0);
// Schläge über die ganze Länge verfolgen (für Tracks mit wechselndem Tempo,
// z. B. Live-Schlagzeug oder Tempo-Rampen). bpm = mittleres Tempo als Ausgang.
// Liefert Schlagzeiten in Sekunden (ab Beginn von mono); variable = true, wenn
// das Tempo spürbar schwankt (sonst genügt ein festes Raster).
std::vector<double> trackBeatTimes(const float* mono, std::size_t count, int sampleRate, double bpm, bool* variable = nullptr);
// Tempo-Bereich wie in DJ-Programmen: das Ergebnis wird durch Verdoppeln/
// Halbieren hineingefaltet (z. B. 70–180 BPM).
BeatInfo detectBeatsFromSamples(const float* mono, std::size_t count, int sampleRate, double minBpm = 70.0,
                                double maxBpm = 180.0);

// ---- Tonart
struct KeyInfo {
    int tonic = -1;          // 0 = C … 11 = H, -1 = unbekannt
    bool minor = false;
    double confidence = 0.0; // 0..1
};
KeyInfo detectKey(const std::string& path, TimeUs maxDuration = 120 * kSecond);
KeyInfo detectKeyFromSamples(const float* mono, std::size_t count, int sampleRate);
// "a-Moll", "Fis-Dur" …
std::string keyName(int tonic, bool minor);

// ---- Hochskalieren: KI (Real-ESRGAN, offline) oder schnell (Skalieren + Schärfen)
void setUpscaleModel(const void* data, std::size_t size);   // ONNX-Datei im Speicher
bool upscaleAiAvailable();
bool upscaleImage(const std::vector<std::uint8_t>& rgba, int w, int h, int outW, int outH, bool ai, std::vector<std::uint8_t>& out,
                  std::string* error = nullptr, const std::function<bool(double)>& progress = {});
// Quellbereich [from, to) samt Ton als neue MP4-Datei; progress(Anteil, Restsekunden), false = abbrechen
bool upscaleVideo(const MediaAsset& asset, TimeUs from, TimeUs to, int outW, int outH, bool ai, const std::string& path,
                  std::string* error = nullptr, const std::function<bool(double, double)>& progress = {});

// ---- Stimme entfernen / isolieren (ohne KI): trennt, was in der Mitte des
// Stereobilds liegt und klingt wie Gesang, vom Rest. Instrumental + Gesang
// ergeben zusammen wieder genau das Original.
struct SeparationResult {
    bool ok = false;
    std::string error;
    bool mono = false;       // Mono-Quelle: so nicht trennbar
    double vocalShare = 0.0; // Anteil der Energie im Gesang
};
SeparationResult separateVocals(const std::string& input, const std::string& vocalsPath,
                                const std::string& instrumentalPath, int sampleRate = 48000,
                                const std::function<void(double)>& progress = {},
                                const std::atomic<bool>* cancel = nullptr);
// ---- KI-Stemtrennung (MDX-Net über ONNX Runtime). Modelle werden bei
// Bedarf heruntergeladen (siehe url/sha256) und lokal gespeichert.
struct StemModelInfo {
    std::string id, name, file, url, sha256, stem;
    std::int64_t bytes = 0;
    int nFft = 0, dimF = 0, dimTPow = 0;
    double compensate = 1.0;
};
// ---- Spracherkennung (whisper.cpp) und Untertitel
const std::vector<StemModelInfo>& transcribeModels();   // stem == "whisper"
bool transcribeAvailable();
struct TranscriptWord {
    std::string text;
    TimeUs start = 0, end = 0;   // Zeit im Quellmaterial
};
struct TranscriptSegment {
    std::string text;
    TimeUs start = 0, end = 0;
    std::vector<TranscriptWord> words;
};
struct TranscribeOptions {
    std::string language = "auto";   // "auto", "de", "en", …
    bool translate = false;          // ins Englische übersetzen
    TimeUs from = 0, to = 0;         // Bereich im Quellmaterial (to 0 = bis zum Ende)
    bool beam = true;                // Beam-Suche: genauer, etwas langsamer
    std::string prompt;              // Vorgabe-Text (z. B. mit „ähm“, damit Füllwörter mitgeschrieben werden)
    bool useGpu = true;
};
struct TranscribeResult {
    bool ok = false, cancelled = false;
    std::string error, language;
    std::vector<TranscriptSegment> segments;
};
// progress 0…1; false zurückgeben bricht ab
TranscribeResult transcribe(const std::string& mediaPath, const std::string& modelPath, const TranscribeOptions& options,
                            const std::function<bool(double)>& progress = {});
struct Caption {
    std::string text;            // Zeilen mit \n getrennt
    TimeUs start = 0, end = 0;
};
struct CaptionStyle {
    std::size_t maxChars = 42;   // pro Zeile
    std::size_t maxLines = 2;
    std::size_t maxWords = 100;
    TimeUs maxDuration = 6 * kSecond, minDuration = 700'000;
    bool upper = false;
};
std::vector<Caption> buildCaptions(const std::vector<TranscriptSegment>& segments, const CaptionStyle& style);
std::string captionsToSrt(const std::vector<Caption>& captions);
std::vector<Caption> parseSrt(const std::string& text);
// ---- Pausen und Füllwörter finden (für „Pausen entfernen“)
struct SilenceOptions {
    TimeUs minPause = 600'000;       // kürzere Pausen bleiben
    TimeUs keep = 120'000;           // so viel Luft bleibt vor/nach dem Gesprochenen
    double thresholdDb = 0.0;        // 0 = automatisch (Grundrauschen + Abstand), sonst dBFS
    bool fillers = false;            // „äh“, „ähm“, „uh“ … aus dem Transkript
};
struct TimeRange {
    TimeUs start = 0, end = 0;
};
// Bereiche im Quellmaterial [from, to), die weg können. words: Wortzeiten im
// Quellmaterial (für Füllwörter; leer = nur Pausen nach Pegel).
std::vector<TimeRange> findSilences(const std::string& mediaPath, TimeUs from, TimeUs to, const SilenceOptions& options,
                                    const std::vector<TranscriptWord>& words = {}, std::string* error = nullptr);
bool isFillerWord(const std::string& word);
// Sprache = Gegenteil der Pausen (Bereiche im Quellmaterial)
std::vector<TimeRange> speechRanges(const std::vector<TimeRange>& silences, TimeUs from, TimeUs to);

// ---- Schneiden per Text: Wörter in Quellzeit je Medium, so überstehen sie
// Schnitte und Rückgängig-Machen (die Lage wird jedes Mal neu bestimmt)
struct PlacedWord {
    int index = 0;               // in der Wortliste
    TimeUs start = 0, end = 0;   // auf der Timeline
};
// Wörter, die noch auf der Timeline sind (sortiert nach Zeit); geschnittene fehlen
std::vector<PlacedWord> placeTextWords(const Project& project, const std::vector<TextWord>& words);
// Timeline-Bereich zum Löschen der platzierten Wörter first..last (Positionen in
// placed): höchstens 0,25 s Pause davor bleiben, danach bis kurz vors nächste Wort.
// tight: nur die Wörter selbst (±30 ms, z. B. für Füllwörter)
TimeRange textCutRange(const std::vector<PlacedWord>& placed, int first, int last, bool tight = false);

// ---- Highlights für Shorts: Abschnitte aus ganzen Sätzen, bewertet nach
// Sprechdichte, wenigen Pausen, Aufhänger am Anfang (Frage, starke Wörter),
// Ausrufen/Lachen; nicht überlappend, beste zuerst.
struct HighlightWord {
    std::string text;
    TimeUs start = 0, end = 0;   // Timeline
    bool paragraph = false;
};
struct Highlight {
    TimeUs start = 0, end = 0;
    double score = 0;
    std::string preview;          // Anfang des Textes
    std::string reason;           // kurz: warum (z. B. „Frage am Anfang, dicht gesprochen“)
};
std::vector<Highlight> findHighlights(const std::vector<HighlightWord>& words, TimeUs minLength = 20'000'000, TimeUs maxLength = 60'000'000,
                                      int count = 5);
// Ducking: Lautstärke-Keyframes (gainDb, relativ zum Clip-Anfang) für einen Musikclip.
// speech: Sprachbereiche auf der Timeline (sortiert). Kurze Lücken (< mergeGap)
// werden überbrückt; vor der Sprache wird über attack abgesenkt, danach über release.
std::vector<Keyframe> duckingKeys(const std::vector<TimeRange>& speech, TimeUs clipStart, TimeUs clipEnd, double baseDb,
                                  double duckDb, TimeUs attack = 150'000, TimeUs release = 400'000, TimeUs mergeGap = 800'000);
// Latenzmessung: Einsätze kurzer Klicks in einer Aufnahme (Mono), in Sekunden.
// Schwelle relativ zur lautesten Stelle; Klicks näher als minGap werden zusammengefasst.
std::vector<double> findClicks(const float* mono, std::size_t frames, int rate, double minGap = 0.2);
// Zeiten eines Transkripts (Quellmaterial) auf die Timeline eines Clips abbilden
std::vector<TranscriptSegment> segmentsOnTimeline(const Clip& clip, const std::vector<TranscriptSegment>& segments);
// Untertitel als Titel-Clips auf die oberste Spur „Untertitel“ legen (alte dort ersetzen)
void applyCaptions(Project& project, const std::vector<Caption>& captions, const Title& look);
// Untertitel des Projekts (Spuren „Untertitel“) für den SRT-Export
std::vector<Caption> projectCaptions(const Project& project);
const std::vector<StemModelInfo>& stemModels();
const StemModelInfo* findStemModel(const std::string& id);
bool aiSeparationAvailable();   // mit ONNX Runtime gebaut?
// Modell auf Stereo-Audio (44,1 kHz, verschachtelt) anwenden → Stem.
bool runStemModel(const StemModelInfo& model, const std::string& modelPath, const std::vector<float>& stereo44k,
                  std::vector<float>& stem, bool denoise = false, const std::function<void(double)>& progress = {},
                  const std::atomic<bool>* cancel = nullptr, std::string* error = nullptr);
// HTDemucs v4 (4 Quellen in einem Durchgang): sources = Schlagzeug, Bass,
// Rest (andere Instrumente), Gesang – Stereo verschachtelt, 44,1 kHz.
bool runDemucs(const std::string& modelPath, const std::vector<float>& stereo44k, std::vector<float> (&sources)[4],
               const std::function<void(double)>& progress = {}, const std::atomic<bool>* cancel = nullptr,
               std::string* error = nullptr);
// Datei mit HTDemucs trennen; leere Pfade werden übersprungen
SeparationResult separateStemsDemucs(const std::string& input, const std::string& modelPath, const std::string& vocalsPath,
                                     const std::string& drumsPath, const std::string& bassPath, const std::string& otherPath,
                                     const std::string& instrumentalPath = {}, const std::function<void(double)>& progress = {},
                                     const std::atomic<bool>* cancel = nullptr);
namespace demucs {
// Für Tests: STFT/iSTFT genau wie HTDemucs._spec/_ispec (ein Kanal)
void spec(const float* x, std::size_t n, std::vector<std::complex<float>>& out);
void ispec(const std::vector<std::complex<float>>& z, int frames, std::size_t n, std::vector<float>& out);
}  // namespace demucs
struct StemJob {
    const StemModelInfo* model = nullptr;
    std::string modelPath;
    std::string outputPath;
};
// Datei trennen: jeder Job schreibt einen Stem als WAV, restPath bekommt den
// Rest (Original minus alle Stems, z. B. „Instrumental“).
SeparationResult separateStemsAi(const std::string& input, const std::vector<StemJob>& jobs, const std::string& restPath,
                                 bool denoise = false, const std::function<void(double)>& progress = {},
                                 const std::atomic<bool>* cancel = nullptr);

// Eingebaute Stem-Engine ohne KI (sofort, kein Download): Gesang über das
// Stereobild, Schlagzeug/Tonales per HPSS, Bass = tonal unter ~120 Hz.
SeparationResult separateStemsDsp(const std::string& input, const std::string& vocalsPath, const std::string& drumsPath,
                                  const std::string& bassPath, const std::string& instPath,
                                  const std::function<void(double)>& progress = {},
                                  const std::atomic<bool>* cancel = nullptr);
bool splitHarmonicPercussive(const std::vector<float>& stereo, int sampleRate, std::vector<float>& drums,
                             std::vector<float>& bass, const std::function<void(double)>& progress = {},
                             const std::atomic<bool>* cancel = nullptr);

// Für Tests: arbeitet auf Stereo-Samples im Speicher.
SeparationResult separateVocalsBuffer(const std::vector<float>& stereo, int sampleRate,
                                      std::vector<float>& vocals, std::vector<float>& instrumental,
                                      const std::function<void(double)>& progress = {},
                                      const std::atomic<bool>* cancel = nullptr);

// Spielt Noten live (Computer- oder MIDI-Tastatur). Thread-sicher: Noten
// kommen aus der Oberfläche oder dem MIDI-Thread, gerendert wird im
// Audio-Thread.
class LiveSynth {
public:
    void setSampleRate(int rate) { m_rate = rate; }
    int sampleRate() const { return m_rate; }
    void noteOn(int pitch, double velocity, InstrumentType type);
    void noteOff(int pitch);
    void allNotesOff();
    int activeVoices();
    // Addiert nichts, sondern schreibt (überschreibt) Stereo-Float.
    void render(float* interleaved, std::size_t frames);

private:
    struct Voice {
        int pitch;
        double velocity;
        InstrumentType type;
        std::int64_t pos = 0;     // Samples seit dem Anschlag
        std::int64_t held = -1;   // Haltedauer, -1 solange gedrückt
    };
    std::mutex m_mutex;
    std::vector<Voice> m_voices;
    std::vector<float> m_mono;
    int m_rate = 48000;
};

// Klangerzeuger der Instrumentspuren (zustandslos, damit jede Stelle der
// Timeline direkt berechnet werden kann).
namespace synth {
// Addiert eine Note ab Sample `from` (relativ zum Notenanfang) in `out`.
// held: Dauer bis zum Loslassen in Samples.
void renderNote(InstrumentType type, int pitch, double velocity, std::int64_t held,
                std::int64_t from, float* out, std::size_t frames, int sampleRate);
// Wie lange eine Note nach dem Loslassen noch klingt (Sekunden).
double releaseTime(InstrumentType type);
}  // namespace synth

}  // namespace loggx
