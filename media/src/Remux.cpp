// HLS-Streams (.m3u8) ohne Neukodieren in MP4 übernehmen
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

#include "FFmpegUtil.h"
#include "loggx/media/Media.h"

namespace loggx {

namespace {
bool isUrl(const std::string& s) {
    const auto p = s.find("://");
    return p != std::string::npos && p > 1 && p < 10;
}
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

bool isHlsSource(const std::string& src) {
    const std::string l = lower(src);
    const std::string noQuery = l.substr(0, l.find('?'));
    const bool m3u = noQuery.size() > 5 && (noQuery.ends_with(".m3u8") || noQuery.ends_with(".m3u"));
    if (isUrl(src)) return noQuery.ends_with(".m3u8") || l.find("m3u8") != std::string::npos;
    if (!m3u) return false;
    std::ifstream in(std::filesystem::path(std::u8string(src.begin(), src.end())), std::ios::binary);
    std::string line;
    for (int i = 0; i < 64 && std::getline(in, line); ++i)
        if (line.rfind("#EXT-X-", 0) == 0) return true;
    return false;
}

RemuxResult remuxToMp4(const std::string& input, const std::string& output, const std::function<void(double)>& progress,
                       const std::atomic<bool>* cancel, double maxSeconds) {
    RemuxResult r;
    ff::quietLogs();
    avformat_network_init();
    AVDictionary* opts = nullptr;
    // HLS lädt Segmente über weitere Protokolle; lokale Segmente mit beliebiger Endung
    av_dict_set(&opts, "protocol_whitelist", "file,http,https,tcp,tls,crypto,data,httpproxy", 0);
    av_dict_set(&opts, "allowed_extensions", "ALL", 0);
    av_dict_set(&opts, "extension_picky", "0", 0);   // FFmpeg ≥ 7: Segmente mit anderer Endung zulassen
    av_dict_set(&opts, "rw_timeout", "20000000", 0);   // 20 s ohne Daten = Fehler
    AVFormatContext* in = nullptr;
    int rc = avformat_open_input(&in, input.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
        r.error = ff::errorText(rc);
        return r;
    }
    if ((rc = avformat_find_stream_info(in, nullptr)) < 0) {
        r.error = ff::errorText(rc);
        avformat_close_input(&in);
        return r;
    }
    // Beste Variante: höchste Video-Bitrate (bzw. Auflösung), dazu der beste Ton
    int vIdx = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (in->nb_programs > 1) {
        std::int64_t best = -1;
        for (unsigned p = 0; p < in->nb_programs; ++p)
            for (unsigned k = 0; k < in->programs[p]->nb_stream_indexes; ++k) {
                const AVStream* st = in->streams[in->programs[p]->stream_index[k]];
                if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
                std::int64_t score = static_cast<std::int64_t>(st->codecpar->width) * st->codecpar->height * 1000 + st->codecpar->bit_rate / 1000;
                if (const AVDictionaryEntry* e = av_dict_get(in->programs[p]->metadata, "variant_bitrate", nullptr, 0)) score += std::atoll(e->value) / 1000;
                if (score > best) {
                    best = score;
                    vIdx = static_cast<int>(in->programs[p]->stream_index[k]);
                }
            }
    }
    int aIdx = av_find_best_stream(in, AVMEDIA_TYPE_AUDIO, -1, vIdx >= 0 ? vIdx : -1, nullptr, 0);
    if (aIdx < 0) aIdx = av_find_best_stream(in, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (vIdx < 0 && aIdx < 0) {
        r.error = "Keine Bild- oder Tonspur";
        avformat_close_input(&in);
        return r;
    }
    // Nur gewählte Streams laden (spart Daten bei mehreren Varianten)
    for (unsigned i = 0; i < in->nb_streams; ++i)
        in->streams[i]->discard = (static_cast<int>(i) == vIdx || static_cast<int>(i) == aIdx) ? AVDISCARD_DEFAULT : AVDISCARD_ALL;

    const double total = in->duration > 0 ? static_cast<double>(in->duration) / AV_TIME_BASE : 0.0;
    r.live = total <= 0.0;
    // Passen die Codecs in MP4? Sonst Matroska (z. B. PCM-Ton)
    std::string target = output;
    const char* container = "mp4";
    for (int idx : {vIdx, aIdx})
        if (idx >= 0 && (avformat_query_codec(av_guess_format("mp4", nullptr, nullptr), in->streams[idx]->codecpar->codec_id, FF_COMPLIANCE_NORMAL) != 1 ||
                         (in->streams[idx]->codecpar->codec_id >= AV_CODEC_ID_PCM_S16LE && in->streams[idx]->codecpar->codec_id < AV_CODEC_ID_ADPCM_IMA_QT))) {
            container = "matroska";
            const auto dot = target.find_last_of('.');
            const auto slash = target.find_last_of("/\\");
            target = (dot != std::string::npos && (slash == std::string::npos || dot > slash) ? target.substr(0, dot) : target) + ".mkv";
        }
    r.path = target;
    AVFormatContext* out = nullptr;
    if ((rc = avformat_alloc_output_context2(&out, nullptr, container, target.c_str())) < 0 || !out) {
        r.error = ff::errorText(rc);
        avformat_close_input(&in);
        return r;
    }
    int map[2] = {-1, -1};   // 0 Video, 1 Ton → Ausgabe-Index
    const int srcIdx[2] = {vIdx, aIdx};
    for (int k = 0; k < 2; ++k) {
        if (srcIdx[k] < 0) continue;
        const AVStream* s = in->streams[srcIdx[k]];
        AVStream* o = avformat_new_stream(out, nullptr);
        avcodec_parameters_copy(o->codecpar, s->codecpar);
        o->codecpar->codec_tag = 0;
        o->time_base = s->time_base;
        if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) o->avg_frame_rate = s->avg_frame_rate;
        map[k] = o->index;
    }
    auto fail = [&](int code) {
        r.error = ff::errorText(code);
        if (out && !(out->oformat->flags & AVFMT_NOFILE) && out->pb) avio_closep(&out->pb);
        avformat_free_context(out);
        avformat_close_input(&in);
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(std::u8string(target.begin(), target.end())), ec);
        return r;
    };
    if ((rc = avio_open(&out->pb, target.c_str(), AVIO_FLAG_WRITE)) < 0) return fail(rc);
    if ((rc = avformat_write_header(out, nullptr)) < 0) return fail(rc);

