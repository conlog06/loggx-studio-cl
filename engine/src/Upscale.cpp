// Hochskalieren: KI (Real-ESRGAN „general x4v3“, BSD-3) über die ONNX Runtime
// oder ohne KI (Skalieren + Nachschärfen).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "loggx/engine/Engine.h"
#include "loggx/media/Media.h"
#include "Parallel.h"

#ifdef LOGGX_HAVE_ONNX
#include <onnxruntime_cxx_api.h>
#endif

namespace loggx {
namespace {
std::mutex g_mutex;
std::vector<std::uint8_t> g_model;
#ifdef LOGGX_HAVE_ONNX
std::unique_ptr<Ort::Session> g_session;
Ort::Env& env() {
    static Ort::Env e(ORT_LOGGING_LEVEL_ERROR, "loggx-upscale");
    return e;
}
#endif

// Flächenmittel/bilinear von w×h auf ow×oh (RGBA); für beliebige Faktoren
void resizeRgba(const std::vector<std::uint8_t>& src, int w, int h, std::vector<std::uint8_t>& dst, int ow, int oh) {
    dst.resize(static_cast<std::size_t>(ow) * oh * 4);
    const double sx = static_cast<double>(w) / ow, sy = static_cast<double>(h) / oh;
    parallelRows(0, oh, [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y) {
            const double y0 = y * sy, y1 = (y + 1) * sy;
            for (int x = 0; x < ow; ++x) {
                const double x0 = x * sx, x1 = (x + 1) * sx;
                double sum[4] = {0, 0, 0, 0}, total = 0;
                if (sx >= 1.0 && sy >= 1.0) {
                    for (int yy = static_cast<int>(y0); yy < std::min<double>(h, std::ceil(y1 - 1e-9)); ++yy) {
                        const double wy = std::min<double>(yy + 1, y1) - std::max<double>(yy, y0);
                        for (int xx = static_cast<int>(x0); xx < std::min<double>(w, std::ceil(x1 - 1e-9)); ++xx) {
                            const double k = wy * (std::min<double>(xx + 1, x1) - std::max<double>(xx, x0));
                            const std::uint8_t* p = &src[(static_cast<std::size_t>(yy) * w + xx) * 4];
                            for (int c = 0; c < 4; ++c) sum[c] += k * p[c];
                            total += k;
                        }
                    }
                } else {
                    const double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, w - 1.0), fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, h - 1.0);
                    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const double k = (dx ? fx - ix : 1 - fx + ix) * (dy ? fy - iy : 1 - fy + iy);
                            const std::uint8_t* p = &src[(static_cast<std::size_t>(std::min(h - 1, iy + dy)) * w + std::min(w - 1, ix + dx)) * 4];
                            for (int c = 0; c < 4; ++c) sum[c] += k * p[c];
                            total += k;
                        }
                }
                std::uint8_t* q = &dst[(static_cast<std::size_t>(y) * ow + x) * 4];
                for (int c = 0; c < 4; ++c) q[c] = static_cast<std::uint8_t>(std::clamp(sum[c] / std::max(total, 1e-9) + 0.5, 0.0, 255.0));
            }
        }
    });
}

// Leichtes Nachschärfen (Unscharf-Maske 3×3)
void sharpen(std::vector<std::uint8_t>& px, int w, int h, float amount) {
    const std::vector<std::uint8_t> s = px;
    parallelRows(1, h - 1, [&](int a, int b) {
        for (int y = a; y < b; ++y)
            for (int x = 1; x < w - 1; ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4, row = static_cast<std::size_t>(w) * 4;
                for (std::size_t c = 0; c < 3; ++c) {
                    const std::size_t k = i + c;
                    const float blur = (4.0f * s[k] + 2.0f * (s[k - 4] + s[k + 4] + s[k - row] + s[k + row]) + s[k - row - 4] + s[k - row + 4] + s[k + row - 4] + s[k + row + 4]) / 16.0f;
                    px[k] = static_cast<std::uint8_t>(std::clamp(s[k] + amount * (s[k] - blur) + 0.5f, 0.0f, 255.0f));
                }
            }
    });
}
}  // namespace

