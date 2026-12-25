#include "loggx/media/Media.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <filesystem>
#include <thread>
#include <vector>

#include "ColorConv.h"
#include "FFmpegUtil.h"

namespace loggx {

namespace {

// Standbild-Formate, die FFmpeg als "Video mit einem Frame" öffnet.
bool isStillFormat(const AVFormatContext* fmt, const AVStream* st) {
    const std::string name = fmt->iformat && fmt->iformat->name ? fmt->iformat->name : "";
    if (name.find("image2") != std::string::npos || name.find("_pipe") != std::string::npos)
        return true;
    return st->nb_frames == 1 && fmt->duration <= 0;
}

// Decoder-Kandidaten: AV1 zuerst über dav1d (FFmpegs eigener AV1-Decoder
// braucht Hardware-Beschleunigung und liefert sonst keine Bilder), danach
// alle übrigen Decoder für diesen Codec.
std::vector<const AVCodec*> decoderCandidates(AVCodecID id) {
    std::vector<const AVCodec*> list;
    if (id == AV_CODEC_ID_AV1)
        if (const AVCodec* d = avcodec_find_decoder_by_name("libdav1d")) list.push_back(d);
    if (const AVCodec* d = avcodec_find_decoder(id))
        if (std::find(list.begin(), list.end(), d) == list.end()) list.push_back(d);
    void* it = nullptr;
    while (const AVCodec* c = av_codec_iterate(&it))
        if (c->id == id && av_codec_is_decoder(c) && std::find(list.begin(), list.end(), c) == list.end()) list.push_back(c);
    return list;
}

// ---- Hardware-Dekodierung
std::atomic<bool> g_hwDecode{true};

// Bevorzugte Gerätetypen je System
std::vector<AVHWDeviceType> hwTypes() {
#if defined(__APPLE__)
    return {AV_HWDEVICE_TYPE_VIDEOTOOLBOX};
#elif defined(_WIN32)
    return {AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2};
#else
    return {AV_HWDEVICE_TYPE_VAAPI};
#endif
}

// Ein Gerät pro Typ für alle Decoder (Anlegen kostet Zeit); nullptr = keins
AVBufferRef* sharedHwDevice(AVHWDeviceType type) {
    static std::mutex m;
    static std::map<int, AVBufferRef*> devices;   // nie freigegeben (Programmende)
    std::lock_guard<std::mutex> lock(m);
    auto it = devices.find(type);
    if (it == devices.end()) {
        AVBufferRef* dev = nullptr;
        if (av_hwdevice_ctx_create(&dev, type, nullptr, nullptr, 0) < 0) dev = nullptr;
        it = devices.emplace(type, dev).first;
    }
    return it->second;
}

enum AVPixelFormat pickHwFormat(AVCodecContext* ctx, const enum AVPixelFormat* fmts) {
    const auto want = static_cast<AVPixelFormat>(reinterpret_cast<std::intptr_t>(ctx->opaque));
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == want) return *p;
    // Hardware lehnt dieses Video ab (z. B. Profil): erstes Software-Format
    for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*p);
        if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *p;
    }
    return AV_PIX_FMT_NONE;
}

// Hängt ein Hardware-Gerät an den Decoder, wenn der Codec das kann.
// Rückgabe: Hardware-Pixelformat oder AV_PIX_FMT_NONE.
AVPixelFormat attachHw(AVCodecContext* ctx, const AVCodec* codec) {
    for (AVHWDeviceType type : hwTypes()) {
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) break;
            if (!(cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) || cfg->device_type != type) continue;
            AVBufferRef* dev = sharedHwDevice(type);
            if (!dev) break;
            ctx->hw_device_ctx = av_buffer_ref(dev);
            ctx->opaque = reinterpret_cast<void*>(static_cast<std::intptr_t>(cfg->pix_fmt));
            ctx->get_format = pickHwFormat;
            return cfg->pix_fmt;
        }
    }
    return AV_PIX_FMT_NONE;
}

