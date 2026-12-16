// HDR-Farbumrechnung. Bezug: SDR-Weiß = 203 cd/m² = HLG 75 % (BT.2408).
// SDR-Ziel: Tone-Mapping auf maxRGB (Farbton bleibt), Spitze HLG 1000 cd/m².
#include "ColorConv.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>

#include "loggx/media/Media.h"

namespace loggx {
namespace color {

namespace {

constexpr double kHlgA = 0.17883277, kHlgB = 1.0 - 4.0 * kHlgA;
const double kHlgC = 0.5 - kHlgA * std::log(4.0 * kHlgA);
constexpr double kSdrWhiteNits = 203.0;
// Szenenlicht E (0..1) für SDR-Weiß: HLG-OETF⁻¹(0,75)
constexpr double kHlgSdrWhiteE = 0.26496256;

double hlgOetf(double e) { return e <= 1.0 / 12.0 ? std::sqrt(3.0 * e) : kHlgA * std::log(12.0 * e - kHlgB) + kHlgC; }
double hlgInvOetf(double v) { return v <= 0.5 ? v * v / 3.0 : (std::exp((v - kHlgC) / kHlgA) + kHlgB) / 12.0; }
double pqEotf(double v) {   // → cd/m²
    constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    const double p = std::pow(std::max(v, 0.0), 1.0 / m2);
    return 10000.0 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}

// BT.2087: lineare Primärfarben
constexpr float k709to2020[9] = {0.6274f, 0.3293f, 0.0433f, 0.0691f, 0.9195f, 0.0114f, 0.0164f, 0.0880f, 0.8956f};
constexpr float k2020to709[9] = {1.6605f, -0.5876f, -0.0728f, -0.1246f, 1.1329f, -0.0083f, -0.0182f, -0.1006f, 1.1187f};

struct Tables {
    // Signal (12 Bit) → relatives Licht (1 = SDR-Weiß)
    std::array<float, 4096> sdrLin{}, pqLin{}, hlgLin{};
    // Ausgabe: Index = sqrt(L / max) · 4095
    std::array<std::uint8_t, 4096> outSdr{};    // L 0..1 → BT.1886-Signal
    std::array<std::uint8_t, 4096> outHlg{};    // L 0..kHlgMax → HLG-Signal
    float hlgMax = 0;                           // relatives Licht bei HLG 100 %
    Tables() {
        hlgMax = static_cast<float>(1.0 / kHlgSdrWhiteE);
        for (int i = 0; i < 4096; ++i) {
            const double v = i / 4095.0;
            sdrLin[static_cast<std::size_t>(i)] = static_cast<float>(std::pow(v, 2.4));
            pqLin[static_cast<std::size_t>(i)] = static_cast<float>(pqEotf(v) / kSdrWhiteNits);
            hlgLin[static_cast<std::size_t>(i)] = static_cast<float>(hlgInvOetf(v) / kHlgSdrWhiteE);
            const double q = v * v;   // sqrt-Raster
            outSdr[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(std::lround(std::pow(q, 1.0 / 2.4) * 255.0));
            outHlg[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(std::lround(std::clamp(hlgOetf(q), 0.0, 1.0) * 255.0));
        }
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

// Tone-Mapping für SDR: bis zum Knie unverändert, darüber erweiterte
// Reinhard-Kurve (Steigung 1 am Knie, erreicht 1 genau bei der Spitze)
constexpr float kKnee = 0.85f;
inline float toneMap(float x, float peak) {
    if (x <= kKnee) return x;
    const float w = std::max((peak - kKnee) / (1.0f - kKnee), 1.0f);
    const float xp = (x - kKnee) / (1.0f - kKnee);
    const float y = xp * (1.0f + xp / (w * w)) / (1.0f + xp);
    return kKnee + (1.0f - kKnee) * std::min(1.0f, y);
}

template <class F>
void parallelRows(std::size_t pixels, F f) {
    const unsigned threads = pixels > 200'000 ? std::clamp(std::thread::hardware_concurrency(), 1u, 8u) : 1u;
    if (threads <= 1) {
        f(std::size_t{0}, pixels);
        return;
    }
    std::vector<std::thread> pool;
    const std::size_t chunk = (pixels + threads - 1) / threads;
    for (unsigned k = 0; k < threads; ++k) {
        const std::size_t a = k * chunk, b = std::min(pixels, a + chunk);
        if (a < b) pool.emplace_back([&f, a, b] { f(a, b); });
    }
    for (auto& t : pool) t.join();
}

inline void encode(float r, float g, float b, bool toHlg, float peak, std::uint8_t* o, const Tables& T) {
    if (!toHlg) {
        // Außerhalb von BT.709: zur Helligkeit hin entsättigen statt hart abschneiden
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        const float mn = std::min({r, g, b});
        if (mn < 0.0f && y > 0.0f) {
            const float k = y / (y - mn);
            r = y + (r - y) * k;
            g = y + (g - y) * k;
            b = y + (b - y) * k;
        }
        const float mx = std::max({r, g, b});
        if (mx > kKnee) {
            const float s = toneMap(mx, std::max(peak, 1.0f)) / mx;
            r *= s;
            g *= s;
            b *= s;
        }
        auto idx = [](float v) { return static_cast<std::size_t>(std::sqrt(std::clamp(v, 0.0f, 1.0f)) * 4095.0f + 0.5f); };
        o[0] = T.outSdr[idx(r)];
        o[1] = T.outSdr[idx(g)];
        o[2] = T.outSdr[idx(b)];
    } else {
        const float inv = 1.0f / T.hlgMax;
        auto idx = [inv](float v) { return static_cast<std::size_t>(std::sqrt(std::clamp(v * inv, 0.0f, 1.0f)) * 4095.0f + 0.5f); };
        o[0] = T.outHlg[idx(r)];
        o[1] = T.outHlg[idx(g)];
        o[2] = T.outHlg[idx(b)];
    }
}

}  // namespace

void convert16(const std::uint16_t* src, std::uint8_t* dst, std::size_t pixels, Transfer tf, bool src2020, bool toHlg) {
    const Tables& T = tables();
    const float* lin = tf == Transfer::Pq ? T.pqLin.data() : tf == Transfer::Hlg ? T.hlgLin.data() : T.sdrLin.data();
    // Gleicher Farbraum und HLG → HLG: Signal einfach übernehmen (verlustfrei bis auf 8 Bit)
    const bool passthrough = toHlg && tf == Transfer::Hlg && src2020;
    const float* m = toHlg ? (src2020 ? nullptr : k709to2020) : (src2020 ? k2020to709 : nullptr);
    const float peak = tf == Transfer::Pq ? 1000.0f / static_cast<float>(kSdrWhiteNits) : tf == Transfer::Hlg ? T.hlgMax : 1.0f;
    parallelRows(pixels, [&](std::size_t a, std::size_t b) {
        for (std::size_t i = a; i < b; ++i) {
            const std::uint16_t* s = src + i * 4;
            std::uint8_t* o = dst + i * 4;
            o[3] = static_cast<std::uint8_t>(s[3] >> 8);
            if (passthrough) {
                o[0] = static_cast<std::uint8_t>((s[0] + 128) / 257);
                o[1] = static_cast<std::uint8_t>((s[1] + 128) / 257);
                o[2] = static_cast<std::uint8_t>((s[2] + 128) / 257);
                continue;
            }
            float r = lin[s[0] >> 4], g = lin[s[1] >> 4], bl = lin[s[2] >> 4];
            if (m) {
                const float rr = m[0] * r + m[1] * g + m[2] * bl, gg = m[3] * r + m[4] * g + m[5] * bl, bb = m[6] * r + m[7] * g + m[8] * bl;
                r = rr;
                g = gg;
                bl = bb;
            }
            encode(r, g, bl, toHlg, peak, o, T);
        }
    });
}

}  // namespace color

void hlgToSdr(std::uint8_t* rgba, std::size_t pixels) {
    const auto& T = color::tables();
    // 8-Bit-HLG → lineares Licht über eine eigene 256er-Tabelle
    static const std::array<float, 256> lin = [] {
        std::array<float, 256> a{};
        for (int i = 0; i < 256; ++i) a[static_cast<std::size_t>(i)] = color::tables().hlgLin[static_cast<std::size_t>(std::lround(i / 255.0 * 4095.0))];
        return a;
    }();
    color::parallelRows(pixels, [&](std::size_t a, std::size_t b) {
        for (std::size_t i = a; i < b; ++i) {
            std::uint8_t* p = rgba + i * 4;
            const float r = lin[p[0]], g = lin[p[1]], bl = lin[p[2]];
            const float* m = color::k2020to709;
            color::encode(m[0] * r + m[1] * g + m[2] * bl, m[3] * r + m[4] * g + m[5] * bl, m[6] * r + m[7] * g + m[8] * bl, false, T.hlgMax, p, T);
        }
    });
}

void sdrToHlg(std::uint8_t* rgba, std::size_t pixels) {
    const auto& T = color::tables();
    static const std::array<float, 256> lin = [] {
        std::array<float, 256> a{};
        for (int i = 0; i < 256; ++i) a[static_cast<std::size_t>(i)] = static_cast<float>(std::pow(i / 255.0, 2.4));
        return a;
    }();
    color::parallelRows(pixels, [&](std::size_t a, std::size_t b) {
        for (std::size_t i = a; i < b; ++i) {
            std::uint8_t* p = rgba + i * 4;
            const float r = lin[p[0]], g = lin[p[1]], bl = lin[p[2]];
            const float* m = color::k709to2020;
            color::encode(m[0] * r + m[1] * g + m[2] * bl, m[3] * r + m[4] * g + m[5] * bl, m[6] * r + m[7] * g + m[8] * bl, true, 1.0f, p, T);
        }
    });
}

}  // namespace loggx
