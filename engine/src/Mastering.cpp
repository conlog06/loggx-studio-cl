// Mastering-Assistent: misst die Lautheit (LUFS nach ITU-R BS.1770, mit
// Gating), formt den Klang leicht (Bass straffen, etwas Glanz), bringt den
// Mix auf die Ziel-Lautheit und begrenzt die Spitzen (Limiter mit Vorschau).
#include <algorithm>
#include <cmath>
#include <complex>

#include "../../third_party/pocketfft/pocketfft_hdronly.h"
#include "loggx/media/Media.h"

#include "AudioFx.h"
#include "loggx/engine/Engine.h"

namespace loggx {

double measureLufs(const std::vector<float>& stereo, int rate) {
    // K-Filter: Höhenanhebung (+4 dB ab ~1,7 kHz) und Hochpass (~38 Hz)
    Biquad shelf, hp;
    shelf.design(Biquad::Type::HighShelf, 1681.97, 4.0, 0.707, rate);
    hp.design(Biquad::Type::HighPass, 38.13, 0.0, 0.5, rate);
    const std::size_t frames = stereo.size() / 2;
    const std::size_t block = static_cast<std::size_t>(rate * 0.4), step = static_cast<std::size_t>(rate * 0.1);
    if (frames < block) return -70.0;
    std::vector<double> sq(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        double e = 0;
        for (int c = 0; c < 2; ++c) {
            const double y = hp.process(shelf.process(stereo[i * 2 + c], c), c);
            e += y * y;
        }
        sq[i] = e;
    }
    // 400-ms-Blöcke mit 75 % Überlappung
    std::vector<double> blocks;
    double sum = 0;
    for (std::size_t i = 0; i < block; ++i) sum += sq[i];
    for (std::size_t start = 0; start + block <= frames; start += step) {
        if (start > 0) {
            for (std::size_t i = start - step; i < start; ++i) sum -= sq[i];
            for (std::size_t i = start + block - step; i < start + block; ++i) sum += sq[i];
        }
        blocks.push_back(sum / static_cast<double>(block));
    }
    auto lufs = [](double ms) { return -0.691 + 10.0 * std::log10(std::max(ms, 1e-12)); };
    double total = 0;
    int n = 0;
    for (double b : blocks)
        if (lufs(b) > -70.0) total += b, ++n;   // absolutes Gate
    if (n == 0) return -70.0;
    const double relGate = lufs(total / n) - 10.0;   // relatives Gate
    total = 0;
    n = 0;
    for (double b : blocks)
        if (lufs(b) > -70.0 && lufs(b) > relGate) total += b, ++n;
    return n == 0 ? -70.0 : lufs(total / n);
}

namespace {
constexpr double kBands[10] = {31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
}

std::vector<double> octaveBandsDb(const std::vector<float>& st, int rate) {
    // Mittleres Spektrum (FFT 8192, Hann, Mitte) in Oktavbänder, relativ zum Mittel 250 Hz–4 kHz
    constexpr int N = 8192;
    const std::size_t frames = st.size() / 2;
    std::vector<double> acc(N / 2 + 1, 0.0);
    std::vector<float> buf(N);
    std::vector<std::complex<float>> spec(N / 2 + 1);
    const pocketfft::shape_t shape = {static_cast<std::size_t>(N)};
    const pocketfft::stride_t rs = {sizeof(float)}, cs = {sizeof(std::complex<float>)};
    int count = 0;
    // höchstens ~600 Fenster, gleichmäßig verteilt
    const std::size_t hop = std::max<std::size_t>(N / 2, frames / 600);
    for (std::size_t a = 0; a + N <= frames; a += hop) {
        double e = 0;
        for (int i = 0; i < N; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2 * 3.14159265358979 * i / N);
            const float m = 0.5f * (st[(a + static_cast<std::size_t>(i)) * 2] + st[(a + static_cast<std::size_t>(i)) * 2 + 1]);
            buf[static_cast<std::size_t>(i)] = static_cast<float>(m * w);
            e += static_cast<double>(m) * m;
        }
        if (e / N < 1e-7) continue;   // Stille nicht mitzählen
        pocketfft::r2c(shape, rs, cs, 0, pocketfft::FORWARD, buf.data(), spec.data(), 1.0f);
        for (std::size_t k = 0; k < spec.size(); ++k) acc[k] += std::norm(spec[k]);
        ++count;
    }
    std::vector<double> bands(10, -120.0);
    if (count == 0) return bands;
    for (int b = 0; b < 10; ++b) {
        const double lo = kBands[b] / std::sqrt(2.0), hi = kBands[b] * std::sqrt(2.0);
        double e = 0;
        for (std::size_t k = 1; k < acc.size(); ++k) {
            const double f = static_cast<double>(k) * rate / N;
            if (f >= lo && f < hi) e += acc[k];
        }
        bands[static_cast<std::size_t>(b)] = 10 * std::log10(e / count + 1e-20);
    }
    double ref = 0;
    for (int b = 3; b <= 7; ++b) ref += bands[static_cast<std::size_t>(b)];
    ref /= 5;
    for (double& x : bands) x -= ref;
    return bands;
}

ReferenceProfile analyzeReference(const std::string& path, int rate) {
    ReferenceProfile p;
    AudioReader reader;
    if (!reader.open(path, rate, &p.error)) return p;
    std::vector<float> st, buf(8192 * 2);
    const std::size_t maxFrames = static_cast<std::size_t>(rate) * 60 * 10;
    for (;;) {
        const std::size_t got = reader.read(buf.data(), 8192);
        st.insert(st.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(got * 2));
        if (got < 8192 || st.size() / 2 > maxFrames) break;
    }
    if (st.size() / 2 < static_cast<std::size_t>(rate) * 5) {
        p.error = "Referenz zu kurz (mindestens 5 Sekunden)";
        return p;
    }
    p.lufs = measureLufs(st, rate);
    p.bandsDb = octaveBandsDb(st, rate);
    p.ok = p.lufs > -60;
    if (!p.ok) p.error = "Referenz ist (fast) still";
    return p;
}

MasteringResult masterAudio(std::vector<float>& stereo, int rate, MasteringPreset preset, const ReferenceProfile* reference) {
    MasteringResult r;
    r.lufsBefore = measureLufs(stereo, rate);
    if (preset == MasteringPreset::Off || r.lufsBefore <= -69.0) {
        r.lufsAfter = r.lufsBefore;
        return r;
    }
    const bool useRef = preset == MasteringPreset::Reference && reference && reference->ok && reference->bandsDb.size() == 10;
    if (preset == MasteringPreset::Reference && !useRef) preset = MasteringPreset::Streaming;
    double target = preset == MasteringPreset::Club ? -9.0 : preset == MasteringPreset::Podcast ? -16.0 : -14.0;
    if (useRef) {
        target = std::clamp(reference->lufs, -20.0, -6.0);
        // Klang angleichen: Unterschied je Oktave, geglättet, höchstens ±6 dB
        const auto mine = octaveBandsDb(stereo, rate);
        std::vector<double> diff(10);
        for (int b = 0; b < 10; ++b)
            diff[static_cast<std::size_t>(b)] = mine[static_cast<std::size_t>(b)] < -100 ? 0.0 : reference->bandsDb[static_cast<std::size_t>(b)] - mine[static_cast<std::size_t>(b)];
        std::vector<double> smooth(10);
        for (int b = 0; b < 10; ++b) {
            const double l = diff[static_cast<std::size_t>(std::max(0, b - 1))], m = diff[static_cast<std::size_t>(b)],
                         h = diff[static_cast<std::size_t>(std::min(9, b + 1))];
            smooth[static_cast<std::size_t>(b)] = std::clamp(0.25 * l + 0.5 * m + 0.25 * h, -6.0, 6.0) * 0.8;   // nicht ganz angleichen
        }
        r.eqDb = smooth;
        std::vector<Biquad> eq(10);
        for (int b = 0; b < 10; ++b) {
            const double f = std::min(kBands[b], rate * 0.45);
            eq[static_cast<std::size_t>(b)].design(b == 0 ? Biquad::Type::LowShelf : b == 9 ? Biquad::Type::HighShelf : Biquad::Type::Peak,
                                                   b == 0 ? 45.0 : b == 9 ? 11000.0 : f, smooth[static_cast<std::size_t>(b)], 1.0, rate);
        }
        const std::size_t frames = stereo.size() / 2;
        for (std::size_t i = 0; i < frames; ++i)
            for (int c = 0; c < 2; ++c) {
                float x = stereo[i * 2 + c];
                for (auto& q : eq) x = q.process(x, c);
                stereo[i * 2 + c] = x;
            }
    }
    const double ceiling = preset == MasteringPreset::Podcast ? std::pow(10.0, -1.5 / 20.0) : std::pow(10.0, -1.0 / 20.0);
    const std::size_t frames = stereo.size() / 2;
    // 1) Klangformung: Rumpeln weg, Bass straffen, etwas Luft (mit Referenz: nur Rumpeln)
    Biquad rumble, low, air;
    rumble.design(Biquad::Type::HighPass, 28.0, 0.0, 0.707, rate);
    low.design(Biquad::Type::LowShelf, 90.0, useRef ? 0.0 : preset == MasteringPreset::Podcast ? -2.0 : 0.8, 0.707, rate);
    air.design(Biquad::Type::HighShelf, 10000.0, useRef ? 0.0 : preset == MasteringPreset::Podcast ? 0.5 : 1.5, 0.707, rate);
    for (std::size_t i = 0; i < frames; ++i)
        for (int c = 0; c < 2; ++c)
            stereo[i * 2 + c] = air.process(low.process(rumble.process(stereo[i * 2 + c], c), c), c);
    // 2) Auf Ziel-Lautheit bringen; der Limiter nimmt danach etwas weg → zweimal anpassen
    double gainDb = target - measureLufs(stereo, rate);
    std::vector<float> work;
    for (int pass = 0; pass < 2; ++pass) {
        work = stereo;
        const float g = static_cast<float>(std::pow(10.0, gainDb / 20.0));
        for (float& x : work) x *= g;
        // 3) Limiter: 5 ms Vorschau, weiches Lösen (80 ms), Decke −1 dBFS
        const std::size_t look = static_cast<std::size_t>(rate * 0.005);
        const double release = std::exp(-1.0 / (rate * 0.08));
        std::vector<float> peak(frames);
        for (std::size_t i = 0; i < frames; ++i) peak[i] = std::max(std::abs(work[i * 2]), std::abs(work[i * 2 + 1]));
        // gleitendes Maximum über die Vorschau
        std::vector<float> ahead(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            float m = 0;
            for (std::size_t j = i; j < std::min(frames, i + look); ++j) m = std::max(m, peak[j]);
            ahead[i] = m;
        }
        double env = 1.0;
        for (std::size_t i = 0; i < frames; ++i) {
            const double need = ahead[i] > ceiling ? ceiling / ahead[i] : 1.0;
            env = need < env ? need : 1.0 - (1.0 - env) * release;
            env = std::min(env, need);
            r.maxReductionDb = std::max(r.maxReductionDb, -20.0 * std::log10(env));
            work[i * 2] = static_cast<float>(std::clamp(work[i * 2] * env, -ceiling, ceiling));
            work[i * 2 + 1] = static_cast<float>(std::clamp(work[i * 2 + 1] * env, -ceiling, ceiling));
        }
        const double got = measureLufs(work, rate);
        if (pass == 0) gainDb += std::clamp(target - got, 0.0, 3.0);   // Limiter-Verlust ausgleichen (max. 3 dB)
        r.lufsAfter = got;
    }
    r.gainDb = gainDb;
    stereo.swap(work);
    return r;
}

}  // namespace loggx
