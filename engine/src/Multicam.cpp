// Multicam: Kameras über den Ton synchronisieren (Kreuzkorrelation).
// Grob über die Lautstärke-Hüllkurve (100 Hz, per FFT über die ganze Länge),
// dann fein über das Signal selbst (8 kHz) um den Treffer herum.
#include <algorithm>
#include <cmath>
#include <complex>

#include "../../third_party/pocketfft/pocketfft_hdronly.h"
#include "loggx/engine/Engine.h"
#include "loggx/media/Media.h"

namespace loggx {

namespace {
constexpr int kRate = 8000;      // Feinabgleich
constexpr int kEnvRate = 100;    // Hüllkurve: 10 ms

bool loadMono(const std::string& path, TimeUs maxDur, std::vector<float>& out) {
    AudioReader r;
    if (!r.open(path, kRate)) return false;
    const std::size_t maxFrames = static_cast<std::size_t>(maxDur / 1'000'000.0 * kRate);
    std::vector<float> buf(8192 * 2);
    out.clear();
    while (out.size() < maxFrames) {
        const std::size_t n = r.read(buf.data(), 8192);
        for (std::size_t i = 0; i < n; ++i) out.push_back(0.5f * (buf[i * 2] + buf[i * 2 + 1]));
        if (n < 8192) break;
    }
    return out.size() > static_cast<std::size_t>(kRate);   // mindestens 1 s
}

// Hüllkurve: Anstieg der Lautheit (Einsätze), mittelwertfrei
std::vector<float> envelope(const std::vector<float>& x) {
    const std::size_t hop = kRate / kEnvRate;
    std::vector<float> e(x.size() / hop);
    for (std::size_t i = 0; i < e.size(); ++i) {
        double s = 0;
        for (std::size_t k = 0; k < hop; ++k) s += x[i * hop + k] * x[i * hop + k];
        e[i] = static_cast<float>(std::log1p(1000.0 * std::sqrt(s / hop)));
    }
    std::vector<float> d(e.size(), 0.0f);
    for (std::size_t i = 1; i < e.size(); ++i) d[i] = std::max(0.0f, e[i] - e[i - 1]);
    double mean = 0;
    for (float v : d) mean += v;
    mean /= std::max<std::size_t>(1, d.size());
    for (float& v : d) v -= static_cast<float>(mean);
    return d;
}

// Kreuzkorrelation per FFT; liefert Verschiebung (in Abtastwerten) von b gegenüber a
// und die normierte Güte des Treffers
std::pair<long, double> xcorr(const std::vector<float>& a, const std::vector<float>& b) {
    std::size_t n = 1;
    while (n < a.size() + b.size()) n <<= 1;
    std::vector<double> pa(n, 0.0), pb(n, 0.0);
    std::copy(a.begin(), a.end(), pa.begin());
    std::copy(b.begin(), b.end(), pb.begin());
    std::vector<std::complex<double>> fa(n / 2 + 1), fb(n / 2 + 1);
    const pocketfft::shape_t shape{n};
    const pocketfft::stride_t rs{sizeof(double)}, cs{sizeof(std::complex<double>)};
    pocketfft::r2c(shape, rs, cs, 0, pocketfft::FORWARD, pa.data(), fa.data(), 1.0);
    pocketfft::r2c(shape, rs, cs, 0, pocketfft::FORWARD, pb.data(), fb.data(), 1.0);
    for (std::size_t i = 0; i < fa.size(); ++i) fa[i] *= std::conj(fb[i]);
    std::vector<double> c(n);
    pocketfft::c2r(shape, cs, rs, 0, pocketfft::BACKWARD, fa.data(), c.data(), 1.0 / static_cast<double>(n));
    std::size_t best = 0;
    for (std::size_t i = 1; i < n; ++i)
        if (c[i] > c[best]) best = i;
    double na = 0, nb = 0;
    for (float v : a) na += v * v;
    for (float v : b) nb += v * v;
    const double q = c[best] / std::sqrt(std::max(1e-12, na * nb));
    const long lag = best < n / 2 ? static_cast<long>(best) : static_cast<long>(best) - static_cast<long>(n);
    return {lag, q};
}
}  // namespace

std::vector<AudioSyncResult> syncByAudio(const std::vector<std::string>& paths, TimeUs maxDuration,
                                         const std::function<bool(double)>& progress) {
    std::vector<AudioSyncResult> out(paths.size());
    if (paths.empty()) return out;
    std::vector<float> ref;
    if (!loadMono(paths[0], maxDuration, ref)) {
        for (auto& r : out) r.error = "Kein Ton in der ersten Kamera";
        return out;
    }
    out[0].ok = true;
    out[0].confidence = 1.0;
    const std::vector<float> refEnv = envelope(ref);
    for (std::size_t i = 1; i < paths.size(); ++i) {
        if (progress && !progress(static_cast<double>(i) / static_cast<double>(paths.size()))) break;
        std::vector<float> x;
        if (!loadMono(paths[i], maxDuration, x)) {
            out[i].error = "Kein Ton";
            continue;
        }
        const auto [coarse, q] = xcorr(refEnv, envelope(x));
        // Fein: ±30 ms um den Treffer im Signal selbst
        long bestLag = coarse * (kRate / kEnvRate);
        double bestScore = -1e300;
        const long win = kRate * 30 / 1000;
        const long len = std::min<long>(static_cast<long>(std::min(ref.size(), x.size())), kRate * 20);
        for (long lag = bestLag - win; lag <= bestLag + win; ++lag) {
            // ref[t] ≈ x[t − lag]; Ausschnitt dort, wo beide Ton haben
            const long t0 = std::max<long>(0, lag), t1 = std::min<long>(static_cast<long>(ref.size()), static_cast<long>(x.size()) + lag);
            if (t1 - t0 < kRate) continue;
            double s = 0;
            const long mid = (t0 + t1) / 2, a = std::max(t0, mid - len / 2), b = std::min(t1, a + len);
            for (long t = a; t < b; t += 2) s += ref[static_cast<std::size_t>(t)] * x[static_cast<std::size_t>(t - lag)];
            if (s > bestScore) bestScore = s, bestLag = lag;
        }
        // lag > 0: Kamera i startet später als Kamera 1
        out[i].offset = static_cast<TimeUs>(std::llround(bestLag * 1e6 / kRate));
        out[i].confidence = q;
        out[i].ok = q > 0.05;
        if (!out[i].ok) out[i].error = "Ton passt nicht zusammen";
    }
    return out;
}

}  // namespace loggx