bool openDecoder(AVFormatContext* fmt, int streamIndex, AVCodecContext** out, std::string* error,
                 AVPixelFormat* hwFormat = nullptr) {
    const AVStream* st = fmt->streams[streamIndex];
    const auto candidates = decoderCandidates(st->codecpar->codec_id);
    if (candidates.empty()) {
        if (error) *error = std::string("Kein Decoder für ") + avcodec_get_name(st->codecpar->codec_id) + " vorhanden";
        return false;
    }
    int rc = -1;
    for (const AVCodec* codec : candidates) {
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        if (!ctx) return false;
        rc = avcodec_parameters_to_context(ctx, st->codecpar);
        AVPixelFormat hw = AV_PIX_FMT_NONE;
        if (rc >= 0) {
            ctx->pkt_timebase = st->time_base;
            ctx->thread_count = 0;   // FFmpeg wählt die Thread-Zahl
            // Hardware nur bei großen Bildern: kleine dekodiert die CPU schneller,
            // als das Zurückkopieren dauert
            if (hwFormat && g_hwDecode.load() && st->codecpar->width * st->codecpar->height >= 1280 * 720) {
                hw = attachHw(ctx, codec);
                if (hw != AV_PIX_FMT_NONE) ctx->thread_count = 1;
            }
            rc = avcodec_open2(ctx, codec, nullptr);
        }
        if (hwFormat) *hwFormat = rc >= 0 ? hw : AV_PIX_FMT_NONE;
        if (rc >= 0) {
            *out = ctx;
            return true;
        }
        avcodec_free_context(&ctx);
    }
    if (error) *error = ff::errorText(rc);
    return false;
}

}  // namespace

void setHardwareDecoding(bool on) { g_hwDecode = on; }
bool hardwareDecoding() { return g_hwDecode.load(); }

std::string hardwareDecoderName() {
    for (AVHWDeviceType type : hwTypes())
        if (sharedHwDevice(type)) return av_hwdevice_get_type_name(type);
    return {};
}

// ------------------------------------------------------------------ probe

bool readTags(const std::string& path, MediaTags& out) {
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
    auto get = [&](const char* key) -> std::string {
        if (const AVDictionaryEntry* e = av_dict_get(fmt->metadata, key, nullptr, 0))
            if (e->value && *e->value) return e->value;
        for (unsigned i = 0; i < fmt->nb_streams; ++i)   // Ogg/Opus: Tags am Datenstrom
            if (const AVDictionaryEntry* e = av_dict_get(fmt->streams[i]->metadata, key, nullptr, 0))
                if (e->value && *e->value) return e->value;
        return {};
    };
    {
        out.title = get("title");
        out.artist = get("artist");
        out.album = get("album");
        out.genre = get("genre");
    }
    avformat_close_input(&fmt);
    return true;
}

bool probeMedia(const std::string& path, MediaAsset& out, std::string* error) {
    if (isRawPhoto(path)) {
        // RAW: entwickeltes TIFF verwenden, Name des Originals behalten
        const std::string tiff = developRaw(path, error);
        if (tiff.empty()) return false;
        if (!probeMedia(tiff, out, error)) return false;
        const auto fileName = std::filesystem::path(std::u8string(path.begin(), path.end())).filename().u8string();
        out.name.assign(fileName.begin(), fileName.end());
        out.sourcePath = path;
        return true;
    }
    ff::quietLogs();
    AVFormatContext* fmt = nullptr;
    int rc = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr);
    if (rc < 0) {
        if (error) *error = ff::errorText(rc);
        return false;
    }
    rc = avformat_find_stream_info(fmt, nullptr);
    if (rc < 0) {
        if (error) *error = ff::errorText(rc);
        avformat_close_input(&fmt);
        return false;
    }

    MediaAsset a;
    a.path = path;
    const auto fileName = std::filesystem::path(std::u8string(path.begin(), path.end()))
                              .filename().u8string();
    a.name.assign(fileName.begin(), fileName.end());

    const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int au = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (v >= 0 && !(fmt->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        const AVStream* st = fmt->streams[v];
        a.hasVideo = true;
        a.videoCodec = avcodec_get_name(st->codecpar->codec_id);
        a.hdr = st->codecpar->color_trc == AVCOL_TRC_SMPTE2084 ? "PQ" : st->codecpar->color_trc == AVCOL_TRC_ARIB_STD_B67 ? "HLG" : "";
        a.width = st->codecpar->width;
        a.height = st->codecpar->height;
        const AVRational sar = st->sample_aspect_ratio;
        if (sar.num > 0 && sar.den > 0 && sar.num != sar.den)
            a.width = static_cast<int>(av_rescale(a.width, sar.num, sar.den));
        const AVRational fr = av_guess_frame_rate(fmt, const_cast<AVStream*>(st), nullptr);
        a.fps = fr.num > 0 && fr.den > 0 ? av_q2d(fr) : 0.0;
        a.isStill = isStillFormat(fmt, st);
    }
    a.hasAudio = au >= 0;
    if (!a.isStill && fmt->duration > 0)
        a.duration = av_rescale_q(fmt->duration, AVRational{1, AV_TIME_BASE}, ff::kMicro);
    avformat_close_input(&fmt);

    if (!a.hasVideo && !a.hasAudio) {
        if (error) *error = "Datei enthält weder Video noch Audio";
        return false;
    }
    if (!a.isStill && a.duration <= 0) {
        if (error) *error = "Dauer der Datei ist unbekannt";
        return false;
    }
    a.id = out.id;
    out = std::move(a);
    return true;
}

