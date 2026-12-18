// Stimme verbessern: Hochpass, spektrale Rauschminderung (Rauschprofil aus den
// leisesten Stellen), Klang-EQ, Kompressor und Lautheit für Sprache.
#include <algorithm>
#include <cmath>
#include <complex>

#include "../../third_party/pocketfft/pocketfft_hdronly.h"
#include "loggx/engine/Engine.h"
#include "loggx/media/Media.h"

namespace loggx {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1[2] = {0, 0}, z2[2] = {0, 0};
    static Biquad highpass(double f, double rate, double q = 0.707) {
        const double w = 2 * kPi * f / rate, c = std::cos(w), al = std::sin(w) / (2 * q), a0 = 1 + al;
        Biquad b;
        b.b0 = (1 + c) / 2 / a0;
        b.b1 = -(1 + c) / a0;
        b.b2 = (1 + c) / 2 / a0;
        b.a1 = -2 * c / a0;
        b.a2 = (1 - al) / a0;
        return b;
    }
    static Biquad peak(double f, double rate, double q, double db) {
        const double A = std::pow(10.0, db / 40), w = 2 * kPi * f / rate, c = std::cos(w), al = std::sin(w) / (2 * q), a0 = 1 + al / A;
        Biquad b;
        b.b0 = (1 + al * A) / a0;
        b.b1 = -2 * c / a0;
        b.b2 = (1 - al * A) / a0;
        b.a1 = -2 * c / a0;
        b.a2 = (1 - al / A) / a0;
        return b;
    }
    void run(std::vector<float>& st) {
        for (std::size_t i = 0; i + 1 < st.size(); i += 2)
            for (int ch = 0; ch < 2; ++ch) {
                const double x = st[i + static_cast<std::size_t>(ch)];
                const double y = b0 * x + z1[ch];
                z1[ch] = b1 * x - a1 * y + z2[ch];
                z2[ch] = b2 * x - a2 * y;
                st[i + static_cast<std::size_t>(ch)] = static_cast<float>(y);
            }
    }
};

