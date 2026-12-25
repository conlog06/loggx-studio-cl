#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <combaseapi.h>
#endif

#include "loggx/media/LiveOutput.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "FFmpegUtil.h"

namespace loggx {
namespace {
using Clock = std::chrono::steady_clock;

struct Packet {
    std::shared_ptr<AVPacket> pkt;
    bool video = false, key = false;
    double time = 0;   // Sekunden
};

std::shared_ptr<AVPacket> share(const AVPacket* p) {
    return std::shared_ptr<AVPacket>(av_packet_clone(p), [](AVPacket* x) { av_packet_free(&x); });
}

struct Streams {
    std::shared_ptr<AVCodecParameters> video, audio;
    AVRational vtb{1, 30}, atb{1, 48000}, fps{30, 1};
};

std::shared_ptr<AVCodecParameters> params(const AVCodecContext* c) {
    std::shared_ptr<AVCodecParameters> p(avcodec_parameters_alloc(), [](AVCodecParameters* x) { avcodec_parameters_free(&x); });
    avcodec_parameters_from_context(p.get(), c);
    p->codec_tag = 0;
    return p;
}

// Manche Hardware-Encoder liefern SPS/PPS nur im ersten Schlüsselbild
void addMissingExtradata(AVCodecParameters* p, const AVPacket* key) {
    if (p->extradata_size > 0 || key->size < 8) return;
    std::vector<std::uint8_t> out;
    const std::uint8_t* d = key->data;
    const int n = key->size;
    int start = -1;
    const auto flush = [&](int end) {
        if (start < 0 || end <= start) return;
        const int type = d[start] & 0x1f;
        if (type != 7 && type != 8) return;
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), d + start, d + end);
    };
    for (int i = 0; i + 3 <= n; ++i)
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            flush(i > 0 && d[i - 1] == 0 ? i - 1 : i);
            start = i + 3;
            i += 2;
        }
    flush(n);
    if (out.empty()) return;
    p->extradata = static_cast<std::uint8_t*>(av_mallocz(out.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!p->extradata) return;
    std::memcpy(p->extradata, out.data(), out.size());
    p->extradata_size = static_cast<int>(out.size());
}

// Schreibt Pakete in einen Container; Zeit beginnt beim ersten Schlüsselbild mit 0
class Muxer {
public:
    std::atomic<bool>* abort = nullptr;
    std::atomic<std::int64_t> deadline{0};   // ms (steady), 0 = keine
    std::int64_t bytes = 0;

    ~Muxer() { close(false); }
    static std::int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

    bool open(const std::string& url, const std::string& container, const Streams& s, std::string* error) {
        streams = s;
        int rc = avformat_alloc_output_context2(&fmt, nullptr, container.empty() ? nullptr : container.c_str(), url.c_str());
        if (rc < 0 || !fmt) return fail(error, "Unbekanntes Ausgabeformat");
        fmt->interrupt_callback.callback = [](void* self) -> int {
            auto* m = static_cast<Muxer*>(self);
            const std::int64_t dl = m->deadline.load();
            return (m->abort && m->abort->load()) || (dl > 0 && nowMs() > dl) ? 1 : 0;
        };
        fmt->interrupt_callback.opaque = this;
        v = avformat_new_stream(fmt, nullptr);
        a = avformat_new_stream(fmt, nullptr);
        if (!v || !a) return fail(error, "Kein Speicher");
        avcodec_parameters_copy(v->codecpar, s.video.get());
        avcodec_parameters_copy(a->codecpar, s.audio.get());
        v->time_base = s.vtb;
        v->avg_frame_rate = s.fps;
        a->time_base = s.atb;
        network = url.find("://") != std::string::npos;
        if (network) {
            avformat_network_init();
            deadline = nowMs() + 12'000;
        }
        AVDictionary* opts = nullptr;
        if (network) av_dict_set(&opts, "rw_timeout", "10000000", 0);
        rc = avio_open2(&fmt->pb, url.c_str(), AVIO_FLAG_WRITE, &fmt->interrupt_callback, &opts);
        av_dict_free(&opts);
        if (rc < 0) return fail(error, network ? "Keine Verbindung (" + ff::errorText(rc) + ")" : "Datei kann nicht geschrieben werden (" + ff::errorText(rc) + ")");
        opened = true;
        if (network) av_dict_set(&opts, "flvflags", "no_duration_filesize", 0);
        rc = avformat_write_header(fmt, &opts);
        av_dict_free(&opts);
        if (rc < 0) return fail(error, "Server nimmt den Stream nicht an (" + ff::errorText(rc) + ")");
        header = true;
        deadline = 0;
        return true;
    }