namespace loggx {

std::vector<double> audioLevelsDb(const std::string& path, TimeUs from, TimeUs hop, std::size_t count) {
    std::vector<double> out(count, -120.0);
    AudioReader r;
    constexpr int rate = 16000;
    if (!r.open(path, rate)) return out;
    if (from > 0) r.seek(from);
    const std::size_t win = static_cast<std::size_t>(static_cast<double>(hop) / 1e6 * rate);
    std::vector<float> buf(win * 2);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t n = r.read(buf.data(), win);
        if (n == 0) break;
        double e = 0;
        for (std::size_t k = 0; k < n; ++k) {
            const double m = 0.5 * (buf[k * 2] + buf[k * 2 + 1]);
            e += m * m;
        }
        out[i] = 10 * std::log10(e / static_cast<double>(n) + 1e-12);
        if (n < win) break;
    }
    return out;
}

std::vector<SpeakerCut> speakerCuts(const std::vector<std::vector<double>>& L, const SpeakerCutOptions& o) {
    std::vector<SpeakerCut> cuts;
    const std::size_t cams = L.size();
    if (cams == 0) return cuts;
    std::size_t n = 0;
    for (const auto& l : L) n = std::max(n, l.size());
    // Je Kamera: Rauschboden (10 %) und Sprechpegel (90 %) aus den gültigen Werten
    std::vector<double> floorDb(cams, -120), speechDb(cams, -120);
    for (std::size_t c = 0; c < cams; ++c) {
        std::vector<double> v;
        for (double x : L[c])
            if (x > -119) v.push_back(x);
        if (v.size() < 10) continue;
        std::sort(v.begin(), v.end());
        floorDb[c] = v[v.size() / 10];
        speechDb[c] = v[v.size() * 9 / 10];
    }
    // Wer spricht? (−1 = niemand/unklar); über 0,5 s geglättet
    std::vector<int> who(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        int best = -1;
        double bestScore = -1e9, second = -1e9;
        for (std::size_t c = 0; c < cams; ++c) {
            if (i >= L[c].size() || L[c][i] < -119) continue;
            // Lautstärke in einem kurzen Fenster (±2 Werte), damit Silbenpausen nicht stören
            double e = 0;
            int k = 0;
            for (long d = -2; d <= 2; ++d) {
                const long j = static_cast<long>(i) + d;
                if (j < 0 || j >= static_cast<long>(L[c].size()) || L[c][static_cast<std::size_t>(j)] < -119) continue;
                e += std::pow(10.0, L[c][static_cast<std::size_t>(j)] / 10);
                ++k;
            }
            const double lvl = 10 * std::log10(e / std::max(1, k) + 1e-12);
            if (lvl < floorDb[c] + 6.0) continue;                   // hier spricht niemand
            const double score = lvl - speechDb[c];                 // relativ zum eigenen Sprechpegel
            if (score > bestScore) {
                second = bestScore;
                bestScore = score;
                best = static_cast<int>(c);
            } else {
                second = std::max(second, score);
            }
        }
        if (best >= 0 && bestScore - second >= 2.0) who[i] = best;
    }
    const auto toUs = [&](std::size_t i) { return static_cast<TimeUs>(i) * o.hop; };
    const std::size_t confirm = static_cast<std::size_t>(std::max<TimeUs>(1, o.confirm / o.hop));
    const std::size_t minShot = static_cast<std::size_t>(std::max<TimeUs>(1, o.minShot / o.hop));
    const std::size_t wideAfter = static_cast<std::size_t>(std::max<TimeUs>(1, o.wideAfter / o.hop));
    // Start: wer als Erstes eindeutig spricht (sonst Totale bzw. Kamera 0)
    int cur = o.wideAngle >= 0 ? o.wideAngle : 0;
    for (std::size_t i = 0; i < n; ++i)
        if (who[i] >= 0) {
            cur = who[i];
            break;
        }
    cuts.push_back({0, cur});
    std::size_t shotStart = 0, unclear = 0;
    for (std::size_t i = 0; i < n; ++i) {
        unclear = who[i] < 0 || who[i] == cur ? (who[i] < 0 ? unclear + 1 : 0) : unclear;
        if (i - shotStart < minShot) continue;
        int next = -1;
        std::size_t since = i;
        // Neuer Sprecher, der seit „confirm“ fast durchgehend spricht?
        if (who[i] >= 0 && who[i] != cur) {
            std::size_t hits = 0, a = i + 1 >= confirm ? i + 1 - confirm : 0;
            for (std::size_t j = a; j <= i; ++j) hits += who[j] == who[i] ? 1 : 0;
            if (hits * 10 >= confirm * 7) {
                next = who[i];
                // Schnitt dort, wo er zu sprechen begann
                since = a;
                while (since < i && who[since] != next) ++since;
            }
        } else if (o.wideAngle >= 0 && cur != o.wideAngle && unclear >= wideAfter) {
            next = o.wideAngle;
            since = i + 1 - wideAfter / 2;
        }
        if (next >= 0) {
            since = std::max(since, shotStart + minShot);
            cuts.push_back({toUs(since), next});
            cur = next;
            shotStart = since;
            unclear = 0;
        }
    }
    return cuts;
}

}  // namespace loggx
