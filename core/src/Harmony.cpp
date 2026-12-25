#include "loggx/core/Harmony.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace loggx {
namespace {
const int kMajor[7] = {0, 2, 4, 5, 7, 9, 11}, kMinor[7] = {0, 2, 3, 5, 7, 8, 10};
const char* const kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "H"};

// Akkordtöne einer Stufe als Halbtöne über C (Grundton zuerst)
std::vector<int> chordTones(const ChordSettings& s, const ChordProgression& p, int degree) {
    const int* scale = s.minor ? kMinor : kMajor;
    std::vector<int> out;
    const int n = s.sevenths || p.blues ? 4 : 3;
    for (int i = 0; i < n; ++i) {
        const int d = degree + i * 2;
        out.push_back(s.root + scale[d % 7] + 12 * (d / 7));
    }
    if (p.blues) {   // Dominantseptakkord (in Moll: Mollseptakkord)
        out[1] = out[0] + (s.minor ? 3 : 4);
        out[2] = out[0] + 7;
        out[3] = out[0] + 10;
    }
    return out;
}

std::string nameOf(const std::vector<int>& t) {
    std::string name = kNames[((t[0] % 12) + 12) % 12];
    const int third = t[1] - t[0], fifth = t[2] - t[0], seventh = t.size() > 3 ? t[3] - t[0] : 0;
    if (third == 3) name += fifth == 6 ? "dim" : "m";
    if (seventh == 10) name += "7";
    if (seventh == 11) name += "maj7";
    return name;
}

// Umkehrung wählen, die dem Zielbereich am nächsten liegt (ruhige Stimmführung)
std::vector<int> voiced(const std::vector<int>& tones, double center) {
    std::vector<int> best;
    double bestDist = 1e9;
    for (int shift = -36; shift <= 96; shift += 12)
        for (std::size_t inv = 0; inv < tones.size(); ++inv) {
            std::vector<int> v = tones;
            for (std::size_t i = 0; i < inv; ++i) v[i] += 12;
            double mean = 0;
            for (int& x : v) x += shift, mean += x;
            mean /= static_cast<double>(v.size());
            const double dist = std::abs(mean - center);
            if (dist < bestDist - 1e-9) {
                bestDist = dist;
                std::sort(v.begin(), v.end());
                best = v;
            }
        }
    return best;
}

int arpIndex(ChordStyle style, int step, int n) {
    if (n <= 1) return 0;
    switch (style) {
        case ChordStyle::ArpDown: return n - 1 - step % n;
        case ChordStyle::ArpUpDown: {
            const int period = 2 * n - 2, k = step % period;
            return k < n ? k : period - k;
        }
        case ChordStyle::ArpRandom: {   // gleichbleibende „Zufalls“-Folge ohne direkte Wiederholung
            unsigned x = 2463534242u;
            int last = -1, cur = 0;
            for (int i = 0; i <= step; ++i) {
                x ^= x << 13;
                x ^= x >> 17;
                x ^= x << 5;
                cur = static_cast<int>(x % static_cast<unsigned>(n));
                if (cur == last) cur = (cur + 1) % n;
                last = cur;
            }
            return cur;
        }
        default: return step % n;
    }
}

std::vector<int> spread(const std::vector<int>& chord, int octaves) {
    std::vector<int> out;
    for (int o = 0; o < std::clamp(octaves, 1, 3); ++o)
        for (int p : chord) out.push_back(p + 12 * o);
    return out;
}

void add(std::vector<Note>& out, int pitch, TimeUs start, TimeUs length, double velocity) {
    if (pitch < 0 || pitch > 127 || length < 1000) return;
    out.push_back({pitch, start, length, std::clamp(velocity, 0.05, 1.0)});
}
}  // namespace

const std::vector<ChordProgression>& chordProgressions() {
    static const std::vector<ChordProgression> list = {
        {"I – V – vi – IV (Pop)", {0, 4, 5, 3}},
        {"vi – IV – I – V (Pop, emotional)", {5, 3, 0, 4}},
        {"I – vi – IV – V (50er)", {0, 5, 3, 4}},
        {"I – IV – V – I (Klassisch)", {0, 3, 4, 0}},
        {"ii – V – I – I (Jazz)", {1, 4, 0, 0}},
        {"i – VI – III – VII (Moll, episch)", {0, 5, 2, 6}},
        {"i – VII – VI – VII (Moll, House)", {0, 6, 5, 6}},
        {"i – iv – VI – v (Moll, ruhig)", {0, 3, 5, 4}},
        {"I – V – vi – iii – IV – I – IV – V (Kanon)", {0, 4, 5, 2, 3, 0, 3, 4}},
        {"12-Takt-Blues", {0, 0, 0, 0, 3, 3, 0, 0, 4, 3, 0, 4}, true},
        {"Nur ein Akkord (I)", {0}},
    };
    return list;
}

namespace {
const ChordProgression& progressionOf(const ChordSettings& s) {
    const auto& list = chordProgressions();
    return list[static_cast<std::size_t>(std::clamp(s.progression, 0, static_cast<int>(list.size()) - 1))];
}
}  // namespace