    bool write(const Packet& p, std::string* error) {
        if (!started) {
            if (!p.video || !p.key) return true;
            started = true;
            base = p.time;
        }
        AVStream* st = p.video ? v : a;
        const AVRational tb = p.video ? streams.vtb : streams.atb;
        AVPacket* q = av_packet_clone(p.pkt.get());
        if (!q) return false;
        const auto shift = static_cast<std::int64_t>(base / av_q2d(tb) + 0.5);
        q->pts -= shift;
        q->dts -= shift;
        if (q->dts < 0) {   // Ton von vor dem ersten Bild
            av_packet_free(&q);
            return true;
        }
        av_packet_rescale_ts(q, tb, st->time_base);
        q->stream_index = st->index;
        q->pos = -1;
        std::int64_t& last = p.video ? lastV : lastA;
        if (q->dts <= last) q->dts = last + 1, q->pts = std::max(q->pts, q->dts);
        last = q->dts;
        bytes += q->size;
        if (network) deadline = nowMs() + 12'000;
        const int rc = av_interleaved_write_frame(fmt, q);
        av_packet_free(&q);
        if (rc < 0) return fail(error, network ? "Verbindung verloren (" + ff::errorText(rc) + ")" : "Schreiben fehlgeschlagen – Speicher voll?");
        return true;
    }

    bool close(bool clean) {
        if (!fmt) return false;
        bool ok = false;
        if (clean && header) {
            if (network) deadline = nowMs() + 3'000;
            ok = av_write_trailer(fmt) >= 0;
        }
        if (opened) {
            if (network && deadline.load() == 0) deadline = nowMs() + 1'000;
            avio_closep(&fmt->pb);
        }
        avformat_free_context(fmt);
        fmt = nullptr;
        header = opened = started = false;
        return ok;
    }

private:
    bool fail(std::string* error, const std::string& text) {
        if (error) *error = text;
        return false;
    }
    AVFormatContext* fmt = nullptr;
    AVStream *v = nullptr, *a = nullptr;
    Streams streams;
    bool network = false, opened = false, header = false, started = false;
    double base = 0;
    std::int64_t lastV = -1, lastA = -1;
};

class Output {
public:
    Output(int id, std::string url, std::string container) : m_url(std::move(url)), m_container(std::move(container)) {
        m_state.id = id;
        m_network = m_url.find("://") != std::string::npos;
        m_thread = std::thread([this] {
            run();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_done = true;
            m_doneCond.notify_all();
        });
    }
    ~Output() { stop(); }

    void push(const Packet& p, const Streams& s) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stopping || m_state.phase == LiveOutputState::Phase::Failed) return;
            m_streams = s;
            // Leitung zu langsam: bis zum nächsten Schlüsselbild auslassen (Dateien nie)
            if (m_network && !m_queue.empty() && p.time - m_queue.front().time > 4.0) {
                for (const Packet& q : m_queue) m_state.droppedFrames += q.video && m_connected;
                m_queue.clear();
                m_waitKey = true;
            }
            if (m_waitKey) {
                if (!p.video || !p.key) {
                    m_state.droppedFrames += p.video && m_connected;
                    return;
                }
                m_waitKey = false;
            }
            m_queue.push_back(p);
        }
        m_cond.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stopping && !m_thread.joinable()) return;
            m_stopping = true;
            // Netz: nicht erst den ganzen Rückstau senden oder auf einen Verbindungsaufbau warten
            if (m_network && !m_connected) m_abort = true;
        }
        m_cond.notify_all();
        if (m_network) {   // hängt die Leitung, nach 4 s abbrechen
            std::unique_lock<std::mutex> lock(m_mutex);
            if (!m_doneCond.wait_for(lock, std::chrono::seconds(4), [&] { return m_done; })) m_abort = true;
        }
        if (m_thread.joinable()) m_thread.join();
    }

    LiveOutputState state() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        LiveOutputState s = m_state;
        if (m_history.size() > 1) {
            const auto& [t0, b0] = m_history.front();
            const auto& [t1, b1] = m_history.back();
            const double dt = std::chrono::duration<double>(t1 - t0).count();
            const bool stale = std::chrono::duration<double>(Clock::now() - t1).count() > 3;
            if (dt > 0.2 && !stale) s.kbps = static_cast<double>(b1 - b0) * 8 / 1000 / dt;
        }
        return s;
    }