// RMS-Pegel (dB) in Fenstern zu 50 ms über die Mitte
std::vector<double> windowLevels(const std::vector<float>& st, int rate) {
    const std::size_t win = static_cast<std::size_t>(rate / 20), frames = st.size() / 2;
    std::vector<double> out;
    for (std::size_t a = 0; a + win <= frames; a += win) {
        double e = 0;
        for (std::size_t i = a; i < a + win; ++i) {
            const double m = 0.5 * (st[i * 2] + st[i * 2 + 1]);
            e += m * m;
        }
        out.push_back(10 * std::log10(e / static_cast<double>(win) + 1e-12));
    }
    return out;
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return -90;
    const std::size_t k = std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

// Mittelwert der leisesten 10 % (Sprechpausen) gegenüber einer festen Liste von Fenstern
double levelOf(const std::vector<double>& levels, const std::vector<std::size_t>& idx) {
    if (idx.empty()) return -90;
    double e = 0;
    for (std::size_t i : idx) e += std::pow(10.0, levels[std::min(i, levels.size() - 1)] / 10);
    return 10 * std::log10(e / static_cast<double>(idx.size()) + 1e-12);
}

void denoise(std::vector<float>& st, int rate, int strength, const std::atomic<bool>* cancel, const std::function<void(double)>& progress) {
    const int N = rate > 32000 ? 1024 : 512, hop = N / 4, bins = N / 2 + 1;
    const std::size_t frames = st.size() / 2;
    if (frames < static_cast<std::size_t>(N * 4)) return;
    const std::size_t nf = (frames + static_cast<std::size_t>(hop) - 1) / static_cast<std::size_t>(hop) + 3;
    std::vector<float> win(static_cast<std::size_t>(N));
    for (int i = 0; i < N; ++i) win[static_cast<std::size_t>(i)] = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(2 * kPi * i / N)));
    const pocketfft::shape_t shape = {static_cast<std::size_t>(N)};
    const pocketfft::stride_t rs = {sizeof(float)}, cs = {sizeof(std::complex<float>)};
    // Spektren beider Kanäle (Puffer mit Vorlauf von N)
    const std::size_t pad = static_cast<std::size_t>(N);
    auto sample = [&](std::size_t ch, long long i) -> float {
        return i < 0 || static_cast<std::size_t>(i) >= frames ? 0.0f : st[static_cast<std::size_t>(i) * 2 + ch];
    };
    std::vector<std::complex<float>> spec[2];
    for (auto& s : spec) s.resize(nf * static_cast<std::size_t>(bins));
    std::vector<float> power(nf * static_cast<std::size_t>(bins));
    std::vector<float> buf(static_cast<std::size_t>(N));
    for (std::size_t f = 0; f < nf; ++f) {
        const long long start = static_cast<long long>(f) * hop - static_cast<long long>(pad);
        for (std::size_t ch = 0; ch < 2; ++ch) {
            for (int i = 0; i < N; ++i) buf[static_cast<std::size_t>(i)] = sample(ch, start + i) * win[static_cast<std::size_t>(i)];
            pocketfft::r2c(shape, rs, cs, 0, pocketfft::FORWARD, buf.data(), spec[ch].data() + f * static_cast<std::size_t>(bins), 1.0f);
        }
        for (int k = 0; k < bins; ++k) {
            const std::size_t at = f * static_cast<std::size_t>(bins) + static_cast<std::size_t>(k);
            const std::complex<float> m = 0.5f * (spec[0][at] + spec[1][at]);
            power[at] = std::norm(m);
        }
        if (cancel && cancel->load()) return;
        if (progress && f % 256 == 0) progress(0.4 * static_cast<double>(f) / static_cast<double>(nf));
    }
    // Rauschprofil je Frequenz: 10. Perzentil über die Zeit (Sprechpausen)
    std::vector<float> noise(static_cast<std::size_t>(bins));
    std::vector<double> col(nf);
    for (int k = 0; k < bins; ++k) {
        for (std::size_t f = 0; f < nf; ++f) col[f] = power[f * static_cast<std::size_t>(bins) + static_cast<std::size_t>(k)];
        // Rauschleistung schwankt exponentialverteilt: 10. Perzentil ≈ 0,105 × Mittel
        noise[static_cast<std::size_t>(k)] = static_cast<float>(percentile(col, 0.10) / 0.105);
    }
    const float beta = strength == 0 ? 1.2f : strength == 1 ? 1.8f : 2.5f;
    const float floorGain = static_cast<float>(std::pow(10.0, (strength == 0 ? -10.0 : strength == 1 ? -16.0 : -24.0) / 20));
    std::vector<float> prev(static_cast<std::size_t>(bins), 1.0f), g(static_cast<std::size_t>(bins));
    for (std::size_t f = 0; f < nf; ++f) {
        for (int k = 0; k < bins; ++k) {
            const std::size_t at = f * static_cast<std::size_t>(bins) + static_cast<std::size_t>(k);
            const float p = power[at] + 1e-20f;
            float raw = std::sqrt(std::max(0.0f, 1.0f - beta * noise[static_cast<std::size_t>(k)] / p));
            raw = std::max(raw, floorGain);
            // schnell öffnen, langsam schließen (weniger „Blubbern“)
            float& pr = prev[static_cast<std::size_t>(k)];
            pr = raw > pr ? raw : 0.6f * pr + 0.4f * raw;
            g[static_cast<std::size_t>(k)] = pr;
        }
        // über Frequenz glätten (3 Bins)
        for (int k = 0; k < bins; ++k) {
            const float a = g[static_cast<std::size_t>(std::max(0, k - 1))], b = g[static_cast<std::size_t>(k)],
                        c = g[static_cast<std::size_t>(std::min(bins - 1, k + 1))];
            const float gs = 0.25f * a + 0.5f * b + 0.25f * c;
            for (auto& s : spec) s[f * static_cast<std::size_t>(bins) + static_cast<std::size_t>(k)] *= gs;
        }
    }
    // Zurück (Overlap-Add; √Hann² bei hop N/4 ergibt Summe 2)
    std::vector<float> out(st.size(), 0.0f);
    const float scale = 1.0f / (static_cast<float>(N) * 2.0f);
    for (std::size_t f = 0; f < nf; ++f) {
        const long long start = static_cast<long long>(f) * hop - static_cast<long long>(pad);
        for (std::size_t ch = 0; ch < 2; ++ch) {
            pocketfft::c2r(shape, cs, rs, 0, pocketfft::BACKWARD, spec[ch].data() + f * static_cast<std::size_t>(bins), buf.data(), 1.0f);
            for (int i = 0; i < N; ++i) {
                const long long t = start + i;
                if (t < 0 || static_cast<std::size_t>(t) >= frames) continue;
                out[static_cast<std::size_t>(t) * 2 + ch] += buf[static_cast<std::size_t>(i)] * win[static_cast<std::size_t>(i)] * scale;
            }
        }
        if (cancel && cancel->load()) return;
        if (progress && f % 256 == 0) progress(0.4 + 0.4 * static_cast<double>(f) / static_cast<double>(nf));
    }
    st.swap(out);
}

