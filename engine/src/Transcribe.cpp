// Spracherkennung offline mit whisper.cpp (OpenAI Whisper, MIT) und daraus
// Untertitel als Titel-Clips. Auf dem Mac rechnet whisper.cpp über Metal auf
// der Grafikkarte, sonst auf allen CPU-Kernen.
#include "loggx/engine/Engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <thread>

#ifdef LOGGX_HAVE_WHISPER
#include <whisper.h>
#endif

namespace loggx {

const std::vector<StemModelInfo>& transcribeModels() {
    static const std::vector<StemModelInfo> models = {
        {"whisper-base", "Untertitel – schnell (Whisper Base)", "ggml-base-q5_1.bin",
         "https://github.com/conlog06/loggx-studio-cl/releases/download/ki-modelle/ggml-base-q5_1.bin",
         "422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898", "whisper", 59707625, 0, 0, 0, 1.0},
        {"whisper-small", "Untertitel – genau (Whisper Small)", "ggml-small-q5_1.bin",
         "https://github.com/conlog06/loggx-studio-cl/releases/download/ki-modelle/ggml-small-q5_1.bin",
         "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb", "whisper", 190085487, 0, 0, 0, 1.0},
        {"whisper-turbo", "Untertitel – beste Qualität (Whisper Large v3 Turbo)", "ggml-large-v3-turbo-q5_0.bin",
         "https://github.com/conlog06/loggx-studio-cl/releases/download/ki-modelle/ggml-large-v3-turbo-q5_0.bin",
         "394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2", "whisper", 574041195, 0, 0, 0, 1.0},
    };
    return models;
}

bool transcribeAvailable() {
#ifdef LOGGX_HAVE_WHISPER
    return true;
#else
    return false;
#endif
}

namespace {

// Ton eines Bereichs als Mono, 16 kHz (Whisper-Eingang)
bool loadMono16k(const std::string& path, TimeUs from, TimeUs to, std::vector<float>& out, std::string* error) {
    AudioReader reader;
    if (!reader.open(path, 16000, error)) return false;
    if (from > 0) reader.seek(from);
    const std::size_t maxFrames = to > from ? static_cast<std::size_t>((to - from) * 16000 / kSecond) : static_cast<std::size_t>(16000) * 60 * 180;
    std::vector<float> buf(8192 * 2);
    out.clear();
    while (out.size() < maxFrames) {
        const std::size_t got = reader.read(buf.data(), 8192);
        for (std::size_t i = 0; i < got && out.size() < maxFrames; ++i) out.push_back(0.5f * (buf[i * 2] + buf[i * 2 + 1]));
        if (got < 8192) break;
    }
    return true;
}

bool isPunct(char c) { return c == '.' || c == ',' || c == '!' || c == '?' || c == ':' || c == ';'; }

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// UTF-8-Zeichen zählen (für Zeilenlängen)
std::size_t u8len(const std::string& s) {
    std::size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

}  // namespace

#ifndef LOGGX_HAVE_WHISPER

TranscribeResult transcribe(const std::string&, const std::string&, const TranscribeOptions&, const std::function<bool(double)>&) {
    TranscribeResult r;
    r.error = "Diese Version wurde ohne Spracherkennung gebaut";
    return r;
}

#else

TranscribeResult transcribe(const std::string& mediaPath, const std::string& modelPath, const TranscribeOptions& opt,
                            const std::function<bool(double)>& progress) {
    TranscribeResult r;
    std::vector<float> pcm;
    if (!loadMono16k(mediaPath, opt.from, opt.to, pcm, &r.error)) return r;
    if (pcm.size() < 1600) {
        r.ok = true;   // zu kurz: nichts zu erkennen
        return r;
    }
    static const bool quiet = [] {
        whisper_log_set([](enum ggml_log_level, const char*, void*) {}, nullptr);   // keine Konsolenausgaben
        return true;
    }();
    (void)quiet;
    whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = opt.useGpu;   // Metal (Mac) bzw. andere GPU-Backends, falls eingebaut
    cp.flash_attn = opt.useGpu;
    whisper_context* ctx = whisper_init_from_file_with_params(modelPath.c_str(), cp);
    if (!ctx) {
        r.error = "Sprachmodell konnte nicht geladen werden";
        return r;
    }
    whisper_full_params wp = whisper_full_default_params(opt.beam ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
    if (opt.beam) wp.beam_search.beam_size = 5;
    wp.n_threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
    wp.language = opt.language.empty() ? "auto" : opt.language.c_str();
    wp.detect_language = false;
    wp.translate = opt.translate;
    wp.token_timestamps = true;
    if (!opt.prompt.empty()) wp.initial_prompt = opt.prompt.c_str();
    wp.no_context = false;
    wp.suppress_blank = true;
    wp.suppress_nst = true;   // keine „(Musik)“-Tokens
    wp.print_progress = wp.print_realtime = wp.print_timestamps = wp.print_special = false;
    struct Cb {
        const std::function<bool(double)>* progress;
        bool cancelled = false;
    } cb{&progress};
    wp.progress_callback = [](whisper_context*, whisper_state*, int p, void* u) {
        auto* c = static_cast<Cb*>(u);
        if (*c->progress && !(*c->progress)(p / 100.0)) c->cancelled = true;
    };
    wp.progress_callback_user_data = &cb;
    wp.abort_callback = [](void* u) { return static_cast<Cb*>(u)->cancelled; };
    wp.abort_callback_user_data = &cb;
    const int rc = whisper_full(ctx, wp, pcm.data(), static_cast<int>(pcm.size()));
    if (cb.cancelled) {
        r.cancelled = true;
        whisper_free(ctx);
        return r;
    }
    if (rc != 0) {
        r.error = "Spracherkennung fehlgeschlagen";
        whisper_free(ctx);
        return r;
    }
    r.language = whisper_lang_str(whisper_full_lang_id(ctx));
    const whisper_token eot = whisper_token_eot(ctx);
    const int nSeg = whisper_full_n_segments(ctx);
    for (int s = 0; s < nSeg; ++s) {
        TranscriptSegment seg;
        seg.start = opt.from + whisper_full_get_segment_t0(ctx, s) * 10'000;
        seg.end = opt.from + whisper_full_get_segment_t1(ctx, s) * 10'000;
        seg.text = trim(whisper_full_get_segment_text(ctx, s));
        // Tokens zu Wörtern zusammenfassen (neues Wort beginnt mit Leerzeichen)
        const int nTok = whisper_full_n_tokens(ctx, s);
        for (int t = 0; t < nTok; ++t) {
            const whisper_token_data d = whisper_full_get_token_data(ctx, s, t);
            if (d.id >= eot) continue;   // Sondertokens
            const std::string text = whisper_full_get_token_text(ctx, s, t);
            if (text.empty()) continue;
            const TimeUs t0 = opt.from + d.t0 * 10'000, t1 = opt.from + d.t1 * 10'000;
            const bool newWord = seg.words.empty() || std::isspace(static_cast<unsigned char>(text[0]));
            if (newWord) {
                seg.words.push_back({trim(text), t0, std::max(t0, t1)});
            } else {
                seg.words.back().text += text;
                seg.words.back().end = std::max(seg.words.back().end, t1);
            }
        }
        seg.words.erase(std::remove_if(seg.words.begin(), seg.words.end(), [](const TranscriptWord& w) { return w.text.empty(); }),
                        seg.words.end());
        // Zeiten ordnen und in den Satz einpassen
        for (std::size_t i = 0; i < seg.words.size(); ++i) {
            auto& w = seg.words[i];
            w.start = std::clamp(w.start, seg.start, seg.end);
            if (i > 0) w.start = std::max(w.start, seg.words[i - 1].start);
            w.end = std::clamp(std::max(w.end, w.start + 50'000), w.start, std::max(seg.end, w.start + 50'000));
        }
        if (!seg.text.empty()) r.segments.push_back(std::move(seg));
    }
    whisper_free(ctx);
    r.ok = true;
    return r;
}

#endif

std::vector<Caption> buildCaptions(const std::vector<TranscriptSegment>& segments, const CaptionStyle& style) {
    std::vector<TranscriptWord> words;
    for (const auto& s : segments) {
        if (s.words.empty()) {
            words.push_back({s.text, s.start, s.end});   // ohne Wortzeiten: ganzer Satz
            continue;
        }
        words.insert(words.end(), s.words.begin(), s.words.end());
    }
    std::vector<Caption> out;
    std::size_t i = 0;
    while (i < words.size()) {
        Caption c;
        c.start = words[i].start;
        std::string line;
        std::size_t lines = 1, count = 0;
        std::string text;
        std::size_t j = i;
        for (; j < words.size(); ++j) {
            const TranscriptWord& w = words[j];
            if (j > i) {
                const TimeUs gap = w.start - words[j - 1].end;
                const TimeUs len = w.end - c.start;
                if (gap > 700'000 || len > style.maxDuration || count >= style.maxWords) break;
                const std::size_t add = u8len(line) + 1 + u8len(w.text);
                if (add > style.maxChars) {
                    if (lines >= style.maxLines) break;
                    ++lines;
                    text += "\n";
                    line.clear();
                } else {
                    text += " ";
                    line += " ";
                }
            }
            text += w.text;
            line += w.text;
            ++count;
            c.end = w.end;
            // Satzzeichen: hier umbrechen. Kurze Untertitel (Reels) auch am Komma,
            // lange nur am Satzende – und nur, wenn die Zeile nicht fast leer ist.
            if (!w.text.empty() && isPunct(w.text.back())) {
                const bool shortStyle = style.maxWords <= 4;
                const bool comma = w.text.back() == ',' || w.text.back() == ';' || w.text.back() == ':';
                if ((shortStyle && count >= 1) || (!comma && count >= 2)) {
                    ++j;
                    break;
                }
            }
        }
        if (j == i) ++j;   // Sicherheit: mindestens ein Wort
        c.text = text;
        if (style.upper) {
            std::string u;
            for (unsigned char ch : text) u += static_cast<char>(ch < 0x80 ? std::toupper(ch) : ch);
            // Umlaute (UTF-8, 2 Byte): ä ö ü → Ä Ö Ü
            for (std::size_t k = 0; k + 1 < u.size(); ++k)
                if (static_cast<unsigned char>(u[k]) == 0xC3) {
                    unsigned char& b = reinterpret_cast<unsigned char&>(u[k + 1]);
                    if (b == 0xA4 || b == 0xB6 || b == 0xBC) b = static_cast<unsigned char>(b - 0x20);
                }
            c.text = u;
        }
        c.end = std::max(c.end, c.start + style.minDuration);
        out.push_back(c);
        i = j;
    }
    // Lücken klein halten (ruhiger), aber keine Überlappung
    for (std::size_t k = 0; k + 1 < out.size(); ++k) {
        if (out[k].end > out[k + 1].start) out[k].end = out[k + 1].start;
        else if (out[k + 1].start - out[k].end < 300'000) out[k].end = out[k + 1].start;
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const Caption& c) { return c.end - c.start < 40'000 || c.text.empty(); }), out.end());
    return out;
}

std::string captionsToSrt(const std::vector<Caption>& caps) {
    auto ts = [](TimeUs t) {
        t = std::max<TimeUs>(0, t);
        const long long ms = t / 1000;
        char b[32];
        std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld,%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
        return std::string(b);
    };
    std::string s;
    for (std::size_t i = 0; i < caps.size(); ++i)
        s += std::to_string(i + 1) + "\n" + ts(caps[i].start) + " --> " + ts(caps[i].end) + "\n" + caps[i].text + "\n\n";
    return s;
}

std::vector<Caption> parseSrt(const std::string& text) {
    std::vector<Caption> out;
    std::size_t pos = text.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;   // BOM
    auto nextLine = [&](std::string& line) {
        if (pos >= text.size()) return false;
        std::size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        line = text.substr(pos, e - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = e + 1;
        return true;
    };
    auto parseTs = [](const std::string& s, TimeUs& t) {
        int h = 0, m = 0, sec = 0, ms = 0;
        char sep = 0;
        if (std::sscanf(s.c_str(), "%d:%d:%d%c%d", &h, &m, &sec, &sep, &ms) != 5) return false;
        t = ((static_cast<TimeUs>(h) * 60 + m) * 60 + sec) * kSecond + static_cast<TimeUs>(ms) * 1000;
        return true;
    };
    std::string line;
    while (nextLine(line)) {
        const std::size_t arrow = line.find("-->");
        if (arrow == std::string::npos) continue;
        Caption c;
        if (!parseTs(trim(line.substr(0, arrow)), c.start) || !parseTs(trim(line.substr(arrow + 3)), c.end)) continue;
        std::string body;
        while (nextLine(line) && !trim(line).empty()) body += (body.empty() ? "" : "\n") + trim(line);
        c.text = body;
        if (c.end > c.start && !body.empty()) out.push_back(c);
    }
    return out;
}

std::vector<TranscriptSegment> segmentsOnTimeline(const Clip& c, const std::vector<TranscriptSegment>& segments) {
    const double speed = c.speed > 0 ? c.speed : 1.0;
    auto map = [&](TimeUs t) {
        const TimeUs tl = c.start + static_cast<TimeUs>(static_cast<double>(t - c.in) / speed);
        return std::clamp(tl, c.start, c.start + c.duration);
    };
    std::vector<TranscriptSegment> out;
    for (const auto& s : segments) {
        TranscriptSegment m;
        m.text = s.text;
        m.start = map(s.start);
        m.end = map(s.end);
        for (const auto& w : s.words) {
            TranscriptWord mw{w.text, map(w.start), map(w.end)};
            if (mw.end > mw.start || mw.start < c.start + c.duration) m.words.push_back(mw);
        }
        if (m.end > m.start) out.push_back(std::move(m));
    }
    return out;
}

void applyCaptions(Project& p, const std::vector<Caption>& caps, const Title& look) {
    // Alte Untertitel-Spur(en) leeren; die erste bleibt (oben) erhalten
    Track* track = nullptr;
    for (Track& t : p.tracks)
        if (t.kind == TrackKind::Video && t.name == "Untertitel") {
            t.clips.erase(std::remove_if(t.clips.begin(), t.clips.end(), [](const Clip& x) { return x.kind == ClipKind::Title; }),
                          t.clips.end());
            if (!track) track = &t;
        }
    if (!track) {
        Track nt;
        nt.id = "t" + std::to_string(p.nextId++);
        nt.name = "Untertitel";
        nt.kind = TrackKind::Video;
        track = &*p.tracks.insert(p.tracks.begin(), nt);   // oberste Spur: über allem
    }
    const std::string trackId = track->id;
    for (const Caption& c : caps) {
        const std::string id = p.addTitleClip(trackId, c.start, c.text);
        Clip* clip = p.findClip(id);
        if (!clip) continue;
        clip->start = c.start;
        clip->duration = std::max<TimeUs>(40'000, c.end - c.start);
        Title t = look;
        t.text = c.text;
        clip->title = t;
        clip->fadeIn = clip->fadeOut = 0;
    }
    Track* tr = nullptr;
    for (Track& t : p.tracks)
        if (t.id == trackId) tr = &t;
    if (tr) std::sort(tr->clips.begin(), tr->clips.end(), [](const Clip& a, const Clip& b) { return a.start < b.start; });
}

std::vector<Caption> projectCaptions(const Project& p) {
    std::vector<Caption> out;
    for (const Track& t : p.tracks)
        if (t.name == "Untertitel")
            for (const Clip& c : t.clips)
                if (c.kind == ClipKind::Title) out.push_back({c.title.text, c.start, c.start + c.duration});
    std::sort(out.begin(), out.end(), [](const Caption& a, const Caption& b) { return a.start < b.start; });
    return out;
}

bool isFillerWord(const std::string& raw) {
    std::string w;
    for (unsigned char c : raw)
        if (std::isalpha(c) || c >= 0x80) w += static_cast<char>(c < 0x80 ? std::tolower(c) : c);
    // „äh“ = 0xC3 0xA4 h; Großbuchstaben-Umlaut (Ä = C3 84) auf klein
    for (std::size_t i = 0; i + 1 < w.size(); ++i)
        if (static_cast<unsigned char>(w[i]) == 0xC3 && (static_cast<unsigned char>(w[i + 1]) == 0x84 || static_cast<unsigned char>(w[i + 1]) == 0x96))
            w[i + 1] = static_cast<char>(static_cast<unsigned char>(w[i + 1]) + 0x20);
    static const char* const fillers[] = {"äh", "ähm", "ääh", "äähm", "öh", "öhm", "eh", "ehm", "hm", "hmm", "mhm", "mh",
                                          "uh", "uhm", "um", "umm", "erm", "er", "ah", "ahm"};
    for (const char* f : fillers)
        if (w == f) return true;
    return false;
}

std::vector<TimeRange> findSilences(const std::string& mediaPath, TimeUs from, TimeUs to, const SilenceOptions& opt,
                                    const std::vector<TranscriptWord>& words, std::string* error) {
    std::vector<TimeRange> out;
    // Pegel in 10-ms-Fenstern (Mono, 16 kHz reicht)
    std::vector<float> pcm;
    if (!loadMono16k(mediaPath, from, to, pcm, error)) return out;
    constexpr std::size_t win = 160;   // 10 ms
    const std::size_t n = pcm.size() / win;
    if (n < 10) return out;
    std::vector<double> db(n);
    for (std::size_t i = 0; i < n; ++i) {
        double e = 0;
        for (std::size_t k = 0; k < win; ++k) e += static_cast<double>(pcm[i * win + k]) * pcm[i * win + k];
        db[i] = 10.0 * std::log10(e / win + 1e-12);
    }
    double thr = opt.thresholdDb;
    if (thr == 0.0) {
        // Automatisch: Grundrauschen (10. Perzentil) und Sprache (90.) – Schwelle dazwischen,
        // näher am Rauschen; mindestens 6 dB über dem Rauschen
        std::vector<double> s = db;
        std::sort(s.begin(), s.end());
        const double noise = s[s.size() / 10], speech = s[s.size() * 9 / 10];
        thr = std::max(noise + 6.0, noise + (speech - noise) * 0.3);
        thr = std::min(thr, speech - 6.0);
    }
    // Leise Fenster mit kurzer Glättung (Sprachlücken in Wörtern nicht zählen)
    std::vector<bool> quiet(n);
    for (std::size_t i = 0; i < n; ++i) quiet[i] = db[i] < thr;
    const auto at = [&](std::size_t i) { return from + static_cast<TimeUs>(i) * 10'000; };
    std::size_t i = 0;
    while (i < n) {
        if (!quiet[i]) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < n && quiet[j]) ++j;
        TimeUs s = at(i), e = at(j);
        // Anfang/Ende des Materials: ganze Stille weg (ohne Puffer außen)
        const TimeUs ks = i == 0 ? 0 : opt.keep, ke = j == n ? 0 : opt.keep;
        if (e - s >= opt.minPause && e - s > ks + ke + 40'000) out.push_back({s + ks, e - ke});
        i = j;
    }
    // Füllwörter (aus der Spracherkennung)
    if (opt.fillers) {
        for (const auto& w : words) {
            if (!isFillerWord(w.text) || w.end <= w.start) continue;
            out.push_back({std::max(from, w.start - 30'000), std::min(to > from ? to : w.end + 30'000, w.end + 30'000)});
        }
    }
    // Sortieren und zusammenfassen
    std::sort(out.begin(), out.end(), [](const TimeRange& a, const TimeRange& b) { return a.start < b.start; });
    std::vector<TimeRange> merged;
    for (const auto& r : out) {
        if (r.end <= r.start) continue;
        if (!merged.empty() && r.start <= merged.back().end + 20'000) merged.back().end = std::max(merged.back().end, r.end);
        else merged.push_back(r);
    }
    return merged;
}

std::vector<double> findClicks(const float* mono, std::size_t frames, int rate, double minGap) {
    std::vector<double> out;
    if (!mono || frames == 0 || rate <= 0) return out;
    float peak = 0;
    for (std::size_t i = 0; i < frames; ++i) peak = std::max(peak, std::abs(mono[i]));
    if (peak < 1e-4f) return out;
    // Rauschboden (Median der Beträge) – Klicks müssen deutlich darüber liegen
    std::vector<float> mags(mono, mono + frames);
    for (float& v : mags) v = std::abs(v);
    std::nth_element(mags.begin(), mags.begin() + static_cast<std::ptrdiff_t>(frames / 2), mags.end());
    const float floor = mags[frames / 2];
    const float thr = std::max(peak * 0.3f, floor * 8.0f);
    const std::size_t gap = static_cast<std::size_t>(minGap * rate);
    std::size_t last = 0;
    bool any = false;
    for (std::size_t i = 0; i < frames; ++i)
        if (std::abs(mono[i]) >= thr && (!any || i - last >= gap)) {
            out.push_back(static_cast<double>(i) / rate);
            last = i;
            any = true;
        } else if (std::abs(mono[i]) >= thr) {
            last = i;
        }
    return out;
}

std::vector<TimeRange> speechRanges(const std::vector<TimeRange>& silences, TimeUs from, TimeUs to) {
    std::vector<TimeRange> out;
    TimeUs pos = from;
    for (const auto& s : silences) {
        if (s.start > pos) out.push_back({pos, s.start});
        pos = std::max(pos, s.end);
    }
    if (to > pos) out.push_back({pos, to});
    return out;
}

std::vector<Keyframe> duckingKeys(const std::vector<TimeRange>& speechIn, TimeUs clipStart, TimeUs clipEnd, double baseDb, double duckDb,
                                  TimeUs attack, TimeUs release, TimeUs mergeGap) {
    // Sprache zusammenfassen: kurze Lücken überbrücken, Kurzes (< 0,2 s) ignorieren
    std::vector<TimeRange> sp;
    for (const auto& r : speechIn) {
        if (r.end - r.start < 200'000) continue;
        if (!sp.empty() && r.start - sp.back().end < mergeGap) sp.back().end = std::max(sp.back().end, r.end);
        else sp.push_back(r);
    }
    std::vector<Keyframe> keys;
    const double low = baseDb + duckDb;
    auto add = [&](TimeUs t, double v) {
        t = std::clamp(t, clipStart, clipEnd) - clipStart;
        if (!keys.empty() && t <= keys.back().t) {
            keys.back().value = std::min(keys.back().value, v);   // überlappend: leiser gewinnt
            return;
        }
        keys.push_back({t, v});
    };
    for (const auto& r : sp) {
        if (r.end + release <= clipStart || r.start - attack >= clipEnd) continue;
        add(r.start - attack, baseDb);
        add(r.start, low);
        add(r.end, low);
        add(r.end + release, baseDb);
    }
    if (keys.empty()) return keys;
    // Anfang/Ende des Clips festhalten, doppelte gleiche Werte zusammenziehen
    if (keys.front().t > 0) keys.insert(keys.begin(), {0, baseDb});
    std::vector<Keyframe> clean;
    for (const auto& k : keys)
        if (clean.size() < 2 || !(clean[clean.size() - 1].value == k.value && clean[clean.size() - 2].value == k.value)) clean.push_back(k);
        else clean.back().t = k.t;
    return clean;
}

std::vector<PlacedWord> placeTextWords(const Project& project, const std::vector<TextWord>& words) {
    std::vector<PlacedWord> out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const TextWord& w = words[i];
        const TimeUs mid = (w.src0 + w.src1) / 2;
        bool done = false;
        for (const Track& t : project.tracks) {
            for (const Clip& c : t.clips) {
                if (c.kind != ClipKind::Media || c.assetId != w.assetId || !c.bgOf.empty()) continue;
                const double speed = c.speed > 0 ? c.speed : 1.0;
                const TimeUs srcEnd = c.in + static_cast<TimeUs>(static_cast<double>(c.duration) * speed);
                if (mid < c.in || mid >= srcEnd) continue;
                auto toTl = [&](TimeUs s) { return c.start + static_cast<TimeUs>(static_cast<double>(std::clamp(s, c.in, srcEnd) - c.in) / speed); };
                out.push_back({static_cast<int>(i), toTl(w.src0), toTl(w.src1)});
                done = true;
                break;
            }
            if (done) break;
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const PlacedWord& a, const PlacedWord& b) { return a.start < b.start; });
    return out;
}

TimeRange textCutRange(const std::vector<PlacedWord>& placed, int first, int last, bool tight) {
    if (placed.empty()) return {};
    first = std::clamp(first, 0, static_cast<int>(placed.size()) - 1);
    last = std::clamp(last, first, static_cast<int>(placed.size()) - 1);
    const TimeUs ws = placed[static_cast<std::size_t>(first)].start, we = placed[static_cast<std::size_t>(last)].end;
    const TimeUs prevEnd = first > 0 ? placed[static_cast<std::size_t>(first - 1)].end : std::max<TimeUs>(0, ws - 250'000);
    const bool hasNext = last + 1 < static_cast<int>(placed.size());
    const TimeUs nextStart = hasNext ? placed[static_cast<std::size_t>(last + 1)].start : we + 150'000;
    TimeUs a, b;
    if (tight) {   // einzelnes Füllwort: nur das Wort, Pausen drumherum bleiben
        a = std::max(prevEnd, ws - 30'000);
        b = std::min(nextStart, we + 30'000);
    } else {       // Satzteil: höchstens 0,25 s Pause davor stehen lassen, danach bis kurz vor das nächste Wort
        a = prevEnd + std::min<TimeUs>(std::max<TimeUs>(0, ws - prevEnd), 250'000);
        b = std::max(we, nextStart - 20'000);
    }
    return {a, std::max(a, b)};
}

}  // namespace loggx