private:
    using Phase = LiveOutputState::Phase;
    void setPhase(Phase p, const std::string& error = {}) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.phase = p;
        if (!error.empty()) m_state.error = error;
        if (p == Phase::Live) m_state.error.clear();
        m_connected = p == Phase::Live;
    }

    void run() {
        int attempts = 0;
        std::int64_t total = 0;
        while (true) {
            Muxer mux;
            mux.abort = &m_abort;
            Streams s;
            {   // auf das erste Paket warten: erst dann sind die Kenndaten bekannt
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cond.wait(lock, [&] { return m_stopping || !m_queue.empty(); });
                if (m_queue.empty()) break;
                s = m_streams;
            }
            std::string error;
            bool ok = mux.open(m_url, m_container, s, &error);
            if (ok) {
                if (m_network) {   // Rückstau vom Verbindungsaufbau verwerfen: aktuell einsteigen
                    std::lock_guard<std::mutex> lock(m_mutex);
                    auto key = m_queue.end();
                    for (auto it = m_queue.begin(); it != m_queue.end(); ++it)
                        if (it->video && it->key) key = it;
                    m_queue.erase(m_queue.begin(), key);
                    m_waitKey = m_queue.empty();
                }
                setPhase(Phase::Live);
                const auto liveSince = Clock::now();
                while (ok) {
                    Packet p;
                    {
                        std::unique_lock<std::mutex> lock(m_mutex);
                        m_cond.wait(lock, [&] { return m_stopping || !m_queue.empty(); });
                        if (m_queue.empty() || (m_stopping && m_network)) break;
                        p = m_queue.front();
                        m_queue.pop_front();
                    }
                    const std::int64_t before = mux.bytes;
                    ok = mux.write(p, &error);
                    total += mux.bytes - before;
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_state.bytes = total;
                    if (m_first < 0) m_first = p.time;
                    m_state.seconds = std::max(0.0, p.time - m_first);
                    const auto now = Clock::now();
                    if (m_history.empty() || now - m_history.back().first > std::chrono::milliseconds(250)) m_history.push_back({now, total});
                    while (m_history.size() > 2 && now - m_history.front().first > std::chrono::seconds(3)) m_history.pop_front();
                }
                if (Clock::now() - liveSince > std::chrono::seconds(20)) attempts = 0;
            }
            const bool stopping = [&] {
                std::lock_guard<std::mutex> lock(m_mutex);
                return m_stopping;
            }();
            if (ok) {
                mux.close(true);
                break;
            }
            mux.close(!m_network);   // Datei trotzdem so gut wie möglich abschließen
            if (stopping) break;
            if (!m_network || ++attempts > 20) {
                setPhase(Phase::Failed, error);
                return;
            }
            setPhase(Phase::Reconnecting, error);
            std::unique_lock<std::mutex> lock(m_mutex);
            ++m_state.reconnects;
            m_history.clear();
            m_cond.wait_for(lock, std::chrono::seconds(std::min(15, 1 << std::min(attempts, 4))), [&] { return m_stopping; });
            if (m_stopping) break;
        }
        setPhase(Phase::Closed);
    }

    std::string m_url, m_container;
    bool m_network = false;
    mutable std::mutex m_mutex;
    std::condition_variable m_cond, m_doneCond;
    bool m_done = false;
    std::deque<Packet> m_queue;
    Streams m_streams;
    LiveOutputState m_state;
    std::deque<std::pair<Clock::time_point, std::int64_t>> m_history;
    double m_first = -1;
    bool m_stopping = false, m_connected = false, m_waitKey = true;
    std::atomic<bool> m_abort{false};
    std::thread m_thread;
};
}  // namespace

struct LiveEncoder::Impl {
    LiveSettings s;
    AVCodecContext *venc = nullptr, *aenc = nullptr;
    SwsContext* sws = nullptr;
    AVFrame *vf = nullptr, *af = nullptr;
    AVPacket* pkt = nullptr;
    std::string name;
    std::int64_t frame = 0, samples = 0;
    std::vector<float> fifo;
    Streams streams;
    bool haveVideoParams = false;
    std::atomic<bool> forceKey{false};

