#include "LiveEngine.h"

#include <QPainter>
#include <algorithm>
#include <chrono>

namespace {
qint64 nowUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

LiveEngine::LiveEngine(LiveMixer* mixer, QObject* parent) : QThread(parent), m_mixer(mixer), m_t0(nowUs()) {
    m_encodeThread = std::thread([this] { encodeLoop(); });
}

LiveEngine::~LiveEngine() {
    finish();
    {
        std::lock_guard<std::mutex> lock(m_jobMutex);
        m_encodeStop = true;
    }
    m_jobCond.notify_all();
    m_encodeThread.join();
}

double LiveEngine::clock() const { return static_cast<double>(nowUs() - m_t0) / 1e6; }

void LiveEngine::setState(const State& s) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = s;
}

void LiveEngine::finish() {
    m_stop = true;
    wait();
    m_stop = false;
}

QImage LiveEngine::image(bool preview) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return preview ? m_preview : m_program;
}

void LiveEngine::setEncoder(std::shared_ptr<loggx::LiveEncoder> encoder) {
    std::unique_lock<std::mutex> lock(m_jobMutex);
    if (!encoder) m_idleCond.wait(lock, [&] { return !m_encoder || (m_jobs.empty() && !m_busy); });
    m_jobs.clear();
    m_idleCond.wait(lock, [&] { return !m_busy; });
    m_encoder = std::move(encoder);
}

void LiveEngine::encodeLoop() {
    for (;;) {
        Job job;
        std::shared_ptr<loggx::LiveEncoder> enc;
        {
            std::unique_lock<std::mutex> lock(m_jobMutex);
            m_jobCond.wait(lock, [&] { return m_encodeStop || !m_jobs.empty(); });
            if (m_jobs.empty()) return;
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
            enc = m_encoder;
            m_busy = true;
        }
        const bool ok = !enc || enc->write(job.image.isNull() ? nullptr : job.image.constBits(), job.audio.data(), job.audio.size() / 2);
        job = {};
        {
            std::lock_guard<std::mutex> lock(m_jobMutex);
            m_busy = false;
            if (!ok) {
                m_encoder.reset();
                m_jobs.clear();
            }
        }
        m_idleCond.notify_all();
        if (!ok) emit encodeFailed();
    }
}

