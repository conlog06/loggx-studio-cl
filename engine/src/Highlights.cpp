// Highlights für Shorts aus dem Transkript finden
#include <algorithm>
#include <cmath>
#include <cctype>

#include "loggx/engine/Engine.h"

namespace loggx {

namespace {

std::string lowerWord(const std::string& w) {
    std::string out;
    for (std::size_t i = 0; i < w.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(w[i]);
        if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
        else if (c >= 0x80) {
            // Umlaute: Ä Ö Ü → ä ö ü (UTF-8, zweites Byte − 0x20 → + 0x20)
            if (c == 0xC3 && i + 1 < w.size()) {
                unsigned char d = static_cast<unsigned char>(w[i + 1]);
                if (d >= 0x80 && d <= 0x9E) d = static_cast<unsigned char>(d + 0x20);
                out += static_cast<char>(c);
                out += static_cast<char>(d);
                ++i;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

bool endsSentence(const std::string& w) {
    for (auto it = w.rbegin(); it != w.rend(); ++it) {
        if (*it == ' ' || *it == '"' || *it == '\'' || *it == ')') continue;
        return *it == '.' || *it == '!' || *it == '?';
    }
    return false;
}

bool hookWord(const std::string& l) {
    static const char* const words[] = {
        // Deutsch
        "warum", "wieso", "wie", "was", "geheim", "geheimnis", "wichtig", "fehler", "nie", "niemals", "immer", "krass", "unglaublich",
        "verrückt", "wahnsinn", "tipp", "trick", "achtung", "stopp", "ehrlich", "wirklich", "endlich", "plötzlich", "problem", "lösung",
        "beste", "besten", "schlechteste", "größte", "erste", "letzte", "niemand", "jeder", "sofort", "musst", "solltest",
        // Englisch
        "why", "how", "what", "secret", "important", "mistake", "never", "always", "crazy", "insane", "unbelievable", "tip", "trick",
        "honestly", "really", "finally", "suddenly", "problem", "best", "worst", "biggest", "first", "last", "nobody", "everyone", "must",
        "should", "stop", "wow"};
    for (const char* w : words)
        if (l == w) return true;
    return false;
}

bool weakStart(const std::string& l) {
    static const char* const words[] = {"und", "aber", "also", "oder", "dann", "weil", "denn", "das", "ja", "äh", "ähm",
                                        "and", "but", "so", "or", "then", "because", "uh", "um", "yeah"};
    for (const char* w : words)
        if (l == w) return true;
    return false;
}

bool laughter(const std::string& w) {
    const std::string l = lowerWord(w);
    return l.find("lach") != std::string::npos || l.find("laugh") != std::string::npos || l == "haha" || l == "hahaha";
}

}  // namespace

std::vector<Highlight> findHighlights(const std::vector<HighlightWord>& W, TimeUs minLen, TimeUs maxLen, int count) {
    std::vector<Highlight> out;
    const std::size_t n = W.size();
    if (n < 5) return out;
    // Satzanfänge: erstes Wort, Absatz, nach Satzende oder nach Pause > 0,8 s
    std::vector<bool> starts(n, false), ends(n, false);
    starts[0] = true;
    for (std::size_t i = 0; i < n; ++i) {
        if (i > 0 && (W[i].paragraph || endsSentence(W[i - 1].text) || W[i].start - W[i - 1].end > 800'000)) starts[i] = true;
        if (endsSentence(W[i].text) || i + 1 == n || W[i + 1].start - W[i].end > 800'000) ends[i] = true;
    }
    std::vector<std::string> low(n);
    for (std::size_t i = 0; i < n; ++i) low[i] = lowerWord(W[i].text);
    struct Cand {
        std::size_t a, b;
        double score;
        std::string reason;
    };
    std::vector<Cand> cands;
    for (std::size_t a = 0; a < n; ++a) {
        if (!starts[a]) continue;
        double pauses = 0;
        int hooks = 0, excl = 0, laughs = 0, questionsEarly = 0, hooksEarly = 0;
        for (std::size_t b = a; b < n; ++b) {
            const TimeUs len = W[b].end - W[a].start;
            if (len > maxLen) break;
            if (b > a) {
                const double gap = static_cast<double>(W[b].start - W[b - 1].end) / 1e6;
                if (gap > 0.6) pauses += gap - 0.6;
            }
            const bool early = W[b].start - W[a].start < 5'000'000;
            if (hookWord(low[b])) ++hooks, hooksEarly += early ? 1 : 0;
            if (W[b].text.find('!') != std::string::npos) ++excl;
            if (W[b].text.find('?') != std::string::npos && early) ++questionsEarly;
            if (laughter(W[b].text)) ++laughs;
            if (!ends[b] || len < minLen) continue;
            const double sec = static_cast<double>(len) / 1e6;
            const double words = static_cast<double>(b - a + 1);
            const double wps = words / sec;
            double score = 0;
            std::string reason;
            score += std::min(1.0, wps / 2.6);                               // dicht gesprochen
            score -= std::min(0.6, pauses / sec * 3.0);                       // lange Pausen kosten
            if (questionsEarly > 0) score += 0.35, reason += "Frage am Anfang, ";
            else if (hooksEarly > 0) score += 0.25, reason += "starker Einstieg, ";
            score += std::min(0.4, 0.12 * (hooks + excl) / (sec / 10.0));    // starke Wörter/Ausrufe je 10 s
            if (laughs > 0) score += 0.3, reason += "Lachen, ";
            if (excl > 0) reason += "Ausrufe, ";
            if (weakStart(low[a])) score -= 0.25;                             // beginnt mitten im Gedanken
            // leicht zur Mitte der gewünschten Länge hin
            const double mid = static_cast<double>(minLen + maxLen) / 2e6;
            score -= 0.15 * std::abs(sec - mid) / std::max(1.0, mid);
            if (wps > 2.0) reason += "dicht gesprochen, ";
            cands.push_back({a, b, score, reason});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& x, const Cand& y) { return x.score > y.score; });
    for (const Cand& c : cands) {
        if (static_cast<int>(out.size()) >= count) break;
        const TimeUs s = W[c.a].start, e = W[c.b].end;
        bool overlap = false;
        for (const Highlight& h : out) overlap = overlap || (s < h.end && e > h.start);
        if (overlap) continue;
        Highlight h;
        h.start = std::max<TimeUs>(0, s - 150'000);
        h.end = e + 300'000;
        h.score = c.score;
        for (std::size_t i = c.a; i <= c.b && i < c.a + 14; ++i) h.preview += (i > c.a ? " " : "") + W[i].text;
        if (c.b >= c.a + 14) h.preview += " …";
        h.reason = c.reason.size() > 2 ? c.reason.substr(0, c.reason.size() - 2) : std::string("ganze Sätze");
        out.push_back(std::move(h));
    }
    return out;
}

}  // namespace loggx