// ------------------------------------------------------------ VideoReader

struct VideoReader::Impl {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    AVFrame* frame = nullptr;     // zuletzt dekodiertes Bild
    AVFrame* scratch = nullptr;
    AVPacket* pkt = nullptr;
    SwsContext* sws = nullptr;
    int stream = -1;
    TimeUs startOffset = 0;       // start_time des Streams
    TimeUs framePts = 0;
    TimeUs frameEnd = 0;
    TimeUs nominalFrameDur = 33'333;
    bool haveFrame = false;
    bool eof = false;
    bool still = false;
    bool alpha = false;
    AVPixelFormat hwFormat = AV_PIX_FMT_NONE;   // != NONE: Hardware-Decoder aktiv
    bool hwFailed = false;                       // Hardware hat versagt → Software
    AVFrame* hwTmp = nullptr;

    // Cache des zuletzt skalierten Bilds.
    TimeUs cachePts = -1;
    int cacheW = 0, cacheH = 0;
    int swsKey[6] = {0, 0, -1, 0, 0, 0};   // Quelle w/h/Format, Ziel w/h/Format
    std::vector<std::uint8_t> cache;
    std::vector<std::uint16_t> wide;    // 16-Bit-Zwischenbild für HDR-Umrechnung
    ColorTarget target = ColorTarget::Sdr;
    ColorTarget cacheTarget = ColorTarget::Sdr;
    std::string transfer;               // "PQ", "HLG" oder leer

    ~Impl() { close(); }

    void close() {
        sws_freeContext(sws);
        sws = nullptr;
        av_frame_free(&frame);
        av_frame_free(&scratch);
        av_frame_free(&hwTmp);
        av_packet_free(&pkt);
        avcodec_free_context(&dec);
        if (fmt) avformat_close_input(&fmt);
        haveFrame = false;
    }

    // Dekodiert das nächste Bild nach `scratch`. false = Dateiende oder Fehler.
    bool decodeNext() {
        for (;;) {
            int rc = avcodec_receive_frame(dec, scratch);
            if (rc >= 0) return true;
            if (rc != AVERROR(EAGAIN)) return false;   // EOF oder Fehler

            for (;;) {
                rc = av_read_frame(fmt, pkt);
                if (rc < 0) {
                    avcodec_send_packet(dec, nullptr);   // Decoder leeren
                    break;
                }
                if (pkt->stream_index == stream) {
                    rc = avcodec_send_packet(dec, pkt);
                    av_packet_unref(pkt);
                    if (rc >= 0 || rc == AVERROR(EAGAIN)) break;
                    // Defekte Pakete überspringen und weiterlesen.
                    continue;
                }
                av_packet_unref(pkt);
            }
        }
    }

    // Hardware-Bild in den Arbeitsspeicher holen (NV12/P010 → wie Software weiter)
    bool downloadHw() {
        if (hwFormat == AV_PIX_FMT_NONE || scratch->format != hwFormat) return true;
        if (!hwTmp) hwTmp = av_frame_alloc();
        av_frame_unref(hwTmp);
        if (av_hwframe_transfer_data(hwTmp, scratch, 0) < 0) return false;
        av_frame_copy_props(hwTmp, scratch);
        av_frame_unref(scratch);
        av_frame_move_ref(scratch, hwTmp);
        return true;
    }