// Kompressor (laute Stellen) + Expander (Pausen sanft leiser, max. −15 dB)
void dynamics(std::vector<float>& st, int rate, double thresholdDb, double ratio, double gateDb) {
    const double att = std::exp(-1.0 / (0.005 * rate)), rel = std::exp(-1.0 / (0.15 * rate));
    const double gAtt = std::exp(-1.0 / (0.003 * rate)), gRel = std::exp(-1.0 / (0.08 * rate));
    double env = 0, gEnv = 0, gGain = 1;
    for (std::size_t i = 0; i + 1 < st.size(); i += 2) {
        const double x = std::max(std::abs(st[i]), std::abs(st[i + 1]));
        env = x > env ? att * env + (1 - att) * x : rel * env + (1 - rel) * x;
        gEnv = x > gEnv ? gAtt * gEnv + (1 - gAtt) * x : gRel * gEnv + (1 - gRel) * x;
        const double db = 20 * std::log10(env + 1e-9);
        double gain = db > thresholdDb ? std::pow(10.0, -(db - thresholdDb) * (1 - 1 / ratio) / 20) : 1.0;
        const double gdb = 20 * std::log10(gEnv + 1e-9);
        // Expander 1:3 unterhalb der Schwelle, höchstens −15 dB
        const double target = gdb < gateDb ? std::pow(10.0, std::max(-15.0, 2.0 * (gdb - gateDb)) / 20) : 1.0;
        gGain = target < gGain ? 0.999 * gGain + 0.001 * target : 0.9 * gGain + 0.1 * target;   // langsam zu, schnell auf
        gain *= gGain;
        st[i] = static_cast<float>(st[i] * gain);
        st[i + 1] = static_cast<float>(st[i + 1] * gain);
    }
}

}  // namespace

VoiceEnhanceResult enhanceVoiceBuffer(std::vector<float>& st, int rate, const VoiceEnhanceOptions& o, const std::atomic<bool>* cancel,
                                      const std::function<void(double)>& progress) {
    VoiceEnhanceResult r;
    const int strength = std::clamp(o.strength, 0, 2);
    // Sprechpausen merken (leiseste 10 % der Fenster), um vorher/nachher zu vergleichen
    const auto before = windowLevels(st, rate);
    std::vector<std::size_t> quiet(before.size());
    for (std::size_t i = 0; i < quiet.size(); ++i) quiet[i] = i;
    std::sort(quiet.begin(), quiet.end(), [&](std::size_t a, std::size_t b) { return before[a] < before[b]; });
    quiet.resize(std::max<std::size_t>(1, quiet.size() / 10));
    const double speechBefore = percentile(before, 0.9);
    r.noiseBeforeDb = levelOf(before, quiet) - speechBefore;

    auto hp = Biquad::highpass(80.0, rate);
    hp.run(st);
    auto hp2 = Biquad::highpass(80.0, rate);   // 4. Ordnung gegen Brummen/Trittschall
    hp2.run(st);
    denoise(st, rate, strength, cancel, progress);
    if (cancel && cancel->load()) {
        r.error = "Abgebrochen";
        return r;
    }
    // Klang: weniger Mulm (250 Hz), mehr Präsenz (3,5 kHz)
    const double amount = strength == 0 ? 0.6 : strength == 1 ? 1.0 : 1.3;
    auto mud = Biquad::peak(250.0, rate, 1.0, -2.5 * amount);
    mud.run(st);
    auto presence = Biquad::peak(3500.0, rate, 0.9, 2.5 * amount);
    presence.run(st);
    // Kompressor: Schwelle 8 dB unter dem typischen Sprechpegel
    const double speech = percentile(windowLevels(st, rate), 0.9);
    dynamics(st, rate, speech + 3.0 - 8.0, strength == 2 ? 4.0 : 3.0, speech - (strength == 0 ? 30.0 : strength == 1 ? 25.0 : 21.0));
    const auto after = windowLevels(st, rate);
    r.noiseAfterDb = levelOf(after, quiet) - percentile(after, 0.9);
    if (o.loudness) r.lufsAfter = masterAudio(st, rate, MasteringPreset::Podcast).lufsAfter;
    else r.lufsAfter = measureLufs(st, rate);
    if (progress) progress(1.0);
    r.ok = true;
    return r;
}

VoiceEnhanceResult enhanceVoice(const std::string& input, const std::string& output, int rate, const VoiceEnhanceOptions& o,
                                const std::function<void(double)>& progress, const std::atomic<bool>* cancel) {
    VoiceEnhanceResult r;
    AudioReader reader;
    if (!reader.open(input, rate, &r.error)) return r;
    std::vector<float> st, buf(8192 * 2);
    for (;;) {
        const std::size_t got = reader.read(buf.data(), 8192);
        st.insert(st.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got * 2));
        if (got < 8192) break;
        if (st.size() / 2 > static_cast<std::size_t>(rate) * 60 * 60) {
            r.error = "Länger als 60 Minuten – bitte zuerst kürzen";
            return r;
        }
    }
    r = enhanceVoiceBuffer(st, rate, o, cancel, [&](double p) {
        if (progress) progress(0.95 * p);
    });
    if (!r.ok) return r;
    ExportSettings s;
    s.path = output;
    s.video = false;
    s.audioBits = 24;
    s.sampleRate = rate;
    Exporter e;
    if (!e.open(s, &r.error)) {
        r.ok = false;
        return r;
    }
    for (std::size_t i = 0; i < st.size() / 2; i += 4096)
        if (!e.writeAudio(st.data() + i * 2, std::min<std::size_t>(4096, st.size() / 2 - i))) {
            r.ok = false;
            r.error = "Fehler beim Schreiben";
            return r;
        }
    if (!e.finish(&r.error)) r.ok = false;
    return r;
}

}  // namespace loggx