void LiveEngine::run() {
    LiveComposer composer;
    std::vector<QImage> pool;   // Leinwände wiederverwenden (nur, wenn sie niemand mehr hält)
    const auto canvas = [&](QSize size) {
        for (QImage& i : pool)
            if (i.size() == size && i.isDetached()) return &i;
        if (pool.size() > 24 || (!pool.empty() && pool.front().size() != size)) pool.clear();
        pool.reserve(32);
        pool.emplace_back(size, QImage::Format_RGB32);
        return &pool.back();
    };
    std::shared_ptr<const LiveScene> current, from;
    double transStart = 0;
    QSize size;
    int fps = 0;
    qint64 t0 = 0;
    std::int64_t n = 0, samples = 0;
    int shown = 0;
    qint64 statT = nowUs();
    double busy = 0;
    std::vector<float> audio, media;
    const auto paint = [&](const LiveScene& scene, const LiveContext& ctx, const LiveSlots& slotMap) {
        QImage* c = canvas(size);
        c->fill(Qt::black);
        QPainter p(c);
        composer.draw(p, scene, size, ctx, slotMap);
        p.end();
        return *c;
    };
    while (!m_stop) {
        State s;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            s = m_state;
        }
        if (s.fps != fps || s.size != size) {   // neuer Takt
            fps = std::clamp(s.fps, 5, 120);
            size = s.size;
            t0 = nowUs();
            n = samples = 0;
        }
        const qint64 due = t0 + n * 1'000'000 / fps, now = nowUs();
        if (now < due) {
            usleep(static_cast<unsigned long>(std::min<qint64>(due - now, 5000)));
            continue;
        }
        // Zu spät: verpasste Takte zählen; der Ton läuft weiter, das Bild wird ausgelassen
        const std::int64_t missed = std::min<std::int64_t>((now - due) * fps / 1'000'000, fps * 5);
        if ((now - due) > 5'000'000) {   // Rechner war im Ruhezustand
            t0 = now - n * 1'000'000 / fps;
        }
        const qint64 begin = nowUs();
        LiveContext ctx;
        ctx.clock = clock();
        ctx.seconds = s.liveSince >= 0 ? ctx.clock - s.liveSince : 0;
        ctx.song = s.song;
        ctx.chat = std::move(s.chat);
        if (s.program && (!current || current->id != s.program->id)) {
            from = current;
            transStart = ctx.clock;
        }
        current = s.program;
        const double p = s.transition == 0 || s.transitionMs <= 0 ? 1.0 : (ctx.clock - transStart) * 1000 / s.transitionMs;
        if (p >= 1) from.reset();
        QImage out;
        if (current) out = paint(*current, ctx, s.slotMap);
        else {
            out = QImage(size, QImage::Format_RGB32);
            out.fill(Qt::black);
        }
        if (from && current) {
            const QImage next = out;
            out = paint(*from, ctx, s.slotMap);
            QPainter q(&out);
            const double e = p * p * (3 - 2 * p);
            if (s.transition == 2) {
                const QImage old = out.copy();
                q.fillRect(out.rect(), Qt::black);
                const int x = static_cast<int>(e * size.width());
                q.drawImage(-x, 0, old);
                q.drawImage(size.width() - x, 0, next);
            } else if (s.transition == 3) {
                const int x = static_cast<int>(e * size.width());
                q.drawImage(QPoint(0, 0), next, QRect(0, 0, x, size.height()));
            } else {
                q.setOpacity(e);
                q.drawImage(0, 0, next);
            }
        }
        QImage prev;
        const bool wantPreview = s.preview && (!s.program || s.preview->id != s.program->id);
        if (wantPreview && n % (fps >= 50 ? 4 : 2) == 0) prev = paint(*s.preview, ctx, s.slotMap);   // Vorschau mit halber Bildrate
        std::vector<const LiveScene*> alive;
        for (const auto& x : {current, from, s.preview})
            if (x) alive.push_back(x.get());
        composer.prune(alive);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_program = out;
            if (!prev.isNull()) m_preview = prev;
            else if (!wantPreview) m_preview = {};
        }
        // Ton bis zum Ende dieses Taktes (samt verpasster), dann alles an den Encoder
        for (std::int64_t k = 0; k <= missed; ++k) {
            const std::int64_t end = (n + 1) * LiveMixer::kRate / fps;
            const auto frames = static_cast<std::size_t>(end - samples);
            samples = end;
            ++n;
            media.assign(frames * 2, 0.0f);
            if (current) composer.addAudio(*current, media.data(), frames);
            m_mixer->push(LiveMixer::Media, media.data(), frames);
            audio.resize(frames * 2);
            m_mixer->mix(audio.data(), frames);
            std::lock_guard<std::mutex> lock(m_jobMutex);
            if (!m_encoder) continue;
            Job job;
            job.audio = audio;
            if (k == missed && m_jobs.size() < 12) job.image = out;   // Encoder zu langsam: Bild auslassen
            else if (k == missed) ++m_skipped;
            else ++m_lagged;
            m_jobs.push_back(std::move(job));
            m_jobCond.notify_one();
        }
        emit frameReady();
        busy += static_cast<double>(nowUs() - begin);
        ++shown;
        if (nowUs() - statT > 1'000'000) {
            m_fps = shown * 1e6 / static_cast<double>(nowUs() - statT);
            m_renderMs = busy / shown / 1000;
            shown = 0;
            busy = 0;
            statT = nowUs();
        }
    }
}