    // Auf Software umsteigen (Decoder neu öffnen) und t erneut anfahren
    bool fallbackToSoftware() {
        if (hwFormat == AV_PIX_FMT_NONE) return false;
        hwFailed = true;
        avcodec_free_context(&dec);
        hwFormat = AV_PIX_FMT_NONE;
        if (!openDecoder(fmt, stream, &dec, nullptr, nullptr)) return false;
        haveFrame = false;
        cachePts = -1;
        return true;
    }

    void acceptScratch() {
        const AVRational tb = fmt->streams[stream]->time_base;
        std::int64_t pts = scratch->best_effort_timestamp;
        TimeUs ptsUs = pts == AV_NOPTS_VALUE ? frameEnd
                                             : av_rescale_q(pts, tb, ff::kMicro) - startOffset;
        TimeUs dur = scratch->duration > 0 ? av_rescale_q(scratch->duration, tb, ff::kMicro)
                                           : nominalFrameDur;
        if (dur <= 0) dur = nominalFrameDur;
        av_frame_unref(frame);
        av_frame_move_ref(frame, scratch);
        framePts = ptsUs;
        frameEnd = ptsUs + dur;
        haveFrame = true;
    }

    void seekTo(TimeUs t) {
        const AVRational tb = fmt->streams[stream]->time_base;
        const std::int64_t ts = av_rescale_q(std::max<TimeUs>(0, t) + startOffset, ff::kMicro, tb);
        av_seek_frame(fmt, stream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(dec);
        haveFrame = false;
        eof = false;
    }

    // Stellt sicher, dass `frame` das Bild für Zeitpunkt t enthält.
    bool advanceTo(TimeUs t) {
        if (still) {
            if (haveFrame) return true;
            if (!decodeNext()) return false;
            acceptScratch();
            return true;
        }
        // Rückwärts oder weiter Sprung nach vorn: neu positionieren.
        if (!haveFrame || t < framePts || t > frameEnd + 2 * kSecond) seekTo(t);

        while (!haveFrame || t >= frameEnd) {
            if (eof) break;                       // hinter dem Ende: letztes Bild halten
            if (!decodeNext()) {
                // Hardware liefert gar nichts: einmal in Software versuchen
                if (!haveFrame && hwFormat != AV_PIX_FMT_NONE && fallbackToSoftware()) {
                    seekTo(t);
                    continue;
                }
                eof = true;
                break;
            }
            if (!downloadHw()) {
                if (fallbackToSoftware()) {
                    seekTo(t);
                    continue;
                }
                return false;
            }
            acceptScratch();
        }
        return haveFrame;
    }
};

VideoReader::VideoReader() : d(std::make_unique<Impl>()) {}
VideoReader::~VideoReader() = default;

bool VideoReader::open(const std::string& path, std::string* error) {
    ff::quietLogs();
    d->close();
    int rc = avformat_open_input(&d->fmt, path.c_str(), nullptr, nullptr);
    if (rc >= 0) rc = avformat_find_stream_info(d->fmt, nullptr);
    if (rc < 0) {
        if (error) *error = ff::errorText(rc);
        d->close();
        return false;
    }
    d->stream = av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (d->stream < 0) {
        if (error) *error = "Keine Videospur";
        d->close();
        return false;
    }
    d->hwFailed = false;
    if (!openDecoder(d->fmt, d->stream, &d->dec, error, &d->hwFormat)) {
        d->close();
        return false;
    }
    AVStream* st = d->fmt->streams[d->stream];
    d->frame = av_frame_alloc();
    d->scratch = av_frame_alloc();
    d->pkt = av_packet_alloc();
    d->startOffset = st->start_time == AV_NOPTS_VALUE
                         ? 0 : av_rescale_q(st->start_time, st->time_base, ff::kMicro);
    const AVRational fr = av_guess_frame_rate(d->fmt, st, nullptr);
    if (fr.num > 0 && fr.den > 0)
        d->nominalFrameDur = av_rescale(kSecond, fr.den, fr.num);
    d->still = isStillFormat(d->fmt, st);
    const AVPixFmtDescriptor* desc =
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(st->codecpar->format));
    d->alpha = desc && (desc->flags & AV_PIX_FMT_FLAG_ALPHA);
    d->transfer = st->codecpar->color_trc == AVCOL_TRC_SMPTE2084 ? "PQ" : st->codecpar->color_trc == AVCOL_TRC_ARIB_STD_B67 ? "HLG" : "";
    d->eof = false;
    d->cachePts = -1;
    return true;
}