    mutable std::mutex mutex;   // Ziele und Replay
    std::vector<std::shared_ptr<Output>> outputs;
    std::vector<int> ids;
    int nextId = 1;
    std::deque<Packet> replay;
    double replaySeconds = 0;

    void free() {
        avcodec_free_context(&venc);
        avcodec_free_context(&aenc);
        sws_freeContext(sws);
        sws = nullptr;
        av_frame_free(&vf);
        av_frame_free(&af);
        av_packet_free(&pkt);
    }

    bool openVideo(const char* encoder) {
        const AVCodec* codec = avcodec_find_encoder_by_name(encoder);
        if (!codec) return false;
        AVCodecContext* c = avcodec_alloc_context3(codec);
        c->width = s.width;
        c->height = s.height;
        c->time_base = AVRational{1, s.fps};
        c->framerate = AVRational{s.fps, 1};
        const std::string n = encoder;
        c->pix_fmt = n == "libx264" || n == "libopenh264" ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
        // Plattformen verlangen konstante Bitrate und Schlüsselbilder alle 2 s
        c->bit_rate = s.videoBitrate;
        c->rc_max_rate = s.videoBitrate;
        c->rc_buffer_size = static_cast<int>(s.videoBitrate);
        c->gop_size = s.fps * 2;
        c->max_b_frames = 0;
        c->color_range = AVCOL_RANGE_MPEG;
        c->colorspace = AVCOL_SPC_BT709;
        c->color_primaries = AVCOL_PRI_BT709;
        c->color_trc = AVCOL_TRC_BT709;
        c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        AVDictionary* o = nullptr;
        if (n == "libx264") {
            av_dict_set(&o, "preset", "veryfast", 0);
            av_dict_set(&o, "tune", "zerolatency", 0);
            av_dict_set(&o, "x264-params", "nal-hrd=cbr:force-cfr=1:scenecut=0", 0);
        } else if (n == "h264_nvenc") {
            av_dict_set(&o, "preset", "p4", 0);
            av_dict_set(&o, "tune", "hq", 0);
            av_dict_set(&o, "rc", "cbr", 0);
            av_dict_set(&o, "forced-idr", "1", 0);
        } else if (n == "h264_amf") {
            av_dict_set(&o, "usage", "lowlatency_high_quality", 0);
            av_dict_set(&o, "rc", "cbr", 0);
            av_dict_set(&o, "forced_idr", "1", 0);
        } else if (n == "h264_videotoolbox") {
            av_dict_set(&o, "realtime", "1", 0);
            av_dict_set(&o, "allow_sw", "1", 0);
        } else if (n == "h264_mf") {
            av_dict_set(&o, "rate_control", "cbr", 0);
            av_dict_set(&o, "scenario", "live_streaming", 0);
        }
        const int rc = avcodec_open2(c, codec, &o);
        av_dict_free(&o);
        if (rc < 0) {
            avcodec_free_context(&c);
            return false;
        }
        venc = c;
        name = n;
        return true;
    }

    bool drain(AVCodecContext* enc, bool video) {
        for (;;) {
            const int rc = avcodec_receive_packet(enc, pkt);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) return false;
            if (pkt->dts == AV_NOPTS_VALUE) pkt->dts = pkt->pts;
            if (video && !haveVideoParams) {
                streams.video = params(venc);
                addMissingExtradata(streams.video.get(), pkt);
                haveVideoParams = true;
            }
            Packet p{share(pkt), video, video && (pkt->flags & AV_PKT_FLAG_KEY), static_cast<double>(pkt->dts) * av_q2d(enc->time_base)};
            av_packet_unref(pkt);
            if (!p.pkt || !haveVideoParams) continue;
            std::lock_guard<std::mutex> lock(mutex);
            for (const auto& out : outputs) out->push(p, streams);
            if (replaySeconds > 0) {
                replay.push_back(p);
                // vorn so kürzen, dass immer ein Schlüsselbild am Anfang steht
                for (;;) {
                    auto next = std::find_if(replay.begin() + 1, replay.end(), [](const Packet& q) { return q.video && q.key; });
                    if (next == replay.end() || p.time - next->time < replaySeconds) break;
                    replay.erase(replay.begin(), next);
                }
            }
        }
    }
};

LiveEncoder::LiveEncoder() : d(std::make_unique<Impl>()) {}
LiveEncoder::~LiveEncoder() { close(); }
std::string LiveEncoder::encoderName() const { return d->name; }

