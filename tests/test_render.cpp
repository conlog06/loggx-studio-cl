#include <cstdlib>
#include <fstream>
// End-to-End-Test der Medien- und Render-Engine. Erzeugt sein Testmaterial
// selbst (kein ffmpeg-Programm nötig): vier Sekunden Video, jede Sekunde
// eine andere Farbe, dazu ein 440-Hz-Ton.
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}
#include "loggx/engine/Engine.h"

using namespace loggx;
namespace fs = std::filesystem;

namespace {

constexpr int kW = 320, kH = 180, kFps = 25, kRate = 48000;
constexpr double kPi = 3.14159265358979323846;

struct Rgb {
    int r, g, b;
};
const Rgb kColors[4] = {{220, 30, 30}, {30, 200, 30}, {30, 30, 220}, {235, 235, 235}};

bool makeSource(const std::string& path) {
    ExportSettings s;
    s.path = path;
    s.width = kW;
    s.height = kH;
    s.fpsNum = kFps;
    s.sampleRate = kRate;
    Exporter e;
    std::string error;
    if (!e.open(s, &error)) {
        std::fprintf(stderr, "Exporter: %s\n", error.c_str());
        return false;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(kW) * kH * 4);
    std::vector<float> audio(static_cast<std::size_t>(kRate / kFps) * 2);
    std::int64_t sample = 0;
    for (int i = 0; i < 4 * kFps; ++i) {
        const Rgb c = kColors[i / kFps];
        for (std::size_t p = 0; p < image.size(); p += 4) {
            image[p] = static_cast<std::uint8_t>(c.r);
            image[p + 1] = static_cast<std::uint8_t>(c.g);
            image[p + 2] = static_cast<std::uint8_t>(c.b);
            image[p + 3] = 255;
        }
        if (!e.writeVideoFrame(image.data())) return false;
        for (std::size_t n = 0; n < audio.size() / 2; ++n, ++sample) {
            const float v = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * sample / kRate));
            audio[n * 2] = audio[n * 2 + 1] = v;
        }
        if (!e.writeAudio(audio.data(), audio.size() / 2)) return false;
    }
    return e.finish(&error);
}

// ProRes 422 HQ / 4444 in MOV (Schnitt-Master): öffnen, schreiben, wieder lesen
void testProRes(const fs::path& dir) {
    for (auto codec : {ExportSettings::Codec::ProRes422HQ, ExportSettings::Codec::ProRes4444}) {
        ExportSettings s;
        s.path = (dir / (codec == ExportSettings::Codec::ProRes4444 ? "p4444.mov" : "p422.mov")).string();
        s.width = kW;
        s.height = kH;
        s.fpsNum = kFps;
        s.sampleRate = kRate;
        s.codec = codec;
        Exporter e;
        std::string error;
        CHECK(e.open(s, &error));
        if (!error.empty()) std::fprintf(stderr, "ProRes: %s\n", error.c_str());
        CHECK(e.videoEncoderName() == "prores_ks");
        std::vector<std::uint8_t> image(static_cast<std::size_t>(kW) * kH * 4, 128);
        std::vector<float> audio(static_cast<std::size_t>(kRate / kFps) * 2, 0.1f);
        for (int i = 0; i < kFps; ++i) {
            CHECK(e.writeVideoFrame(image.data()));
            CHECK(e.writeAudio(audio.data(), audio.size() / 2));
        }
        CHECK(e.finish(&error));
        MediaAsset a;
        CHECK(probeMedia(s.path, a));
        CHECK(a.hasVideo && a.hasAudio && a.width == kW && a.height == kH);
    }
}