bool VideoReader::isOpen() const { return d->fmt != nullptr; }
bool VideoReader::hasAlpha() const { return d->alpha; }
bool VideoReader::hardwareAccelerated() const { return d->hwFormat != AV_PIX_FMT_NONE; }
void VideoReader::setColorTarget(ColorTarget target) { d->target = target; }
std::string VideoReader::hdrTransfer() const { return d->transfer; }

TimeUs VideoReader::frameTime() const { return d->framePts; }
TimeUs VideoReader::frameEnd() const { return d->frameEnd; }

bool VideoReader::frameAt(TimeUs t, int w, int h, std::vector<std::uint8_t>& rgba) {
    if (!d->fmt || w <= 0 || h <= 0) return false;
    if (!d->advanceTo(t)) return false;

    const std::size_t bytes = static_cast<std::size_t>(w) * h * 4;
    if (d->cachePts == d->framePts && d->cacheW == w && d->cacheH == h && d->cacheTarget == d->target &&
        d->cache.size() == bytes) {
        rgba = d->cache;
        return true;
    }

    const AVFrame* f = d->frame;
    // HDR-Quelle oder HLG-Ziel: erst 16 Bit, dann umrechnen
    const color::Transfer tf = f->color_trc == AVCOL_TRC_SMPTE2084 ? color::Transfer::Pq
                               : f->color_trc == AVCOL_TRC_ARIB_STD_B67 ? color::Transfer::Hlg : color::Transfer::Sdr;
    const bool wide = tf != color::Transfer::Sdr || d->target == ColorTarget::Hlg;
    const AVPixelFormat dstFormat = wide ? AV_PIX_FMT_RGBA64LE : AV_PIX_FMT_RGBA;
    // Skalierer mit mehreren Threads (FFmpeg ≥ 5); bei 4K-Quellen spürbar schneller.
    const int key[6] = {f->width, f->height, f->format, w, h, static_cast<int>(dstFormat)};
    if (!d->sws || !std::equal(key, key + 6, d->swsKey)) {
        sws_freeContext(d->sws);
        d->sws = nullptr;
#if LIBSWSCALE_VERSION_MAJOR >= 6
        if (SwsContext* c = sws_alloc_context()) {
            av_opt_set_int(c, "srcw", f->width, 0);
            av_opt_set_int(c, "srch", f->height, 0);
            av_opt_set_int(c, "src_format", f->format, 0);
            av_opt_set_int(c, "dstw", w, 0);
            av_opt_set_int(c, "dsth", h, 0);
            av_opt_set_int(c, "dst_format", dstFormat, 0);
            av_opt_set_int(c, "sws_flags", SWS_BILINEAR, 0);
            av_opt_set_int(c, "threads", std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 16), 0);
            if (sws_init_context(c, nullptr, nullptr) >= 0)
                d->sws = c;
            else
                sws_freeContext(c);
        }
#endif
        if (!d->sws)
            d->sws = sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format), w, h,
                                    dstFormat, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!d->sws) return false;
        std::copy(key, key + 6, d->swsKey);
    }
    // Farbmatrix und Pegelbereich der Quelle beachten. Ohne Angabe gilt wie
    // üblich BT.709 ab 720 Zeilen, sonst BT.601.
    int matrix = f->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
    switch (f->colorspace) {
        case AVCOL_SPC_BT709: matrix = SWS_CS_ITU709; break;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: matrix = SWS_CS_ITU601; break;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: matrix = SWS_CS_BT2020; break;
        default: break;
    }
    sws_setColorspaceDetails(d->sws, sws_getCoefficients(matrix),
                             f->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
                             sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    d->cache.resize(bytes);
    // Ziel des Skalierers: direkt das 8-Bit-Bild oder das 16-Bit-Zwischenbild
    if (wide) d->wide.resize(static_cast<std::size_t>(w) * h * 4);
    std::uint8_t* target = wide ? reinterpret_cast<std::uint8_t*>(d->wide.data()) : d->cache.data();
    const int lineBytes = w * (wide ? 8 : 4);
    const std::size_t targetBytes = static_cast<std::size_t>(lineBytes) * h;
    std::uint8_t* dst[4] = {target, nullptr, nullptr, nullptr};
    int dstStride[4] = {lineBytes, 0, 0, 0};
#if LIBSWSCALE_VERSION_MAJOR >= 6
    // sws_scale_frame nutzt die Threads; das Ziel zeigt direkt in unseren Puffer.
    AVFrame* out = av_frame_alloc();
    bool scaled = false;
    if (out) {
        out->format = dstFormat;
        out->width = w;
        out->height = h;
        out->buf[0] = av_buffer_create(target, static_cast<int>(targetBytes), [](void*, std::uint8_t*) {}, nullptr, 0);
        if (out->buf[0]) {
            out->data[0] = target;
            out->linesize[0] = lineBytes;
            scaled = sws_scale_frame(d->sws, out, f) >= 0;
        }
        av_frame_free(&out);
    }
    if (!scaled) sws_scale(d->sws, f->data, f->linesize, 0, f->height, dst, dstStride);
#else
    sws_scale(d->sws, f->data, f->linesize, 0, f->height, dst, dstStride);
#endif
    if (wide)
        color::convert16(d->wide.data(), d->cache.data(), static_cast<std::size_t>(w) * h, tf,
                         f->color_primaries == AVCOL_PRI_BT2020, d->target == ColorTarget::Hlg);
    d->cacheTarget = d->target;
    d->cachePts = d->framePts;
    d->cacheW = w;
    d->cacheH = h;
    rgba = d->cache;
    return true;
}