bool LiveEncoder::open(const LiveSettings& settings, std::string* error) {
#ifdef _WIN32
    // Der Windows-Encoder (Media Foundation) startet nicht aus einem GUI-Thread
    // (STA). Deshalb in einem eigenen Thread öffnen; der Prozess behält dafür
    // dauerhaft eine MTA.
    static const bool mta = [] {
        CO_MTA_USAGE_COOKIE cookie;
        return SUCCEEDED(CoIncrementMTAUsage(&cookie));
    }();
    (void)mta;
    bool ok = false;
    std::thread([&] { ok = openHere(settings, error); }).join();
    return ok;
#else
    return openHere(settings, error);
#endif
}

bool LiveEncoder::openHere(const LiveSettings& settings, std::string* error) {
    ff::quietLogs();
    close();
    d->s = settings;
    LiveSettings& s = d->s;
    const auto fail = [&](const std::string& e) {
        if (error) *error = e;
        d->free();
        return false;
    };
    if (s.width < 64 || s.height < 64 || s.width % 2 || s.height % 2 || s.fps < 5 || s.fps > 120) return fail("Ungültige Größe oder Bildrate");
    bool ok = !s.encoder.empty() && d->openVideo(s.encoder.c_str());
    for (const char* n : {"h264_nvenc", "h264_amf", "h264_videotoolbox", "libx264", "h264_mf", "libopenh264"})
        ok = ok || d->openVideo(n);
    if (!ok) return fail("Kein H.264-Encoder auf diesem Rechner verfügbar");
    const AVCodec* aac = avcodec_find_encoder_by_name("aac");
    if (!aac) return fail("AAC-Encoder fehlt");
    AVCodecContext* a = d->aenc = avcodec_alloc_context3(aac);
    a->sample_rate = s.sampleRate;
    a->time_base = AVRational{1, s.sampleRate};
    a->sample_fmt = AV_SAMPLE_FMT_FLTP;
    a->bit_rate = s.audioBitrate;
    a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&a->ch_layout, 2);
    if (avcodec_open2(a, aac, nullptr) < 0) return fail("AAC-Encoder startet nicht");
    d->sws = sws_getContext(s.width, s.height, AV_PIX_FMT_BGRA, s.width, s.height, d->venc->pix_fmt, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    d->pkt = av_packet_alloc();
    d->vf = av_frame_alloc();
    d->vf->format = d->venc->pix_fmt;
    d->vf->width = s.width;
    d->vf->height = s.height;
    if (!d->sws || av_frame_get_buffer(d->vf, 0) < 0) return fail("Kein Speicher für Video");
    sws_setColorspaceDetails(d->sws, sws_getCoefficients(SWS_CS_DEFAULT), 1, sws_getCoefficients(SWS_CS_ITU709), 0, 0, 1 << 16, 1 << 16);
    d->af = av_frame_alloc();
    d->af->format = a->sample_fmt;
    d->af->sample_rate = a->sample_rate;
    d->af->nb_samples = a->frame_size;
    av_channel_layout_copy(&d->af->ch_layout, &a->ch_layout);
    if (av_frame_get_buffer(d->af, 0) < 0) return fail("Kein Speicher für Ton");
    d->frame = d->samples = 0;
    d->fifo.clear();
    d->haveVideoParams = false;
    d->streams.audio = params(a);
    d->streams.vtb = d->venc->time_base;
    d->streams.atb = a->time_base;
    d->streams.fps = AVRational{s.fps, 1};
    return true;
}