// Multicam: drei Aufnahmen desselben Tons, zu verschiedenen Zeiten gestartet
void testAudioSync(const fs::path& dir) {
    const int rate = 48000;
    const double total = 40.0;
    std::vector<float> src(static_cast<std::size_t>(total * rate));
    std::uint32_t seed = 7;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.0; };
    for (double t = 0.2; t < total; t += 0.15 + rnd() * 0.5) {   // Schläge/Silben in zufälligem Abstand
        const double amp = 0.2 + rnd() * 0.6, f = 150 + rnd() * 900;
        for (int k = 0; k < rate / 8; ++k) {
            const std::size_t i = static_cast<std::size_t>(t * rate) + k;
            if (i < src.size()) src[i] += static_cast<float>(amp * std::exp(-k / (rate * 0.03)) * std::sin(2 * 3.14159265 * f * k / rate));
        }
    }
    auto write = [&](const std::string& name, double startAt, double len, float noise) {
        ExportSettings s;
        s.path = (dir / name).string();
        s.video = false;
        s.sampleRate = rate;
        Exporter e;
        std::string error;
        CHECK(e.open(s, &error));
        std::vector<float> st(static_cast<std::size_t>(len * rate) * 2);
        for (std::size_t i = 0; i < st.size() / 2; ++i) {
            const long j = static_cast<long>(i) + static_cast<long>(startAt * rate);
            const float v = (j >= 0 && j < static_cast<long>(src.size()) ? src[static_cast<std::size_t>(j)] * 0.8f : 0.0f) + noise * static_cast<float>(rnd() - 0.5);
            st[i * 2] = st[i * 2 + 1] = v;
        }
        CHECK(e.writeAudio(st.data(), st.size() / 2));
        CHECK(e.finish(&error));
        return s.path;
    };
    const std::string a = write("kamera1.wav", 5.0, 30.0, 0.01f);
    const std::string b = write("kamera2.wav", 5.0 + 3.217, 25.0, 0.03f);   // startet 3,217 s später
    const std::string c = write("kamera3.wav", 5.0 - 1.5, 28.0, 0.05f);     // startet 1,5 s früher
    const auto r = syncByAudio({a, b, c});
    CHECK(r.size() == 3 && r[0].ok && r[1].ok && r[2].ok);
    std::printf("Multicam-Sync: %+.4f s (Güte %.2f), %+.4f s (Güte %.2f)\n", r[1].offset / 1e6, r[1].confidence, r[2].offset / 1e6, r[2].confidence);
    CHECK(std::abs(r[1].offset - 3'217'000) < 2'000);   // < 2 ms
    CHECK(std::abs(r[2].offset + 1'500'000) < 2'000);
}

// RAW-Foto: Endungen, Entwicklung (Beispieldatei über LOGGX_TEST_RAW)
void testRaw(const fs::path& dir) {
    CHECK(isRawPhoto("/x/IMG_0001.CR2") && isRawPhoto("a.nef") && isRawPhoto("b.dng") && !isRawPhoto("c.jpg"));
    // Kaputte RAW-Datei: verständlicher Fehler statt Absturz
    const fs::path bad = dir / "kaputt.nef";
    std::ofstream(bad) << "kein raw";
    MediaAsset a;
    std::string error;
    CHECK(!probeMedia(bad.string(), a, &error) && !error.empty());
    const char* sample = std::getenv("LOGGX_TEST_RAW");
    if (!sample || !rawSupported()) {
        std::printf("RAW: %s\n", rawSupported() ? "LibRaw da (keine Beispieldatei)" : "ohne LibRaw gebaut");
        return;
    }
    setRawCacheDir((dir / "raw").string());
    CHECK(probeMedia(sample, a, &error));
    CHECK(a.isStill && a.width > 1000 && a.sourcePath == sample);
    VideoReader r;
    std::vector<std::uint8_t> px;
    CHECK(r.open(a.path) && r.frameAt(0, 160, 120, px));
    double mean = 0;
    for (std::size_t i = 0; i < px.size(); i += 4) mean += px[i] + px[i + 1] + px[i + 2];
    mean /= px.size() / 4 * 3;
    std::printf("RAW: %s → %dx%d, Helligkeit %.0f\n", a.name.c_str(), a.width, a.height, mean);
    CHECK(mean > 15 && mean < 240);
    // zweiter Import kommt aus dem Zwischenspeicher
    MediaAsset b;
    CHECK(probeMedia(sample, b, &error) && b.path == a.path);
}

// AV1: SVT-AV1/libaom/Grafikkarte – übersprungen, wenn kein Encoder da ist
void testAv1(const fs::path& dir) {
    ExportSettings s;
    s.path = (dir / "av1.mp4").string();
    s.width = kW;
    s.height = kH;
    s.fpsNum = kFps;
    s.sampleRate = kRate;
    s.codec = ExportSettings::Codec::AV1;
    Exporter e;
    std::string error;
    if (!e.open(s, &error)) {
        std::printf("AV1 übersprungen: %s\n", error.c_str());
        return;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(kW) * kH * 4, 128);
    std::vector<float> audio(static_cast<std::size_t>(kRate / kFps) * 2, 0.0f);
    for (int i = 0; i < 10; ++i) {
        CHECK(e.writeVideoFrame(image.data()));
        CHECK(e.writeAudio(audio.data(), audio.size() / 2));
    }
    CHECK(e.finish(&error));
    MediaAsset a;
    CHECK(probeMedia(s.path, a, &error));
    CHECK(a.hasVideo && a.width == kW);
    std::printf("AV1: %s\n", e.videoEncoderName().c_str());
}

// HDR (HLG): H.265 Main 10, BT.2020, Transfer ARIB STD-B67 im Container
void testHdr(const fs::path& dir) {
    ExportSettings s;
    s.path = (dir / "hdr.mp4").string();
    s.width = kW;
    s.height = kH;
    s.fpsNum = kFps;
    s.sampleRate = kRate;
    s.codec = ExportSettings::Codec::H265;
    s.hdr = true;
    Exporter e;
    std::string error;
    if (!e.open(s, &error)) {
        std::printf("HDR übersprungen: %s\n", error.c_str());
        return;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(kW) * kH * 4, 255);   // SDR-Weiß
    std::vector<float> audio(static_cast<std::size_t>(kRate / kFps) * 2, 0.0f);
    for (int i = 0; i < 10; ++i) {
        CHECK(e.writeVideoFrame(image.data()));
        CHECK(e.writeAudio(audio.data(), audio.size() / 2));
    }
    CHECK(e.finish(&error));
    AVFormatContext* fmt = nullptr;
    CHECK(avformat_open_input(&fmt, s.path.c_str(), nullptr, nullptr) == 0);
    avformat_find_stream_info(fmt, nullptr);
    bool found = false;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const AVCodecParameters* p = fmt->streams[i]->codecpar;
        if (p->codec_type != AVMEDIA_TYPE_VIDEO) continue;
        found = true;
        CHECK(p->color_trc == AVCOL_TRC_ARIB_STD_B67);
        CHECK(p->color_primaries == AVCOL_PRI_BT2020);
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(p->format));
        CHECK(d && d->comp[0].depth == 10);
        std::printf("HDR: %s, %s, %s\n", e.videoEncoderName().c_str(), d ? d->name : "?", av_color_transfer_name(p->color_trc));
    }
    CHECK(found);
    avformat_close_input(&fmt);
    // H.264 + HDR wird abgelehnt
    ExportSettings h264 = s;
    h264.codec = ExportSettings::Codec::H264;
    h264.path = (dir / "hdr264.mp4").string();
    Exporter e2;
    CHECK(!e2.open(h264, &error));
}