// ------------------------------------------------------------ AudioReader

struct AudioReader::Impl {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    SwrContext* swr = nullptr;
    int stream = -1;
    int outRate = 48000;
    TimeUs startOffset = 0;
    bool eof = false;

    // Nach einem Seek: Samples vor der Zielposition verwerfen.
    bool skipping = false;
    std::int64_t targetSample = 0;     // Zielposition in Ausgabe-Samples
    std::int64_t nextSample = 0;       // Position des nächsten dekodierten Samples

    std::vector<float> fifo;           // interleaved stereo
    std::size_t fifoPos = 0;
    std::vector<float> convert;

    ~Impl() { close(); }

    void close() {
        swr_free(&swr);
        av_frame_free(&frame);
        av_packet_free(&pkt);
        avcodec_free_context(&dec);
        if (fmt) avformat_close_input(&fmt);
    }

    bool setupResampler() {
        swr_free(&swr);
        // Null-initialisieren: av_channel_layout_copy() gibt das Ziel vorher
        // frei – mit zufälligem Inhalt wäre das ein ungültiger Zeiger.
        AVChannelLayout out{};
        av_channel_layout_default(&out, 2);
        AVChannelLayout in{};
        if (dec->ch_layout.nb_channels > 0 && dec->ch_layout.order != AV_CHANNEL_ORDER_UNSPEC)
            av_channel_layout_copy(&in, &dec->ch_layout);
        else
            av_channel_layout_default(&in, std::max(1, dec->ch_layout.nb_channels));
        int rc = swr_alloc_set_opts2(&swr, &out, AV_SAMPLE_FMT_FLT, outRate, &in,
                                     dec->sample_fmt, dec->sample_rate, 0, nullptr);
        av_channel_layout_uninit(&in);
        if (rc < 0 || !swr) return false;
        return swr_init(swr) >= 0;
    }

    void pushConverted(const float* data, int frames, std::int64_t firstSample) {
        int skip = 0;
        if (skipping) {
            if (firstSample + frames <= targetSample) return;       // komplett davor
            skip = static_cast<int>(std::max<std::int64_t>(0, targetSample - firstSample));
            skipping = false;
        }
        fifo.insert(fifo.end(), data + skip * 2, data + frames * 2);
    }