bool LiveEncoder::write(const std::uint8_t* bgra, const float* audio, std::size_t frames) {
    if (!d->venc) return false;
    if (bgra) {
        if (av_frame_make_writable(d->vf) < 0) return false;
        const std::uint8_t* src[4] = {bgra, nullptr, nullptr, nullptr};
        const int stride[4] = {d->s.width * 4, 0, 0, 0};
        sws_scale(d->sws, src, stride, 0, d->s.height, d->vf->data, d->vf->linesize);
        d->vf->pts = d->frame;
        d->vf->pict_type = d->forceKey.exchange(false) ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        if (avcodec_send_frame(d->venc, d->vf) < 0 || !d->drain(d->venc, true)) return false;
    }
    ++d->frame;
    if (audio && frames) d->fifo.insert(d->fifo.end(), audio, audio + frames * 2);
    const auto size = static_cast<std::size_t>(d->aenc->frame_size);
    std::size_t pos = 0;
    for (; (d->fifo.size() - pos) / 2 >= size; pos += size * 2) {
        if (av_frame_make_writable(d->af) < 0) return false;
        auto* l = reinterpret_cast<float*>(d->af->data[0]);
        auto* r = reinterpret_cast<float*>(d->af->data[1]);
        for (std::size_t i = 0; i < size; ++i) l[i] = d->fifo[pos + i * 2], r[i] = d->fifo[pos + i * 2 + 1];
        d->af->pts = d->samples;
        d->samples += static_cast<std::int64_t>(size);
        if (avcodec_send_frame(d->aenc, d->af) < 0 || !d->drain(d->aenc, false)) return false;
    }
    d->fifo.erase(d->fifo.begin(), d->fifo.begin() + static_cast<std::ptrdiff_t>(pos));
    return true;
}

void LiveEncoder::close() {
    if (d->venc && d->frame > 0) {
        avcodec_send_frame(d->venc, nullptr);
        d->drain(d->venc, true);
        avcodec_send_frame(d->aenc, nullptr);
        d->drain(d->aenc, false);
    }
    std::vector<std::shared_ptr<Output>> outs;
    {
        std::lock_guard<std::mutex> lock(d->mutex);
        outs.swap(d->outputs);
        d->ids.clear();
        d->replay.clear();
    }
    for (const auto& o : outs) o->stop();
    d->free();
}

int LiveEncoder::addOutput(const std::string& url, const std::string& container) {
    std::lock_guard<std::mutex> lock(d->mutex);
    const int id = d->nextId++;
    d->outputs.push_back(std::make_shared<Output>(id, url, container));
    d->ids.push_back(id);
    d->forceKey = true;   // sofort einsteigen können
    return id;
}

void LiveEncoder::removeOutput(int id) {
    std::shared_ptr<Output> out;
    {
        std::lock_guard<std::mutex> lock(d->mutex);
        for (std::size_t i = 0; i < d->ids.size(); ++i)
            if (d->ids[i] == id) {
                out = d->outputs[i];
                d->outputs.erase(d->outputs.begin() + static_cast<std::ptrdiff_t>(i));
                d->ids.erase(d->ids.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
    }
    if (out) out->stop();
}

std::vector<LiveOutputState> LiveEncoder::states() const {
    std::vector<LiveOutputState> r;
    std::lock_guard<std::mutex> lock(d->mutex);
    for (const auto& o : d->outputs) r.push_back(o->state());
    return r;
}

void LiveEncoder::setReplaySeconds(double seconds) {
    std::lock_guard<std::mutex> lock(d->mutex);
    d->replaySeconds = seconds;
    if (seconds <= 0) d->replay.clear();
}

double LiveEncoder::replayBuffered() const {
    std::lock_guard<std::mutex> lock(d->mutex);
    return d->replay.size() > 1 ? d->replay.back().time - d->replay.front().time : 0.0;
}

bool LiveEncoder::saveReplay(const std::string& path, std::string* error) {
    std::deque<Packet> copy;
    Streams s;
    {
        std::lock_guard<std::mutex> lock(d->mutex);
        copy = d->replay;
        s = d->streams;
    }
    if (copy.size() < 2 || !s.video) {
        if (error) *error = "Der Replay-Puffer ist noch leer";
        return false;
    }
    Muxer mux;
    if (!mux.open(path, {}, s, error)) return false;
    for (const Packet& p : copy)
        if (!mux.write(p, error)) return false;
    if (mux.close(true)) return true;
    if (error) *error = "Datei lässt sich nicht abschließen";
    return false;
}

bool liveProtocolAvailable(const std::string& name) {
    void* it = nullptr;
    while (const char* p = avio_enum_protocols(&it, 1))
        if (name == p) return true;
    return false;
}

bool liveTlsProbe(const std::string& host, int port, std::string* error) {
    avformat_network_init();
    AVIOContext* io = nullptr;
    const int rc = avio_open2(&io, ("tls://" + host + ":" + std::to_string(port)).c_str(), AVIO_FLAG_READ_WRITE, nullptr, nullptr);
    if (rc < 0 && error) *error = ff::errorText(rc);
    avio_closep(&io);
    return rc >= 0;
}

}  // namespace loggx