void setUpscaleModel(const void* data, std::size_t size) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto* p = static_cast<const std::uint8_t*>(data);
    g_model.assign(p, p + size);
#ifdef LOGGX_HAVE_ONNX
    g_session.reset();
#endif
}

bool upscaleAiAvailable() {
#ifdef LOGGX_HAVE_ONNX
    std::lock_guard<std::mutex> lock(g_mutex);
    return !g_model.empty();
#else
    return false;
#endif
}

bool upscaleImage(const std::vector<std::uint8_t>& rgba, int w, int h, int outW, int outH, bool ai, std::vector<std::uint8_t>& out,
                  std::string* error, const std::function<bool(double)>& progress) {
    if (w < 1 || h < 1 || outW < 1 || outH < 1 || rgba.size() < static_cast<std::size_t>(w) * h * 4) {
        if (error) *error = "Ungültige Bildgröße";
        return false;
    }
    if (!ai) {
        resizeRgba(rgba, w, h, out, outW, outH);
        sharpen(out, outW, outH, 0.8f);
        return true;
    }
#ifndef LOGGX_HAVE_ONNX
    (void)progress;
    if (error) *error = "Diese Version wurde ohne KI (ONNX Runtime) gebaut";
    return false;
#else
    constexpr int kTile = 192, kPad = 16, S = 4;
    std::vector<std::uint8_t> big(static_cast<std::size_t>(w) * h * 4 * S * S);
    try {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_model.empty()) {
            if (error) *error = "KI-Modell zum Hochskalieren fehlt";
            return false;
        }
        if (!g_session) {
            Ort::SessionOptions options;
            options.SetIntraOpNumThreads(static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));
            options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            g_session = std::make_unique<Ort::Session>(env(), g_model.data(), g_model.size(), options);
        }
        const auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int cols = (w + kTile - 1) / kTile, rows = (h + kTile - 1) / kTile;
        std::vector<float> in;
        for (int ty = 0; ty < rows; ++ty)
            for (int tx = 0; tx < cols; ++tx) {
                // Kachel mit Rand, damit keine Nähte entstehen (außen: Randpixel wiederholen)
                const int x0 = tx * kTile, y0 = ty * kTile, tw = std::min(kTile, w - x0), th = std::min(kTile, h - y0);
                const int iw = tw + 2 * kPad, ih = th + 2 * kPad;
                const std::size_t plane = static_cast<std::size_t>(iw) * ih;
                in.resize(plane * 3);
                for (int y = 0; y < ih; ++y)
                    for (int x = 0; x < iw; ++x) {
                        const std::uint8_t* p = &rgba[(static_cast<std::size_t>(std::clamp(y0 + y - kPad, 0, h - 1)) * w + std::clamp(x0 + x - kPad, 0, w - 1)) * 4];
                        for (std::size_t c = 0; c < 3; ++c) in[c * plane + static_cast<std::size_t>(y) * iw + x] = p[c] / 255.0f;
                    }
                const std::int64_t shape[4] = {1, 3, ih, iw};
                Ort::Value v = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), shape, 4);
                const char* inNames[] = {"in"};
                const char* outNames[] = {"out"};
                const auto res = g_session->Run(Ort::RunOptions{nullptr}, inNames, &v, 1, outNames, 1);
                const float* o = res[0].GetTensorData<float>();
                const std::size_t ow = static_cast<std::size_t>(iw) * S, op = plane * S * S;
                for (int y = 0; y < th * S; ++y)
                    for (int x = 0; x < tw * S; ++x) {
                        std::uint8_t* q = &big[(static_cast<std::size_t>(y0 * S + y) * w * S + x0 * S + x) * 4];
                        const std::size_t k = static_cast<std::size_t>(y + kPad * S) * ow + x + kPad * S;
                        for (std::size_t c = 0; c < 3; ++c) q[c] = static_cast<std::uint8_t>(std::clamp(o[c * op + k] * 255.0f + 0.5f, 0.0f, 255.0f));
                        q[3] = rgba[(static_cast<std::size_t>(y0 + y / S) * w + x0 + x / S) * 4 + 3];
                    }
                if (progress && !progress((ty * cols + tx + 1.0) / (rows * cols))) {
                    if (error) *error = "Abgebrochen";
                    return false;
                }
            }
    } catch (const Ort::Exception& e) {
        if (error) *error = e.what();
        return false;
    }
    if (outW == w * S && outH == h * S) out = std::move(big);
    else resizeRgba(big, w * S, h * S, out, outW, outH);
    return true;