std::vector<std::string> chordNames(const ChordSettings& s) {
    std::vector<std::string> out;
    const ChordProgression& p = progressionOf(s);
    for (int d : p.degrees) out.push_back(nameOf(chordTones(s, p, d)));
    return out;
}

std::vector<Note> makeChords(const ChordSettings& s, TimeUs beat, TimeUs from, TimeUs length) {
    std::vector<Note> out;
    const auto each = static_cast<TimeUs>(std::max(0.25, s.beatsPerChord) * static_cast<double>(beat));
    if (beat <= 0 || each <= 0 || length <= 0) return out;
    const ChordProgression& p = progressionOf(s);
    const double home = 12.0 * (s.octave + 1) + 4.0;   // Lage
    double center = home;
    const TimeUs end = from + length;
    for (std::size_t i = 0; from + static_cast<TimeUs>(i) * each < end; ++i) {
        const TimeUs a = from + static_cast<TimeUs>(i) * each, b = std::min(end, a + each);
        const std::vector<int> tones = chordTones(s, p, p.degrees[i % p.degrees.size()]);
        const std::vector<int> chord = voiced(tones, center);
        double mean = 0;
        for (int x : chord) mean += x;
        center = 0.5 * home + 0.5 * mean / static_cast<double>(chord.size());   // nicht wegdriften
        const TimeUs gap = std::min<TimeUs>(beat / 16, (b - a) / 8);
        if (s.bass) {
            int low = ((tones[0] % 12) + 12) % 12 + 12 * (s.octave - 1);
            if (low < 24) low += 12;
            add(out, low, a, b - a - gap, s.velocity * 0.9);
        }
        switch (s.style) {
            case ChordStyle::Hold:
                for (int x : chord) add(out, x, a, b - a - gap, s.velocity);
                break;
            case ChordStyle::Strum:
                for (std::size_t k = 0; k < chord.size(); ++k) add(out, chord[k], a + static_cast<TimeUs>(k) * 22'000, b - a - gap - static_cast<TimeUs>(k) * 22'000, s.velocity);
                break;
            case ChordStyle::Quarters:
            case ChordStyle::Offbeat: {
                const TimeUs off = s.style == ChordStyle::Offbeat ? beat / 2 : 0;
                for (TimeUs t = a + off; t < b; t += beat)
                    for (int x : chord) add(out, x, t, std::min(b - t, beat * (off ? 2 : 3) / 5), s.velocity);
                break;
            }
            default: {
                const auto step = static_cast<TimeUs>(std::clamp(s.arpStep, 0.0625, 4.0) * static_cast<double>(beat));
                const std::vector<int> all = spread(chord, s.octaves);
                int k = 0;
                for (TimeUs t = a; t < b; t += step, ++k)
                    add(out, all[static_cast<std::size_t>(arpIndex(s.style, k, static_cast<int>(all.size())))], t, std::min(b - t, step * 9 / 10), s.velocity);
            }
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Note& x, const Note& y) { return x.start < y.start; });
    return out;
}

std::vector<Note> arpeggiate(const std::vector<Note>& notes, ChordStyle style, TimeUs step, int octaves) {
    std::vector<Note> out;
    if (notes.empty() || step < 10'000) return notes;
    TimeUs a = INT64_MAX, b = 0;
    double vel = 0;
    for (const Note& n : notes) {
        a = std::min(a, n.start);
        b = std::max(b, n.start + n.length);
        vel += n.velocity;
    }
    vel /= static_cast<double>(notes.size());
    std::set<int> before;
    int k = 0;
    for (TimeUs t = a; t < b; t += step, ++k) {
        std::set<int> now;   // was klingt in diesem Schritt (Mitte zählt, damit Lücken nicht stören)
        for (const Note& n : notes)
            if (n.start <= t + step / 4 && n.start + n.length > t + step / 4) now.insert(n.pitch);
        if (now.empty()) {
            before.clear();
            continue;
        }
        if (now != before) k = 0;
        before = now;
        const std::vector<int> all = spread({now.begin(), now.end()}, octaves);
        add(out, all[static_cast<std::size_t>(arpIndex(style, k, static_cast<int>(all.size())))], t, std::min(b - t, step * 9 / 10), vel);
    }
    return out;
}

int snapToScale(std::vector<Note>& notes, int root, bool minor) {
    const int* scale = minor ? kMinor : kMajor;
    const auto inScale = [&](int pitch) {
        const int d = (((pitch - root) % 12) + 12) % 12;
        return std::find(scale, scale + 7, d) != scale + 7;
    };
    int changed = 0;
    for (Note& n : notes) {
        if (inScale(n.pitch)) continue;
        n.pitch += inScale(n.pitch - 1) && n.pitch > 0 ? -1 : 1;   // eine Tonleiter hat nie zwei Lücken nebeneinander
        ++changed;
    }
    return changed;
}

}  // namespace loggx