    // Dekodiert weiter, bis neue Samples im FIFO liegen. false = Dateiende.
    bool decodeMore() {
        for (;;) {
            int rc = avcodec_receive_frame(dec, frame);
            if (rc >= 0) {
                const AVRational tb = fmt->streams[stream]->time_base;
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE && skipping) {
                    // Nur direkt nach einem Seek dem Zeitstempel vertrauen;
                    // danach wird lückenlos weitergezählt.
                    const TimeUs us =
                        av_rescale_q(frame->best_effort_timestamp, tb, ff::kMicro) - startOffset;
                    nextSample = av_rescale(us, outRate, kSecond);
                }
                const int maxOut = swr_get_out_samples(swr, frame->nb_samples);
                convert.resize(static_cast<std::size_t>(std::max(maxOut, 0)) * 2);
                std::uint8_t* outPtr = reinterpret_cast<std::uint8_t*>(convert.data());
                const int n = swr_convert(swr, &outPtr, maxOut,
                                          const_cast<const std::uint8_t**>(frame->extended_data),
                                          frame->nb_samples);
                av_frame_unref(frame);
                if (n > 0) {
                    const std::size_t before = fifo.size();
                    pushConverted(convert.data(), n, nextSample);
                    nextSample += n;
                    if (fifo.size() > before) return true;
                }
                continue;
            }
            if (rc != AVERROR(EAGAIN)) return false;

            for (;;) {
                rc = av_read_frame(fmt, pkt);
                if (rc < 0) {
                    avcodec_send_packet(dec, nullptr);
                    break;
                }
                if (pkt->stream_index == stream) {
                    rc = avcodec_send_packet(dec, pkt);
                    av_packet_unref(pkt);
                    if (rc >= 0 || rc == AVERROR(EAGAIN)) break;
                    continue;
                }
                av_packet_unref(pkt);
            }
        }
    }
};

AudioReader::AudioReader() : d(std::make_unique<Impl>()) {}
AudioReader::~AudioReader() = default;

bool AudioReader::open(const std::string& path, int sampleRate, std::string* error) {
    ff::quietLogs();
    d->close();
    d->outRate = sampleRate;
    int rc = avformat_open_input(&d->fmt, path.c_str(), nullptr, nullptr);
    if (rc >= 0) rc = avformat_find_stream_info(d->fmt, nullptr);
    if (rc < 0) {
        if (error) *error = ff::errorText(rc);
        d->close();
        return false;
    }
    d->stream = av_find_best_stream(d->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (d->stream < 0) {
        if (error) *error = "Keine Audiospur";
        d->close();
        return false;
    }
    if (!openDecoder(d->fmt, d->stream, &d->dec, error) || !d->setupResampler()) {
        if (error && error->empty()) *error = "Audio kann nicht umgerechnet werden";
        d->close();
        return false;
    }
    const AVStream* st = d->fmt->streams[d->stream];
    d->frame = av_frame_alloc();
    d->pkt = av_packet_alloc();
    d->startOffset = st->start_time == AV_NOPTS_VALUE
                         ? 0 : av_rescale_q(st->start_time, st->time_base, ff::kMicro);
    d->eof = false;
    d->skipping = false;
    d->nextSample = 0;
    d->fifo.clear();
    d->fifoPos = 0;
    return true;
}

bool AudioReader::isOpen() const { return d->fmt != nullptr; }

void AudioReader::seek(TimeUs t) {
    if (!d->fmt) return;
    t = std::max<TimeUs>(0, t);
    const AVRational tb = d->fmt->streams[d->stream]->time_base;
    av_seek_frame(d->fmt, d->stream, av_rescale_q(t + d->startOffset, ff::kMicro, tb),
                  AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(d->dec);
    d->setupResampler();
    d->fifo.clear();
    d->fifoPos = 0;
    d->eof = false;
    d->skipping = true;
    d->targetSample = av_rescale(t, d->outRate, kSecond);
    d->nextSample = 0;
}

std::size_t AudioReader::read(float* interleaved, std::size_t frames) {
    if (!d->fmt) return 0;
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t available = (d->fifo.size() - d->fifoPos) / 2;
        if (available == 0) {
            d->fifo.clear();
            d->fifoPos = 0;
            if (d->eof || !d->decodeMore()) {
                d->eof = true;
                break;
            }
            continue;
        }
        const std::size_t n = std::min(available, frames - done);
        std::memcpy(interleaved + done * 2, d->fifo.data() + d->fifoPos, n * 2 * sizeof(float));
        d->fifoPos += n * 2;
        done += n;
    }
    return done;
}

}  // namespace loggx
