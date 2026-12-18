// Playlists (M3U/M3U8) und Tracklist für DJ-Mitschnitte
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "loggx/engine/Dj.h"

namespace loggx {

namespace fs = std::filesystem;

namespace {

fs::path upath(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}
std::string ustr(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

bool validUtf8(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (n < 0 || i + static_cast<std::size_t>(n) >= s.size() + (n == 0 ? 1 : 0)) return false;
        for (int k = 1; k <= n; ++k)
            if ((static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]) >> 6) != 2) return false;
        i += static_cast<std::size_t>(n) + 1;
    }
    return true;
}

std::string latin1ToUtf8(const std::string& s) {
    std::string out;
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80) out += ch;
        else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) ++a;
    return s.substr(a);
}

std::string percentDecode(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

bool isUrl(const std::string& s) {
    const auto p = s.find("://");
    return p != std::string::npos && p > 1 && p < 10;
}

std::string clock(double seconds, bool hours) {
    const long long t = static_cast<long long>(std::floor(std::max(0.0, seconds)));
    char buf[32];
    if (hours || t >= 3600) std::snprintf(buf, sizeof buf, "%lld:%02lld:%02lld", t / 3600, t / 60 % 60, t % 60);
    else std::snprintf(buf, sizeof buf, "%02lld:%02lld", t / 60, t % 60);
    return buf;
}

std::string cueEscape(const std::string& s) {
    std::string out;
    for (char c : s) out += c == '"' ? '\'' : c;
    return out;
}

}  // namespace

std::vector<PlaylistItem> readM3u(const std::string& file, std::string* error, bool* hls) {
    std::vector<PlaylistItem> out;
    if (hls) *hls = false;
    std::ifstream in(upath(file), std::ios::binary);
    if (!in) {
        if (error) *error = "Datei nicht lesbar";
        return out;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string data = ss.str();
    if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF && static_cast<unsigned char>(data[1]) == 0xBB &&
        static_cast<unsigned char>(data[2]) == 0xBF)
        data.erase(0, 3);
    if (!validUtf8(data)) data = latin1ToUtf8(data);
    const fs::path base = upath(file).parent_path();
    PlaylistItem pending;
    bool havePending = false;
    std::istringstream lines(data);
    std::string line;
    while (std::getline(lines, line)) {
        line = trim(line);
        if (line.empty()) continue;
        if (line.rfind("#EXT-X-", 0) == 0) {   // HLS-Stream, keine Playlist
            if (hls) *hls = true;
            out.clear();
            if (error) *error = "HLS-Stream (Video/Audio), keine Playlist";
            return out;
        }
        if (line.rfind("#EXTINF:", 0) == 0) {
            pending = {};
            const std::string rest = line.substr(8);
            const auto comma = rest.find(',');
            try {
                pending.duration = std::stod(rest.substr(0, comma));
            } catch (...) {
                pending.duration = -1;
            }
            if (comma != std::string::npos) {
                const std::string name = trim(rest.substr(comma + 1));
                const auto dash = name.find(" - ");
                if (dash != std::string::npos) {
                    pending.artist = trim(name.substr(0, dash));
                    pending.title = trim(name.substr(dash + 3));
                } else {
                    pending.title = name;
                }
            }
            havePending = true;
            continue;
        }
        if (line[0] == '#') continue;
        PlaylistItem item = havePending ? pending : PlaylistItem{};
        havePending = false;
        std::string p = line;
        if (p.rfind("file://", 0) == 0) {
            p = percentDecode(p.substr(7));
            if (p.rfind("localhost/", 0) == 0) p = p.substr(9);
            // file:///C:/… → C:/…
            if (p.size() > 2 && p[0] == '/' && p[2] == ':') p = p.substr(1);
        }
        if (isUrl(p)) {
            item.path = p;
        } else {
            std::replace(p.begin(), p.end(), '\\', '/');
            fs::path fp = upath(p);
            // Windows-Laufwerk (C:/…) gilt auch unter anderen Systemen als absolut
            const bool drive = p.size() > 2 && p[1] == ':' && p[2] == '/';
            // „/…“ gilt überall als absolut (unter Windows: Laufwerk der Liste)
            if (!fp.is_absolute() && !drive && p[0] != '/') fp = base / fp;
            item.path = drive ? p : ustr(fp.lexically_normal());
        }
        out.push_back(std::move(item));
    }
    if (out.empty() && error) *error = "Keine Einträge";
    return out;
}