    AVPacket* pkt = av_packet_alloc();
    constexpr std::int64_t kUnset = std::numeric_limits<std::int64_t>::min();
    std::int64_t startUs = kUnset;
    // Je Spur: Versatz für Sprünge (Segmente mit #EXT-X-DISCONTINUITY beginnen
    // oft wieder bei 0), letzte Zeit und Dauer des letzten Pakets
    std::int64_t shiftUs[2] = {0, 0}, lastUs[2] = {kUnset, kUnset}, lastDurUs[2] = {0, 0}, lastOut[2] = {kUnset, kUnset};
    double done = 0.0;
    bool cancelled = false;
    while ((rc = av_read_frame(in, pkt)) >= 0 || rc == AVERROR(EAGAIN)) {
        if (rc == AVERROR(EAGAIN)) continue;
        const int k = pkt->stream_index == vIdx ? 0 : pkt->stream_index == aIdx ? 1 : -1;
        if (k < 0 || pkt->dts == AV_NOPTS_VALUE) {
            av_packet_unref(pkt);
            continue;
        }
        const AVStream* s = in->streams[pkt->stream_index];
        AVStream* o = out->streams[map[k]];
        const std::int64_t rawUs = av_rescale_q(pkt->dts, s->time_base, ff::kMicro);
        std::int64_t tUs = rawUs + shiftUs[k];
        if (lastUs[k] != kUnset && (tUs < lastUs[k] - 1000 || tUs > lastUs[k] + 5'000'000)) {
            const std::int64_t want = lastUs[k] + std::max<std::int64_t>(1, lastDurUs[k]);
            shiftUs[k] += want - tUs;
            tUs = want;
        }
        lastDurUs[k] = pkt->duration > 0 ? av_rescale_q(pkt->duration, s->time_base, ff::kMicro) : (lastUs[k] != kUnset ? tUs - lastUs[k] : 0);
        lastUs[k] = tUs;
        if (startUs == kUnset) startUs = tUs;
        const std::int64_t ptsUs = pkt->pts != AV_NOPTS_VALUE ? av_rescale_q(pkt->pts, s->time_base, ff::kMicro) + shiftUs[k] : tUs;
        pkt->dts = av_rescale_q(tUs - startUs, ff::kMicro, o->time_base);
        pkt->pts = av_rescale_q(std::max(ptsUs, tUs) - startUs, ff::kMicro, o->time_base);
        pkt->duration = av_rescale_q(pkt->duration, s->time_base, o->time_base);
        if (lastOut[k] != kUnset && pkt->dts <= lastOut[k]) pkt->dts = lastOut[k] + 1;
        if (pkt->pts < pkt->dts) pkt->pts = pkt->dts;
        lastOut[k] = pkt->dts;
        pkt->stream_index = map[k];
        pkt->pos = -1;
        done = std::max(done, static_cast<double>(tUs - startUs) / 1e6);
        if ((rc = av_interleaved_write_frame(out, pkt)) < 0) {
            av_packet_free(&pkt);
            return fail(rc);
        }
        if (progress) progress(r.live ? std::min(1.0, done / maxSeconds) : std::clamp(done / std::max(0.1, total), 0.0, 1.0));
        if ((cancel && cancel->load()) || done >= maxSeconds) {
            cancelled = cancel && cancel->load();
            break;
        }
    }
    av_packet_free(&pkt);
    if (rc < 0 && rc != AVERROR_EOF && done <= 0.0) return fail(rc);
    // Abbruch bei Video-Dateien (nicht live): Datei verwerfen
    if (cancelled && !r.live) {
        RemuxResult x = fail(AVERROR_EXIT);
        x.error = "Abgebrochen";
        return x;
    }
    av_write_trailer(out);
    avio_closep(&out->pb);
    avformat_free_context(out);
    avformat_close_input(&in);
    r.seconds = done;
    r.ok = done > 0.0;
    if (!r.ok) r.error = "Keine Daten empfangen";
    return r;
}

bool makeProxy(const std::string& input, const std::string& output, int maxHeight, const std::function<void(double)>& progress,
               const std::atomic<bool>* cancel, std::string* error) {
    MediaAsset a;
    if (!probeMedia(input, a) || !a.hasVideo || a.width <= 0 || a.height <= 0) {
        if (error) *error = "Kein Video";
        return false;
    }
    VideoReader r;
    if (!r.open(input)) {
        if (error) *error = "Video nicht lesbar";
        return false;
    }
    const double k = std::min(1.0, static_cast<double>(maxHeight) / a.height);
    ExportSettings s;
    s.path = output;
    s.width = std::max(2, static_cast<int>(std::lround(a.width * k)) & ~1);
    s.height = std::max(2, static_cast<int>(std::lround(a.height * k)) & ~1);
    const double fps = a.fps > 1 ? a.fps : 30.0;
    s.fpsNum = static_cast<int>(std::lround(fps * 1000));
    s.fpsDen = 1000;
    s.audio = false;
    s.codec = ExportSettings::Codec::H264;
    s.quality = 1;   // zügig
    s.gop = 12;      // kurze GOP: schnelles Springen
    Exporter e;
    if (!e.open(s, error)) return false;
    std::vector<std::uint8_t> px;
    const std::int64_t frames = static_cast<std::int64_t>(static_cast<double>(a.duration) / 1e6 * fps);
    for (std::int64_t f = 0; f < frames; ++f) {
        if (cancel && cancel->load()) {
            if (error) *error = "Abgebrochen";
            return false;
        }
        const TimeUs t = static_cast<TimeUs>(static_cast<double>(f) * 1e6 / fps);
        if (!r.frameAt(t, s.width, s.height, px) || !e.writeVideoFrame(px.data())) {
            if (f == 0) {
                if (error) *error = "Bild nicht lesbar";
                return false;
            }
            break;
        }
        if (progress && f % 10 == 0) progress(static_cast<double>(f) / static_cast<double>(std::max<std::int64_t>(1, frames)));
    }
    return e.finish(error);
}

}  // namespace loggx