#endif
}

bool upscaleVideo(const MediaAsset& asset, TimeUs from, TimeUs to, int outW, int outH, bool ai, const std::string& path, std::string* error,
                  const std::function<bool(double, double)>& progress) {
    outW &= ~1;
    outH &= ~1;
    VideoReader reader;
    if (!reader.open(asset.path, error)) return false;
    ExportSettings s;
    s.path = path;
    s.width = outW;
    s.height = outH;
    const double fps = asset.fps > 1.0 ? std::min(asset.fps, 120.0) : 30.0;
    if (std::abs(fps - std::round(fps)) < 0.005) {
        s.fpsNum = static_cast<int>(std::lround(fps));
        s.fpsDen = 1;
    } else {
        s.fpsNum = static_cast<int>(std::lround(fps * 1001.0));   // 29,97 → 30000/1001
        if (std::abs(s.fpsNum - std::round(s.fpsNum / 1000.0) * 1000.0) < 3) s.fpsNum = static_cast<int>(std::lround(s.fpsNum / 1000.0)) * 1000;
        s.fpsDen = 1001;
    }
    s.quality = 3;
    s.audio = asset.hasAudio;
    Exporter e;
    if (!e.open(s, error)) return false;
    AudioReader audio;
    if (s.audio) {
        if (!audio.open(asset.path, s.sampleRate, error)) return false;
        audio.seek(from);
    }
    const auto count = static_cast<std::int64_t>(std::ceil(static_cast<double>(to - from) * s.fpsNum / s.fpsDen / 1e6 - 1e-6));
    std::vector<std::uint8_t> px, big;
    std::vector<float> samples;
    std::int64_t audioDone = 0;
    TimeUs last = -1;
    const auto begin = std::chrono::steady_clock::now();
    for (std::int64_t n = 0; n < count; ++n) {
        const double at = (static_cast<double>(n) + 0.5) * s.fpsDen / s.fpsNum;
        const auto report = [&](double part) {
            if (!progress) return true;
            const double done = (static_cast<double>(n) + part) / static_cast<double>(count);
            const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
            return progress(done, done > 0 ? used * (1 - done) / done : 0.0);
        };
        if (!reader.frameAt(from + static_cast<TimeUs>(at * 1e6), asset.width, asset.height, px)) {
            if (big.empty()) {
                if (error) *error = "Video kann nicht gelesen werden";
                return false;
            }
        } else if (big.empty() || reader.frameTime() != last) {   // gleiches Bild nicht zweimal rechnen
            last = reader.frameTime();
            if (!upscaleImage(px, asset.width, asset.height, outW, outH, ai, big, error, report)) return false;
        }
        if (!e.writeVideoFrame(big.data())) {
            if (error) *error = "Schreiben fehlgeschlagen";
            return false;
        }
        if (s.audio) {
            const auto want = static_cast<std::int64_t>((static_cast<double>(n) + 1) * s.fpsDen / s.fpsNum * s.sampleRate);
            samples.assign(static_cast<std::size_t>(want - audioDone) * 2, 0.0f);
            audio.read(samples.data(), static_cast<std::size_t>(want - audioDone));
            e.writeAudio(samples.data(), static_cast<std::size_t>(want - audioDone));
            audioDone = want;
        }
        if (!report(1.0)) {
            if (error) *error = "Abgebrochen";
            return false;
        }
    }
    return e.finish(error);
}

}  // namespace loggx