// HDR-Material lesen: HLG-Datei in SDR (Tone-Mapping) und HLG (durchgereicht)
void testHdrSources(const fs::path& dir) {
    // Farbfunktionen: SDR-Weiß ↔ 75 % HLG, Schwarz bleibt Schwarz
    std::uint8_t px[8] = {255, 255, 255, 255, 0, 0, 0, 128};
    sdrToHlg(px, 2);
    std::printf("SDR-Weiß → HLG %d, Schwarz → %d, Alpha %d\n", px[0], px[4], px[7]);
    CHECK(std::abs(px[0] - 191) <= 2 && px[1] == px[0] && px[4] == 0 && px[7] == 128);
    hlgToSdr(px, 2);
    std::printf("… zurück nach SDR: %d\n", px[0]);
    CHECK(px[0] >= 240 && px[0] <= 252 && px[4] == 0);
    // HDR-Datei: links HLG 100 % (Spitzlicht), rechts 75 % (SDR-Weiß), Bilder schon HLG
    ExportSettings s;
    s.path = (dir / "hlg_src.mp4").string();
    s.width = kW;
    s.height = kH;
    s.fpsNum = kFps;
    s.sampleRate = kRate;
    s.codec = ExportSettings::Codec::H265;
    s.hdr = true;
    s.inputHlg = true;
    s.audio = false;
    Exporter e;
    std::string error;
    if (!e.open(s, &error)) {
        std::printf("HDR-Quellen übersprungen: %s\n", error.c_str());
        return;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(kW) * kH * 4, 255);
    for (int y = 0; y < kH; ++y)
        for (int x = kW / 2; x < kW; ++x)
            for (int k = 0; k < 3; ++k) image[(static_cast<std::size_t>(y) * kW + x) * 4 + static_cast<std::size_t>(k)] = 191;
    for (int i = 0; i < 6; ++i) CHECK(e.writeVideoFrame(image.data()));
    CHECK(e.finish(&error));
    MediaAsset a;
    CHECK(probeMedia(s.path, a) && a.hdr == "HLG");
    VideoReader r;
    CHECK(r.open(s.path) && r.hdrTransfer() == "HLG");
    std::vector<std::uint8_t> out;
    const int w = kW / 4, h = kH / 4;
    auto at = [&](int x) { return static_cast<int>(out[(static_cast<std::size_t>(h / 2) * w + x) * 4 + 1]); };
    CHECK(r.frameAt(0, w, h, out));
    std::printf("HDR → SDR: Spitzlicht %d, SDR-Weiß %d\n", at(w / 8), at(w * 7 / 8));
    CHECK(at(w / 8) >= 250 && at(w * 7 / 8) >= 236 && at(w * 7 / 8) <= 252 && at(w / 8) > at(w * 7 / 8));
    r.setColorTarget(ColorTarget::Hlg);
    CHECK(r.frameAt(0, w, h, out));
    std::printf("HDR → HLG: Spitzlicht %d, SDR-Weiß %d\n", at(w / 8), at(w * 7 / 8));
    CHECK(std::abs(at(w / 8) - 255) <= 4 && std::abs(at(w * 7 / 8) - 191) <= 4);
    // HDR-Projekt als SDR (H.264) ausgeben: wird umgerechnet, nicht flau
    ExportSettings sdr = s;
    sdr.path = (dir / "hlg_to_sdr.mp4").string();
    sdr.codec = ExportSettings::Codec::H264;
    sdr.hdr = false;
    Exporter e2;
    CHECK(e2.open(sdr, &error));
    for (int i = 0; i < 3; ++i) CHECK(e2.writeVideoFrame(image.data()));
    CHECK(e2.finish(&error));
    VideoReader r2;
    CHECK(r2.open(sdr.path) && r2.frameAt(0, w, h, out) && r2.hdrTransfer().empty());
    std::printf("HDR-Projekt → SDR-Datei: Spitzlicht %d, SDR-Weiß %d\n", at(w / 8), at(w * 7 / 8));
    CHECK(at(w / 8) >= 245 && at(w * 7 / 8) >= 232);
}

// Proxy: kleine Kopie mit gleichem Bild, Compositor nutzt sie nur in der Vorschau
void testProxy(const fs::path& dir) {
    const std::string src = (dir / "proxy_src.mp4").string(), px = (dir / "proxy.mp4").string();
    if (!makeSource(src)) return;
    double last = 0;
    std::string error;
    CHECK(makeProxy(src, px, 90, [&](double p) { last = p; }, nullptr, &error));
    MediaAsset a, b;
    CHECK(probeMedia(src, a) && probeMedia(px, b));
    std::printf("Proxy: %dx%d → %dx%d, %.2f s → %.2f s %s\n", a.width, a.height, b.width, b.height, a.duration / 1e6, b.duration / 1e6, error.c_str());
    CHECK(b.height == 90 && std::abs(static_cast<double>(b.duration - a.duration)) < 100'000 && !b.hasAudio && last > 0.8);
    // gleiche Farbe an derselben Stelle (Sekunde 5 = grün)
    VideoReader r;
    std::vector<std::uint8_t> p1, p2;
    CHECK(r.open(px) && r.frameAt(5'500'000, 16, 9, p1));
    VideoReader o;
    CHECK(o.open(src) && o.frameAt(5'500'000, 16, 9, p2));
    if (!p1.empty() && !p2.empty()) CHECK(std::abs(p1[1] - p2[1]) < 20 && std::abs(p1[0] - p2[0]) < 20);
}

// Strukturiertes Bild, um (dx, dy) Pixel verschoben und um r gedreht
void texture(std::vector<std::uint8_t>& px, int w, int h, double dx, double dy, double r) {
    px.resize(static_cast<std::size_t>(w) * h * 4);
    const double c = std::cos(-r), s = std::sin(-r);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double ax = x - w / 2.0 - dx, ay = y - h / 2.0 - dy;
            const double u = c * ax - s * ay, v = s * ax + c * ay;
            const double n = std::sin(u * 0.11) * std::cos(v * 0.13) + 0.6 * std::sin(u * 0.043 + v * 0.071) + 0.5 * std::cos(u * 0.19 - v * 0.09);
            std::uint8_t* p = &px[(static_cast<std::size_t>(y) * w + x) * 4];
            p[0] = static_cast<std::uint8_t>(std::clamp(128 + 55 * n, 0.0, 255.0));
            p[1] = static_cast<std::uint8_t>(std::clamp(120 + 50 * n, 0.0, 255.0));
            p[2] = static_cast<std::uint8_t>(std::clamp(140 - 45 * n, 0.0, 255.0));
            p[3] = 255;
        }
}