bool writeM3u(const std::string& file, const std::vector<PlaylistItem>& items, bool relative, std::string* error) {
    std::ofstream o(upath(file), std::ios::binary | std::ios::trunc);
    if (!o) {
        if (error) *error = "Datei nicht schreibbar";
        return false;
    }
    const fs::path base = upath(file).parent_path();
    o << "#EXTM3U\n";
    for (const PlaylistItem& it : items) {
        const std::string name = it.artist.empty() ? it.title : it.artist + " - " + it.title;
        if (!name.empty() || it.duration >= 0)
            o << "#EXTINF:" << (it.duration >= 0 ? static_cast<long long>(std::lround(it.duration)) : -1) << ',' << name << '\n';
        std::string p = it.path;
        if (relative && !isUrl(p) && !base.empty()) {
            const fs::path rel = upath(p).lexically_relative(base);
            if (!rel.empty() && rel.native().find(fs::path("..").native()) != 0) p = ustr(rel);
        }
        o << p << '\n';
    }
    o.flush();
    if (!o) {
        if (error) *error = "Schreiben fehlgeschlagen";
        return false;
    }
    return true;
}

void DjTracklist::reset() {
    m_state = {};
    m_entries.clear();
}

void DjTracklist::update(double now, int deck, const std::string& path, const std::string& title, const std::string& artist, bool audible) {
    State& s = m_state[static_cast<std::size_t>(deck & 1)];
    if (s.path != path) {   // neuer Track im Deck
        s = {};
        s.path = path;
    }
    if (path.empty()) return;
    if (audible) {
        if (s.since < 0) s.since = now;
        if (s.last >= 0) s.audible += std::max(0.0, std::min(now - s.last, 1.0));
        s.last = now;
        if (!s.logged && s.audible >= kMinAudible) {
            s.logged = true;
            // derselbe Track direkt nochmal (z. B. wieder ins Deck geladen): nicht doppelt
            if (m_entries.empty() || m_entries.back().path != path) {
                m_entries.push_back({s.since, path, title, artist});
                std::stable_sort(m_entries.begin(), m_entries.end(), [](const DjTracklistEntry& a, const DjTracklistEntry& b) { return a.start < b.start; });
            }
        }
    } else {
        s.last = -1;
        if (!s.logged) s.since = -1, s.audible = 0;
    }
}

std::string DjTracklist::text() const {
    std::string out;
    const bool hours = !m_entries.empty() && m_entries.back().start >= 3600;
    char num[32];
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        const auto& e = m_entries[i];
        std::snprintf(num, sizeof num, "%02zu. ", i + 1);
        out += num + clock(e.start, hours) + "  " + (e.artist.empty() ? e.title : e.artist + " – " + e.title) + "\n";
    }
    return out;
}

std::string DjTracklist::cueSheet(const std::string& audioFile, const std::string& title) const {
    std::string out = "PERFORMER \"LXStudio\"\nTITLE \"" + cueEscape(title) + "\"\nFILE \"" + cueEscape(ustr(upath(audioFile).filename())) + "\" WAVE\n";
    char buf[64];
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        const auto& e = m_entries[i];
        const double t = i == 0 ? 0.0 : e.start;   // erster Track ab Anfang
        const long long frames = static_cast<long long>(std::floor(t * 75.0));
        std::snprintf(buf, sizeof buf, "  TRACK %02zu AUDIO\n", i + 1);
        out += buf;
        out += "    TITLE \"" + cueEscape(e.title) + "\"\n";
        if (!e.artist.empty()) out += "    PERFORMER \"" + cueEscape(e.artist) + "\"\n";
        std::snprintf(buf, sizeof buf, "    INDEX 01 %02lld:%02lld:%02lld\n", frames / 75 / 60, frames / 75 % 60, frames % 75);
        out += buf;
    }
    return out;
}

}  // namespace loggx