// Stabilisieren, Tempo-Rampe, Zwischenbilder
void testMotion(const fs::path& dir) {
    const int W = 640, H = 360, F = 30;
    auto write = [&](const std::string& path, int frames, auto fill) {
        ExportSettings s;
        s.path = path;
        s.width = W;
        s.height = H;
        s.fpsNum = F;
        s.quality = 3;
        Exporter e;
        if (!e.open(s)) return false;
        std::vector<std::uint8_t> px;
        std::vector<float> au(static_cast<std::size_t>(s.sampleRate / F) * 2);
        std::int64_t n = 0;
        for (int i = 0; i < frames; ++i) {
            if (!fill(i, px) || !e.writeVideoFrame(px.data())) return false;
            for (std::size_t k = 0; k < au.size() / 2; ++k, ++n) au[k * 2] = au[k * 2 + 1] = 0.3f * static_cast<float>(std::sin(n * 0.0576));
            if (!e.writeAudio(au.data(), au.size() / 2)) return false;
        }
        return e.finish();
    };
    // Schwenk nach rechts mit Zittern
    const std::string src = (dir / "wackel.mp4").string(), out = (dir / "ruhig.mp4").string();
    CHECK(write(src, 90, [&](int i, std::vector<std::uint8_t>& px) {
        texture(px, W, H, -1.0 * i + 6 * std::sin(i * 1.9) + 4 * std::sin(i * 0.9), 5 * std::cos(i * 2.3), 0.01 * std::sin(i * 1.4));
        return true;
    }));
    auto p = std::make_shared<Project>(Project::createDefault());
    p->width = W;
    p->height = H;
    MediaAsset a;
    CHECK(probeMedia(src, a));
    const std::string asset = p->addAsset(a), id = p->addClip(p->tracks[1].id, asset, 0);
    CHECK(!id.empty());
    const StabilizeResult r = stabilizeClip(*p, id, 1);
    std::printf("Stabilisieren: %zu Bilder, Zoom %.3f, Zittern %.5f → %.5f (Rechnung) %s\n", r.stab.frames.size(), r.stab.zoom, r.shakeBefore, r.shakeAfter, r.error.c_str());
    CHECK(r.ok && r.stab.frames.size() >= 88 && r.stab.zoom <= 1.19);
    p->findClip(id)->stab = r.stab;
    // Fertiges Bild messen
    Compositor comp;
    comp.setProject(p);
    CHECK(write(out, 90, [&](int i, std::vector<std::uint8_t>& px) {
        comp.render(static_cast<TimeUs>((i + 0.5) * 1e6 / F), W, H, px);
        return true;
    }));
    Project q = Project::createDefault();
    MediaAsset b;
    CHECK(probeMedia(out, b));
    const std::string id2 = q.addClip(q.tracks[1].id, q.addAsset(b), 0);
    const StabilizeResult m = stabilizeClip(q, id2, 1);
    std::printf("… im fertigen Bild gemessen: %.5f → %.5f\n", r.shakeBefore, m.shakeBefore);
    CHECK(m.shakeBefore < r.shakeBefore * 0.15);
    // keine schwarzen Ränder
    std::vector<std::uint8_t> px;
    int dark = 0;
    for (int i = 0; i < 90; i += 7) {
        comp.render(static_cast<TimeUs>((i + 0.5) * 1e6 / F), W, H, px);
        for (int k : {0, W - 1, (H - 1) * W, H * W - 1}) dark += px[static_cast<std::size_t>(k) * 4 + 2] < 30 ? 1 : 0;
    }
    CHECK(dark == 0);
    // Projektdatei
    Project loaded;
    std::string error;
    CHECK(Project::fromJson(p->toJson(), {}, loaded, &error));
    CHECK(loaded.findClip(id) && loaded.findClip(id)->stab.frames.size() == r.stab.frames.size());

    // Zwischenbild: 9 Pixel Bewegung, Mitte muss der echten Mitte ähneln (Überblenden nicht)
    std::vector<std::uint8_t> f0, f1, mid, got;
    texture(f0, W, H, 0, 0, 0);
    texture(f1, W, H, 9, 4, 0);
    texture(mid, W, H, 4.5, 2, 0);
    FrameInterpolator fi;
    fi.setPair(f0, f1, W, H);
    fi.render(0.5, got);
    double eFlow = 0, eBlend = 0;
    for (int y = 20; y < H - 20; ++y)
        for (int x = 20; x < W - 20; ++x) {
            const std::size_t k = (static_cast<std::size_t>(y) * W + x) * 4;
            eFlow += std::abs(got[k] - mid[k]);
            eBlend += std::abs((f0[k] + f1[k]) / 2 - mid[k]);
        }
    const double cnt = (W - 40.0) * (H - 40.0);
    std::printf("Zwischenbild: Fehler %.2f, Überblendung %.2f\n", eFlow / cnt, eBlend / cnt);
    CHECK(eFlow < eBlend * 0.25);

    // Zusammengefasster Clip: Bild und Ton wie vorher
    {
        auto g = std::make_shared<Project>(*p);
        g->findClip(id)->scale = 0.6;   // Rand bleibt frei
        std::vector<std::uint8_t> b1, b2;
        std::vector<float> s1(4800 * 2), s2(4800 * 2);
        Compositor cc;
        cc.setProject(g);
        cc.render(1'010'000, W, H, b1);
        AudioMixer am;
        am.setProject(g);
        for (int k = 0; k < 4; ++k) am.render(k * 4800, s1.data(), 4800);
        auto g2 = std::make_shared<Project>(*g);
        CHECK(!g2->groupClips({id}, "G").empty());
        cc.setProject(g2);
        cc.render(1'010'000, W, H, b2);
        am.setProject(g2);
        for (int k = 0; k < 4; ++k) am.render(k * 4800, s2.data(), 4800);
        double diff = 0, sd = 0, se = 0;
        for (std::size_t k = 0; k < b1.size(); ++k) diff += std::abs(b1[k] - b2[k]);
        for (std::size_t k = 0; k < s1.size(); ++k) sd += std::abs(s1[k] - s2[k]), se += std::abs(s1[k]);
        std::printf("Gruppe: Bildunterschied %.3f, Tonunterschied %.4f von %.1f\n", diff / static_cast<double>(b1.size()), sd, se);
        CHECK(diff / static_cast<double>(b1.size()) < 0.6 && se > 10 && sd < se * 0.01);
    }
    // Tempo-Rampe: Quellbereich bleibt, Umkehrung passt, Ton läuft durch
    const TimeUs before = p->findClip(id)->sourceEnd();
    CHECK(p->setSpeedRamp(id, 1, 0.25));
    Clip* c = p->findClip(id);
    std::printf("Rampe: %.2f s, Quelle bis %.3f s (vorher %.3f), Tempo Mitte %.2f\n", c->duration / 1e6, c->sourceEnd() / 1e6, before / 1e6, c->speedAt(c->duration / 2));
    CHECK(std::abs(c->sourceEnd() - before) < 2000 && std::abs(c->speedAt(c->duration / 2) - 0.25) < 1e-6);
    for (TimeUs t : {TimeUs{100'000}, c->duration / 3, c->duration * 9 / 10}) CHECK(std::abs(c->timelineTime(c->sourceTime(t)) - t) < 50);
    c->smoothSlow = true;
    comp.setProject(p);
    comp.render(c->duration / 2, W, H, px);
    CHECK(px[2] > 30);
    const std::string right = p->splitClip(id, c->duration / 2);
    CHECK(!right.empty() && std::abs(p->findClip(right)->sourceEnd() - before) < 3000);
    AudioMixer mix;
    mix.setProject(std::make_shared<Project>(*p));
    std::vector<float> au(4800 * 2);
    double rms = 0;
    for (int i = 0; i < 20; ++i) {
        mix.render(i * 4800, au.data(), 4800);
        if (i > 2) for (float v : au) rms += v * v;
    }
    if (AudioMixer::hasStretcher()) CHECK(std::sqrt(rms / (17 * 9600)) > 0.1);
}

// HLS: zwei TS-Segmente + Liste → MP4 ohne Neukodieren
void testHls(const fs::path& dir) {
    const fs::path hls = dir / "hls";
    fs::create_directories(hls);
    for (int seg = 0; seg < 2; ++seg)
        if (!makeSource((hls / ("seg" + std::to_string(seg) + ".ts")).string())) {
            std::printf("HLS übersprungen: TS nicht schreibbar\n");
            return;
        }
    {
        std::ofstream o(hls / "index.m3u8");
        o << "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
             "#EXTINF:4.0,\nseg0.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:4.0,\nseg1.ts\n#EXT-X-ENDLIST\n";
    }
    const std::string list = (hls / "index.m3u8").string(), mp4 = (dir / "hls.mp4").string();
    CHECK(isHlsSource(list));
    CHECK(isHlsSource("https://example.com/live/master.m3u8?token=1"));
    CHECK(!isHlsSource((dir / "nicht.mp4").string()));
    double last = -1;
    const RemuxResult r = remuxToMp4(list, mp4, [&](double p) { last = p; });
    std::printf("HLS → MP4: ok=%d, %.2f s, live=%d %s\n", r.ok ? 1 : 0, r.seconds, r.live ? 1 : 0, r.error.c_str());
    CHECK(r.ok && !r.live && r.seconds > 7.0 && last > 0.9);
    MediaAsset a;
    CHECK(probeMedia(mp4, a));
    CHECK(a.hasVideo && a.hasAudio && std::abs(static_cast<double>(a.duration) / 1e6 - 8.0) < 0.3);
    // Bild aus dem zweiten Segment (Sekunde 5 = grün)
    VideoReader vr;
    std::vector<std::uint8_t> px;
    CHECK(vr.open(mp4) && vr.frameAt(5'500'000, 32, 18, px));
    if (!px.empty()) CHECK(px[1] > 150 && px[0] < 80);
}

// Masken-Tracking: ein strukturiertes Quadrat wandert nach rechts unten
void testMaskTracking(const fs::path& dir) {
    const int w = 320, h = 180, fps = 25, frames = 40;
    ExportSettings s;
    s.path = (dir / "bewegung.mp4").string();
    s.width = w;
    s.height = h;
    s.fpsNum = fps;
    s.sampleRate = kRate;
    s.audio = false;
    s.quality = 3;
    Exporter e;
    std::string error;
    CHECK(e.open(s, &error));
    std::vector<std::uint8_t> img(static_cast<std::size_t>(w) * h * 4);
    auto posAt = [&](int f) { return std::pair<double, double>{60.0 + f * 3.0, 50.0 + f * 1.5}; };
    for (int f = 0; f < frames; ++f) {
        const auto [ox, oy] = posAt(f);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                std::uint8_t* p = &img[(static_cast<std::size_t>(y) * w + x) * 4];
                const double lx = x - ox, ly = y - oy;
                std::uint8_t v = 40;
                if (std::abs(lx) < 18 && std::abs(ly) < 18) v = ((static_cast<int>(lx + 18) / 6 + static_cast<int>(ly + 18) / 6) % 2) ? 230 : 90;
                p[0] = p[1] = p[2] = v;
                p[3] = 255;
            }
        CHECK(e.writeVideoFrame(img.data()));
    }
    CHECK(e.finish(&error));
    MediaAsset asset;
    CHECK(probeMedia(s.path, asset, &error));
    Project project = Project::createDefault();
    project.width = w;
    project.height = h;
    project.fpsNum = fps;
    const std::string assetId = project.addAsset(asset);
    const std::string clipId = project.addClip(project.tracks[1].id, assetId, 0);
    Clip* clip = project.findClip(clipId);
    CHECK(clip != nullptr);
    clip->mask.shape = MaskShape::Ellipse;
    clip->mask.cx = posAt(0).first / w;
    clip->mask.cy = posAt(0).second / h;
    clip->mask.w = 40.0 / w;
    clip->mask.h = 40.0 / h;
    const MaskTrackResult r = trackMask(project, clipId, 0);
    if (!r.error.empty()) std::fprintf(stderr, "Tracking: %s\n", r.error.c_str());
    CHECK(r.error.empty() && r.frames >= frames - 3);
    CHECK(!r.x.empty() && r.x.size() == r.y.size());
    double maxErr = 0;
    for (std::size_t i = 0; i < r.x.size(); ++i) {
        const int f = static_cast<int>(std::lround(r.x[i].t / 1e6 * fps));
        const auto [ex, ey] = posAt(f);
        maxErr = std::max(maxErr, std::hypot(r.x[i].value * w - ex, r.y[i].value * h - ey));
    }
    std::printf("Masken-Tracking: %d Bilder, max. Abweichung %.1f px\n", r.frames, maxErr);
    CHECK(maxErr < 5.0);
}

// AV1 (z. B. YouTube-Downloads) muss ein Bild liefern – über dav1d
void testAv1() {
    const std::string path = std::string(LOGGX_TEST_DATA) + "/av1-rot.mp4";
    MediaAsset a;
    CHECK(probeMedia(path, a));
    CHECK(a.hasVideo && a.videoCodec == "av1");
    VideoReader r;
    std::string error;
    CHECK(r.open(path, &error));
    std::vector<std::uint8_t> img;
    CHECK(r.frameAt(500000, 32, 18, img));
    CHECK(!img.empty() && img[0] > 200 && img[1] < 60 && img[2] < 60);   // rot
    std::printf("AV1: Bild dekodiert (%s)\n", error.c_str());
}

// Auto-Reframe 16:9 → 9:16: ein Objekt läuft von links nach rechts
// Hardware-Dekodierung: gleiches Bild wie Software (Mac: VideoToolbox, Windows: D3D11VA).
// Ohne Hardware greift der Software-Rückfall – auch das muss Bilder liefern.
void testHardwareDecode(const fs::path& dir) {
    const int w = 1280, h = 720;
    for (int codec = 0; codec < 2; ++codec) {
        ExportSettings s;
        s.path = (dir / (codec ? "hw265.mp4" : "hw264.mp4")).string();
        s.width = w;
        s.height = h;
        s.fpsNum = 25;
        s.audio = false;
        s.quality = 3;
        s.codec = codec ? ExportSettings::Codec::H265 : ExportSettings::Codec::H264;
        Exporter e;
        std::string error;
        if (!e.open(s, &error)) continue;   // H.265-Encoder fehlt: überspringen
        std::vector<std::uint8_t> img(static_cast<std::size_t>(w) * h * 4);
        for (int f = 0; f < 25; ++f) {
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    std::uint8_t* p = &img[(static_cast<std::size_t>(y) * w + x) * 4];
                    p[0] = static_cast<std::uint8_t>((x + f * 8) % 256);
                    p[1] = static_cast<std::uint8_t>(y * 255 / h);
                    p[2] = static_cast<std::uint8_t>(((x / 64 + y / 64) % 2) * 200 + 20);
                    p[3] = 255;
                }
            CHECK(e.writeVideoFrame(img.data()));
        }
        CHECK(e.finish(&error));
        std::vector<std::uint8_t> sw, hw;
        setHardwareDecoding(false);
        {
            VideoReader r;
            CHECK(r.open(s.path) && !r.hardwareAccelerated());
            CHECK(r.frameAt(500'000, 640, 360, sw));
        }
        setHardwareDecoding(true);
        VideoReader r;
        CHECK(r.open(s.path));
        CHECK(r.frameAt(500'000, 640, 360, hw));
        CHECK(r.frameAt(900'000, 640, 360, hw) && r.frameAt(100'000, 640, 360, hw) && r.frameAt(500'000, 640, 360, hw));   // vor und zurück
        double diff = 0;
        for (std::size_t i = 0; i < sw.size(); ++i) diff += std::abs(static_cast<int>(sw[i]) - static_cast<int>(hw[i]));
        diff /= static_cast<double>(sw.size());
        std::printf("Hardware-Dekodierung %s: %s (Gerät „%s“), Abweichung %.2f\n", codec ? "H.265" : "H.264",
                    r.hardwareAccelerated() ? "aktiv" : "Software", hardwareDecoderName().c_str(), diff);
        CHECK(diff < 3.0);
    }
}

void testAutoReframe(const fs::path& dir) {
    const int w = 320, h = 180, fps = 25, frames = 100;
    ExportSettings s;
    s.path = (dir / "reframe.mp4").string();
    s.width = w;
    s.height = h;
    s.fpsNum = fps;
    s.sampleRate = kRate;
    s.audio = false;
    s.quality = 3;
    Exporter e;
    std::string error;
    CHECK(e.open(s, &error));
    std::vector<std::uint8_t> img(static_cast<std::size_t>(w) * h * 4);
    for (int f = 0; f < frames; ++f) {
        const double ox = 40.0 + f * 2.4, oy = 90.0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                std::uint8_t* p = &img[(static_cast<std::size_t>(y) * w + x) * 4];
                const double lx = x - ox, ly = y - oy;
                std::uint8_t v = 50;
                if (std::abs(lx) < 16 && std::abs(ly) < 24) v = ((static_cast<int>(lx + 16) / 4 + static_cast<int>(ly + 24) / 4) % 2) ? 240 : 20;
                p[0] = p[1] = p[2] = v;
                p[3] = 255;
            }
        CHECK(e.writeVideoFrame(img.data()));
    }
    CHECK(e.finish(&error));
    MediaAsset asset;
    CHECK(probeMedia(s.path, asset, &error));
    Project project = Project::createDefault();
    const std::string assetId = project.addAsset(asset);
    const std::string clipId = project.addClip(project.tracks[1].id, assetId, 0);
    const ReframeResult r = autoReframe(project, clipId, 1080, 1920);
    CHECK(r.error.empty());
    CHECK(std::abs(r.scale - 16.0 / 9.0 * 16.0 / 9.0) < 0.05);   // 16:9 füllt 9:16
    CHECK(r.y.empty() && r.x.size() >= 3);
    const double maxX = (r.scale * 1.0 - 1.0) / 2.0;   // Grundbreite = Zielbreite
    std::printf("Auto-Reframe: Zoom %.2f, x %.3f → %.3f (Grenze %.3f), %zu Keyframes\n", r.scale, r.x.front().value, r.x.back().value, maxX, r.x.size());
    CHECK(r.x.front().value > 0.5 * maxX);    // Objekt links → Bild nach rechts schieben
    CHECK(r.x.back().value < -0.5 * maxX);    // Objekt rechts → nach links
    for (const Keyframe& k : r.x) CHECK(std::abs(k.value) <= maxX + 1e-9);
    // „Alles zeigen“: kein Zoom, nichts zu schwenken; „Ausgewogen“: halber Weg (geometrisch)
    const ReframeResult all = autoReframe(project, clipId, 1080, 1920, {}, 0.0);
    CHECK(all.scale == 1.0 && all.x.empty() && all.y.empty() && std::abs(all.fillScale - r.scale) < 1e-9);
    const ReframeResult mid = autoReframe(project, clipId, 1080, 1920, {}, 0.5);
    CHECK(std::abs(mid.scale - std::sqrt(r.scale)) < 1e-9 && mid.x.size() >= 3);
    for (const Keyframe& k : mid.x) CHECK(std::abs(k.value) <= (mid.scale - 1.0) / 2.0 + 1e-9);
    // Übernehmen: Hintergrund-Kopie auf eigener Spur darunter, stumm; zweimal = nur eine Kopie
    const std::size_t tracksBefore = project.tracks.size();
    applyReframe(project, clipId, all);
    applyReframe(project, clipId, all);
    CHECK(project.tracks.size() == tracksBefore + 1);
    int bgs = 0;
    for (const Track& t : project.tracks)
        for (const Clip& c : t.clips)
            if (c.bgOf == clipId) {
                ++bgs;
                CHECK(c.audioOff && c.fx.blur > 0 && c.scale > all.fillScale);
                CHECK(t.name == "Hintergrund" && &t == &project.tracks[2]);   // direkt unter Spur 1
            }
    CHECK(bgs == 1 && project.findClip(clipId)->scale == 1.0);
    // Wieder „Füllen“: Hintergrund verschwindet
    applyReframe(project, clipId, r);
    for (const Track& t : project.tracks)
        for (const Clip& c : t.clips) CHECK(c.bgOf.empty());
    // Bild: oben und unten im 9:16-Bild ist der Rand nicht schwarz (unscharfer Hintergrund)
    applyReframe(project, clipId, all);
    project.width = 108;
    project.height = 192;
    Compositor comp;
    comp.setProject(std::make_shared<Project>(project));
    std::vector<std::uint8_t> frame;
    comp.render(1'000'000, 108, 192, frame);
    const std::uint8_t* top = frame.data() + (static_cast<std::size_t>(10) * 108 + 54) * 4;
    CHECK(top[0] + top[1] + top[2] > 30);
}

// Welcher der vier Testfarben ein Pixel am nächsten kommt.
int nearestColor(const std::vector<std::uint8_t>& rgba, int w, int x, int y) {
    const std::uint8_t* p = rgba.data() + (static_cast<std::size_t>(y) * w + x) * 4;
    int best = -1;
    int bestDist = 1 << 30;   // int reicht: höchstens 3 * 255²
    for (int i = 0; i < 4; ++i) {
        const int dr = p[0] - kColors[i].r, dg = p[1] - kColors[i].g, db = p[2] - kColors[i].b;
        const int dist = dr * dr + dg * dg + db * db;
        if (dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    if (bestDist >= 3 * 60 * 60) {
        std::fprintf(stderr, "Pixel (%d,%d) = %d,%d,%d passt zu keiner Testfarbe\n", x, y, p[0],
                     p[1], p[2]);
        return -1;
    }
    return best;
}

bool isBlack(const std::vector<std::uint8_t>& rgba, int w, int x, int y) {
    const std::uint8_t* p = rgba.data() + (static_cast<std::size_t>(y) * w + x) * 4;
    return p[0] < 30 && p[1] < 30 && p[2] < 30;
}

double rms(const std::vector<float>& a) {
    double sum = 0;
    for (float v : a) sum += static_cast<double>(v) * v;
    return a.empty() ? 0 : std::sqrt(sum / static_cast<double>(a.size()));
}

// Frequenzschätzung über Nulldurchgänge des linken Kanals.
double frequency(const std::vector<float>& a) {
    int crossings = 0;
    for (std::size_t i = 2; i < a.size(); i += 2)
        if ((a[i - 2] < 0) != (a[i] < 0)) ++crossings;
    return crossings / 2.0 / (static_cast<double>(a.size() / 2) / kRate);
}

void run(const fs::path& dir) {
    const std::string source = (dir / "quelle.mp4").string();
    CHECK(makeSource(source));

    // --- Analyse
    MediaAsset asset;
    std::string error;
    CHECK(probeMedia(source, asset, &error));
    CHECK(asset.hasVideo && asset.hasAudio && !asset.isStill);
    CHECK(asset.width == kW && asset.height == kH);
    CHECK(std::abs(asset.duration - 4 * kSecond) < 150000);
    CHECK(std::abs(asset.fps - kFps) < 0.01);
    MediaAsset missing;
    CHECK(!probeMedia((dir / "fehlt.mp4").string(), missing, &error));

    // --- Video-Decoder: vorwärts, Sprung, rückwärts
    {
        VideoReader reader;
        CHECK(reader.open(source));
        std::vector<std::uint8_t> img;
        CHECK(reader.frameAt(500000, kW, kH, img) && nearestColor(img, kW, 10, 10) == 0);
        CHECK(reader.frameAt(2500000, kW, kH, img) && nearestColor(img, kW, 10, 10) == 2);
        CHECK(reader.frameAt(1500000, kW, kH, img) && nearestColor(img, kW, 10, 10) == 1);
        // Bildgenau an der Farbgrenze bei 1,0 s (Bild 25).
        CHECK(reader.frameAt(980000, kW, kH, img) && nearestColor(img, kW, 10, 10) == 0);
        CHECK(reader.frameAt(1000000, kW, kH, img) && nearestColor(img, kW, 10, 10) == 1);
        // Skalierung auf eine andere Größe.
        CHECK(reader.frameAt(3500000, 160, 90, img) && img.size() == 160u * 90 * 4 &&
              nearestColor(img, 160, 80, 45) == 3);
        // Hinter dem Ende bleibt das letzte Bild stehen.
        CHECK(reader.frameAt(60 * kSecond, kW, kH, img) && nearestColor(img, kW, 10, 10) == 3);
    }

    // --- Audio-Decoder
    {
        AudioReader reader;
        CHECK(reader.open(source, kRate));
        std::vector<float> buf(kRate);   // 0,5 s Stereo
        reader.seek(1 * kSecond);
        CHECK(reader.read(buf.data(), buf.size() / 2) == buf.size() / 2);
        CHECK(std::abs(rms(buf) - 0.3536) < 0.05);
        CHECK(std::abs(frequency(buf) - 440.0) < 10.0);
        // Bis zum Ende lesen: insgesamt rund 4 s, dann 0.
        reader.seek(0);
        std::size_t total = 0, got = 0;
        while ((got = reader.read(buf.data(), buf.size() / 2)) > 0) total += got;
        CHECK(std::abs(static_cast<double>(total) / kRate - 4.0) < 0.1);
    }

    // --- Projekt: Clip teilen, ersten Teil löschen -> Blau, dann Weiß
    Project project = Project::createDefault();
    project.width = kW;
    project.height = kH;
    project.fpsNum = kFps;
    project.sampleRate = kRate;
    const std::string assetId = project.addAsset(asset);
    const std::string track = project.tracks[1].id;   // Video 1
    const std::string first = project.addClip(track, assetId, 0);
    const std::string second = project.splitClip(first, 2 * kSecond);
    CHECK(!second.empty());
    CHECK(project.removeClip(first, true));
    // Der Container ist durch die AAC-Vorlaufzeit minimal länger als 4 s.
    CHECK(std::abs(project.duration() - 2 * kSecond) < 150000);
    CHECK(project.trimClipEnd(second, 2 * kSecond));
    CHECK(project.duration() == 2 * kSecond);

    {
        Compositor compositor;
        compositor.setProject(std::make_shared<const Project>(project));
        std::vector<std::uint8_t> img;
        compositor.render(500000, kW, kH, img);
        CHECK(nearestColor(img, kW, kW / 2, kH / 2) == 2);
        compositor.render(1500000, kW, kH, img);
        CHECK(nearestColor(img, kW, kW / 2, kH / 2) == 3);
        compositor.render(5 * kSecond, kW, kH, img);   // hinter dem Ende: schwarz
        CHECK(isBlack(img, kW, kW / 2, kH / 2));

        // Maske: Mitte sichtbar, Ecke schwarz; invertiert umgekehrt.
        Project masked = project;
        Clip* clip = masked.findClip(second);
        clip->mask.shape = MaskShape::Ellipse;
        clip->mask.w = 0.5;
        clip->mask.h = 0.5;
        compositor.setProject(std::make_shared<const Project>(masked));
        compositor.render(500000, kW, kH, img);
        CHECK(nearestColor(img, kW, kW / 2, kH / 2) == 2);
        CHECK(isBlack(img, kW, 5, 5));
        clip->mask.invert = true;
        compositor.setProject(std::make_shared<const Project>(masked));
        compositor.render(500000, kW, kH, img);
        CHECK(isBlack(img, kW, kW / 2, kH / 2));
        CHECK(nearestColor(img, kW, 5, 5) == 2);

        // Halbe Deckkraft über Schwarz: halbe Helligkeit.
        Project faded = project;
        faded.findClip(second)->opacity = 0.5;
        compositor.setProject(std::make_shared<const Project>(faded));
        compositor.render(1500000, kW, kH, img);
        const std::uint8_t* px = img.data() + (static_cast<std::size_t>(kH / 2) * kW + kW / 2) * 4;
        CHECK(std::abs(px[0] - 117) < 20 && std::abs(px[1] - 117) < 20);

        // Andere Zielgröße mit anderem Seitenverhältnis: Balken oben/unten.
        compositor.setProject(std::make_shared<const Project>(project));
        compositor.render(500000, 200, 200, img);
        CHECK(isBlack(img, 200, 100, 5));
        CHECK(nearestColor(img, 200, 100, 100) == 2);
    }

    // --- Audio-Mix
    {
        AudioMixer mixer;
        mixer.setProject(std::make_shared<const Project>(project));
        std::vector<float> buf(kRate * 2);   // 1 s
        mixer.render(kRate / 2, buf.data(), kRate);
        CHECK(std::abs(rms(buf) - 0.3536) < 0.05);
        CHECK(std::abs(frequency(buf) - 440.0) < 10.0);
        // Hinter dem Projektende ist Stille.
        mixer.render(10 * kRate, buf.data(), kRate);
        CHECK(rms(buf) < 1e-6);

        Project quiet = project;
        quiet.findClip(second)->gain = 0.5;
        mixer.setProject(std::make_shared<const Project>(quiet));
        mixer.render(kRate / 2, buf.data(), kRate);
        CHECK(std::abs(rms(buf) - 0.1768) < 0.03);

        Project muted = project;
        muted.tracks[1].muted = true;
        mixer.setProject(std::make_shared<const Project>(muted));
        mixer.render(kRate / 2, buf.data(), kRate);
        CHECK(rms(buf) < 1e-6);

        if (AudioMixer::hasStretcher()) {
            // Eine Oktave höher: doppelte Frequenz bei gleicher Länge.
            Project pitched = project;
            pitched.findClip(second)->pitch = 12;
            mixer.setProject(std::make_shared<const Project>(pitched));
            mixer.render(0, buf.data(), kRate);
            mixer.render(kRate, buf.data(), kRate / 2);
            buf.resize(kRate);
            CHECK(std::abs(frequency(buf) - 880.0) < 30.0);
            CHECK(rms(buf) > 0.2);
            buf.resize(kRate * 2);

            // Doppeltes Tempo: halbe Länge, gleiche Tonhöhe.
            Project fast = project;
            CHECK(fast.setClipSpeed(second, 2.0));
            CHECK(fast.duration() == 1 * kSecond);
            mixer.setProject(std::make_shared<const Project>(fast));
            mixer.render(0, buf.data(), kRate / 2);
            mixer.render(kRate / 2, buf.data(), kRate / 2);
            buf.resize(kRate);
            CHECK(std::abs(frequency(buf) - 440.0) < 20.0);
            CHECK(rms(buf) > 0.2);
        } else {
            std::printf("Hinweis: ohne Rubber Band gebaut, Pitch/Tempo nicht geprüft\n");
        }
    }

    // --- Speichern, laden, Export und Kontrolle der fertigen Datei
    const std::string projectFile = (dir / "test.loggx").string();
    CHECK(project.saveFile(projectFile, &error));
    Project loaded;
    CHECK(Project::loadFile(projectFile, loaded, &error));
    CHECK(loaded.duration() == project.duration());

    const std::string output = (dir / "export.mp4").string();
    ExportSettings settings;
    settings.path = output;
    settings.width = kW;
    settings.height = kH;
    double lastProgress = 0;
    const RenderResult result =
        renderProject(loaded, settings, [&](double p) { lastProgress = p; });
    CHECK(result.ok);
    CHECK(result.frames == 2 * kFps);
    CHECK(lastProgress == 1.0);
    std::printf("Video-Encoder: %s\n", result.videoEncoder.c_str());

    MediaAsset exported;
    CHECK(probeMedia(output, exported, &error));
    CHECK(exported.hasVideo && exported.hasAudio);
    CHECK(exported.width == kW && exported.height == kH);
    CHECK(std::abs(exported.duration - 2 * kSecond) < 150000);
    {
        VideoReader reader;
        CHECK(reader.open(output));
        std::vector<std::uint8_t> img;
        CHECK(reader.frameAt(500000, kW, kH, img) && nearestColor(img, kW, 160, 90) == 2);
        CHECK(reader.frameAt(1500000, kW, kH, img) && nearestColor(img, kW, 160, 90) == 3);
        AudioReader audio;
        CHECK(audio.open(output, kRate));
        std::vector<float> buf(kRate);
        audio.seek(500000);
        CHECK(audio.read(buf.data(), buf.size() / 2) == buf.size() / 2);
        CHECK(std::abs(frequency(buf) - 440.0) < 10.0);
    }

    // Abbrechen liefert keinen Erfolg.
    std::atomic<bool> cancel{true};
    settings.path = (dir / "abbruch.mp4").string();
    const RenderResult cancelled = renderProject(loaded, settings, {}, &cancel);
    CHECK(!cancelled.ok && cancelled.cancelled);

    // Leeres Projekt wird abgelehnt.
    CHECK(!renderProject(Project::createDefault(), settings).ok);
}

}  // namespace

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path dir = fs::temp_directory_path() / ("loggx_test_" + std::to_string(stamp));
    fs::create_directories(dir);
    run(dir);
    testProRes(dir);
    testHdr(dir);
    testHls(dir);
    testProxy(dir);
    testMotion(dir);
    testHdrSources(dir);
    testAv1(dir);
    testRaw(dir);
    testAudioSync(dir);
    testMaskTracking(dir);
    testAutoReframe(dir);
    testHardwareDecode(dir);
    testAv1();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return finish("test_render");
}
