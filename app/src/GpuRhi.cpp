// Rechnen auf der Grafikkarte über Qt RHI: Metal (macOS), Direct3D 12/11
// (Windows), Vulkan oder OpenGL (Linux). Alle Effekte, LUTs, Masken und
// Übergänge laufen hier; das Ergebnis wird für Vorschau und Export
// zurückgelesen. Shader: app/shaders (beim Bauen mit qsb übersetzt).
#include "GpuGl.h"

#include <QFile>
#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QSurfaceFormat>
#include <QThread>
#include <QFloat16>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
// Vulkan nur unter Linux/Windows und nur, wenn die Header wirklich da sind
// (macOS rechnet über Metal; Homebrew-Qt meldet Vulkan ohne die Klassen)
#if QT_CONFIG(vulkan) && !defined(Q_OS_MACOS) && !defined(Q_OS_IOS) && __has_include(<vulkan/vulkan.h>)
#define LX_VULKAN 1
#include <QVulkanInstance>
#else
#define LX_VULKAN 0
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "loggx/engine/Engine.h"

using namespace loggx;

namespace {

QString g_renderer;
bool g_software = false;
QRhi::Implementation g_api = QRhi::Null;
#if LX_VULKAN
QVulkanInstance* g_vulkan = nullptr;
#endif

// OpenGL braucht je Kontext eine Fläche, die nur im GUI-Thread entstehen darf
struct SurfacePool {
    std::mutex m;
    std::vector<QOffscreenSurface*> free;
    QOffscreenSurface* take() {
        std::lock_guard<std::mutex> l(m);
        if (free.empty()) return nullptr;
        QOffscreenSurface* s = free.back();
        free.pop_back();
        return s;
    }
    void give(QOffscreenSurface* s) {
        std::lock_guard<std::mutex> l(m);
        free.push_back(s);
    }
};
SurfacePool& pool() {
    static auto* p = new SurfacePool;   // bewusst nie freigegeben
    return *p;
}

QShader loadShader(const char* name) {
    QFile f(QStringLiteral(":/shaders/%1.qsb").arg(QLatin1String(name)));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QShader::fromSerialized(f.readAll());
}

constexpr int kParams = 10;
constexpr int kSlots = 96;
struct Ubo {
    float tgt[4];
    float src[4];
    float p[kParams][4];
};

class RhiBackend final : public GpuBackend {
public:
    ~RhiBackend() override {
        std::fprintf(stderr, "RHI %p zu, frames %llu, inFrame %d, Thread %p\n", static_cast<void*>(this), (unsigned long long)m_frame, m_inFrame, QThread::currentThreadId());
        if (qEnvironmentVariableIsSet("LOGGX_GPU_LEAK")) return;
        if (m_rhi) {
            m_rhi->finish();
            releaseFrame();
            for (auto& t : m_targets) destroy(t);
            for (auto& [k, t] : m_cache) destroy(t.second);
            destroy(m_out);
            destroy(m_ta);
            destroy(m_tb);
            for (auto* b : m_ubos) delete b;
            for (auto* b : m_vbos) delete b;
            for (auto& [k, p] : m_pipes) delete p;
            delete m_layoutSrb;
            delete m_layoutUbo;
            delete m_upload;
            delete m_lut;
            delete m_dummy;
            delete m_linear;
            delete m_nearest;
            delete m_rhi;
        }
        if (m_surface) pool().give(m_surface);
        std::fprintf(stderr, "RHI %p fertig zu\n", static_cast<void*>(this));
    }

    bool init(QRhi::Implementation api) {
        QRhi::Flags flags;
        if (qEnvironmentVariableIsSet("LOGGX_GPU_SOFTWARE")) flags |= QRhi::PreferSoftwareRenderer;
        switch (api) {
#if defined(Q_OS_MACOS) || defined(Q_OS_IOS)
            case QRhi::Metal: {
                QRhiMetalInitParams p;
                m_rhi = QRhi::create(QRhi::Metal, &p, flags);
                break;
            }
#endif
#ifdef Q_OS_WIN
            case QRhi::D3D12: {
                QRhiD3D12InitParams p;
                m_rhi = QRhi::create(QRhi::D3D12, &p, flags);
                break;
            }
            case QRhi::D3D11: {
                QRhiD3D11InitParams p;
                m_rhi = QRhi::create(QRhi::D3D11, &p, flags);
                break;
            }
#endif
#if LX_VULKAN
            case QRhi::Vulkan: {
                if (!g_vulkan) return false;
                QRhiVulkanInitParams p;
                p.inst = g_vulkan;
                m_rhi = QRhi::create(QRhi::Vulkan, &p, flags);
                break;
            }
#endif
            case QRhi::OpenGLES2: {
                m_surface = pool().take();
                if (!m_surface) return false;
                QRhiGles2InitParams p;
                p.fallbackSurface = m_surface;
                p.format = m_surface->format();
                m_rhi = QRhi::create(QRhi::OpenGLES2, &p, flags);
                break;
            }
            default:
                return false;
        }
        if (!m_rhi) return false;
        m_flip = m_rhi->isYUpInNDC() && !m_rhi->isYUpInFramebuffer();
        m_work = m_rhi->isTextureFormatSupported(QRhiTexture::RGBA16F) ? QRhiTexture::RGBA16F : QRhiTexture::RGBA8;
        const char* names[] = {"prep", "down", "blur", "up", "combine", "post", "comp", "trans"};
        m_vs = loadShader("quad.vert");
        if (!m_vs.isValid()) return false;
        for (const char* n : names) {
            QShader s = loadShader((std::string(n) + ".frag").c_str());
            if (!s.isValid()) return false;
            m_fs[n] = s;
        }
        m_linear = m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None, QRhiSampler::ClampToEdge,
                                     QRhiSampler::ClampToEdge);
        m_nearest = m_rhi->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None, QRhiSampler::ClampToEdge,
                                      QRhiSampler::ClampToEdge);
        m_dummy = m_rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1));
        if (!m_linear->create() || !m_nearest->create() || !m_dummy->create()) return false;
        m_layoutSrb = m_rhi->newShaderResourceBindings();
        m_layoutUbo = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(Ubo));
        if (!m_layoutUbo->create()) return false;
        m_layoutSrb->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_layoutUbo),
                                  QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_dummy, m_nearest),
                                  QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, m_dummy, m_nearest)});
        if (!m_layoutSrb->create()) return false;
        const QRhiDriverInfo di = m_rhi->driverInfo();
        m_software = di.deviceType == QRhiDriverInfo::CpuDevice;
        m_name = QStringLiteral("%1 – %2").arg(QString::fromLatin1(m_rhi->backendName()), QString::fromUtf8(di.deviceName)).toStdString();
        // Probe: ein Bild zeichnen und zurücklesen
        if (!beginFrame(4, 4)) return false;
        std::vector<std::uint8_t> px;
        return endFrame(px) && px.size() == 64 && px[3] == 255;
    }

    std::string name() const override { return m_name; }
    bool software() const { return m_software; }
    bool allEffects() const override { return true; }

    bool beginFrame(int w, int h) override {
        if (m_inFrame) return false;
        releaseFrame();
        if (m_rhi->beginOffscreenFrame(&m_cb) != QRhi::FrameOpSuccess) return false;
        m_inFrame = true;
        m_w = w;
        m_h = h;
        if (!ensure(m_out, w, h, QRhiTexture::RGBA8, true)) return false;
        if (m_frame < 4 || m_frame % 50 == 0) std::fprintf(stderr, "RHI %p Bild %llu %dx%d Thread %p\n", static_cast<void*>(this), (unsigned long long)m_frame, w, h, QThread::currentThreadId());
        m_target = &m_out;
        // Schwarz, deckend
        m_cb->beginPass(m_out.rtClear, QColor(0, 0, 0, 255), {1.0f, 0}, takeUpdates());
        m_cb->endPass();
        return true;
    }

    bool beginTransition(int slot) override {
        Target& t = slot == 0 ? m_ta : m_tb;
        if (!ensure(t, m_w, m_h, m_work, true)) return false;
        m_cb->beginPass(t.rtClear, QColor(0, 0, 0, 0), {1.0f, 0}, takeUpdates());
        m_cb->endPass();
        m_target = &t;
        return true;
    }

    bool endTransition(TransitionType type, double p) override {
        m_target = &m_out;
        const Target* A = &m_ta;
        const Target* B = &m_tb;
        float k = static_cast<float>(p);
        if (type == TransitionType::BlurDissolve || type == TransitionType::Pixelate) {
            const double amount = std::sin(p * 3.14159265358979323846);
            if (type == TransitionType::BlurDissolve) {
                A = blurred(m_ta, amount * m_h * 0.03, 10);
                B = blurred(m_tb, amount * m_h * 0.03, 12);
            } else {
                const int block = 1 + static_cast<int>(std::lround(amount * m_h * 0.06));
                A = pixelated(m_ta, block, 10, 70);
                B = pixelated(m_tb, block, 12, 71);
                k = std::clamp((static_cast<float>(p) - 0.4f) / 0.2f, 0.0f, 1.0f);
            }
        }
        Target& mixT = work(20, m_w, m_h);
        Ubo u = base(mixT, *A);
        u.p[0][0] = static_cast<float>(static_cast<int>(type));
        u.p[0][1] = static_cast<float>(p);
        u.p[0][2] = k;
        pass(mixT, "trans", u, A->tex, B->tex, false, false, m_nearest, true);
        // Ergebnis vormultipliziert über das Bild
        Ubo c = base(m_out, mixT);
        c.p[0][0] = 1.0f;
        quadPass(m_out, "comp", c, mixT.tex, m_nearest, fullQuad(m_out, mixT));
        return true;
    }

    bool drawLayer(const GpuLayer& L) override {
        if (!L.rgba || L.lw <= 0 || L.lh <= 0) return true;
        const Target* cur = nullptr;
        // 1) Vorbereitung (Farbe, LUT, Chroma Key, Spiegeln) – Titel aus dem Zwischenspeicher
        const bool cacheable = L.cacheKey && !L.grade && !(L.fx && !L.effects.isNeutral());
        if (cacheable) {
            auto it = m_cache.find(L.cacheKey);
            if (it != m_cache.end() && it->second.second.w == L.lw && it->second.second.h == L.lh) {
                it->second.first = m_frame;
                cur = &it->second.second;
            }
        }
        if (!cur) {
            if (!uploadLayer(L)) return false;
            Target* dst;
            if (cacheable) {
                trimCache();
                auto& e = m_cache[L.cacheKey];
                e.first = m_frame;
                if (!ensure(e.second, L.lw, L.lh, m_work, false)) return false;
                dst = &e.second;
            } else {
                dst = &work(0, L.lw, L.lh);
            }
            Ubo u = base(*dst, L.lw, L.lh);
            const ColorGrade& g = L.color;
            if (L.grade) {
                const double expo = std::pow(2.0, g.exposure);
                set(u.p[0], float(expo * (1.0 + 0.12 * g.temperature)), float(expo * (1.0 - 0.10 * g.tint)), float(expo * (1.0 - 0.12 * g.temperature)), 1.0f);
                set(u.p[1], float(g.gain), float(g.lift), float(1.0 / std::max(0.05, g.gamma)), float(g.contrast));
            }
            const bool lut = L.grade && L.lutData && L.lutSize >= 2;
            if (lut && !uploadLut(L)) return false;
            const float satQ = lut ? float(g.saturation) : float(std::lround(g.saturation * 256.0) / 256.0);
            const Effects& fx = L.effects;
            set(u.p[2], satQ, lut ? float(std::clamp(g.lutMix, 0.0, 1.0)) : 0.0f, float(L.lutSize), L.fx && fx.chromaKey ? 1.0f : 0.0f);
            if (L.fx && fx.chromaKey) {
                const float r = float(fx.keyR), gg = float(fx.keyG), b = float(fx.keyB);
                set(u.p[3], -0.1146f * r - 0.3854f * gg + 0.5f * b, 0.5f * r - 0.4542f * gg - 0.0458f * b,
                    float(std::max(0.0, fx.keyTolerance)) * 0.5f, float(std::max(0.005, fx.keySoftness)) * 0.5f);
            }
            const bool green = fx.keyG >= fx.keyR && fx.keyG >= fx.keyB;
            set(u.p[4], green ? 1.0f : 0.0f, !green && fx.keyB >= fx.keyR ? 1.0f : 0.0f, L.fx && fx.mirrorH ? 1.0f : 0.0f,
                L.fx && fx.mirrorV ? 1.0f : 0.0f);
            set(u.p[5], L.lutMin[0], L.lutMin[1], L.lutMin[2], 0);
            set(u.p[6], L.lutMax[0], L.lutMax[1], L.lutMax[2], 0);
            pass(*dst, "prep", u, m_upload, lut ? m_lut : m_dummy, false, false, m_linear, false);
            cur = dst;
        }
        int slot = 1;
        auto next = [&]() -> Target& {
            Target& t = work(slot, L.lw, L.lh);
            slot = slot == 1 ? 2 : 1;
            return t;
        };
        // 2) Verpixeln
        if (L.fx && L.pixelBlock >= 2) cur = pixelatedInto(*cur, L.pixelBlock, next());
        // 3) Unschärfe
        if (L.blurRadius >= 0.5) cur = blurredInto(*cur, L.blurRadius, 30, next());
        if (L.fx) {
            const Effects& fx = L.effects;
            // 4) Schärfen (unscharfe Maske)
            if (fx.sharpen > 0.0) {
                const Target* soft = blurredInto(*cur, L.sharpenRadius, 40, work(45, L.lw, L.lh));
                Target& dst = next();
                Ubo u = base(dst, *cur);
                set(u.p[0], 0.0f, float(std::clamp(fx.sharpen, 0.0, 1.0)), 0, 0);
                pass(dst, "combine", u, cur->tex, soft->tex, false, false, m_nearest, false);
                cur = &dst;
            }
            // 5) Leuchten: helle Stellen weich darüber (Screen)
            if (fx.glow > 0.0) {
                Target& bright = work(42, L.lw, L.lh);
                Ubo ub = base(bright, *cur);
                set(ub.p[0], 2.0f, 0, 0, 0);
                pass(bright, "combine", ub, cur->tex, m_dummy, false, false, m_nearest, false);
                const Target* soft = blurredInto(bright, L.glowRadius, 43, work(46, L.lw, L.lh));
                Target& dst = next();
                Ubo u = base(dst, *cur);
                set(u.p[0], 1.0f, float(std::clamp(fx.glow, 0.0, 1.0)), 0, 0);
                pass(dst, "combine", u, cur->tex, soft->tex, false, false, m_nearest, false);
                cur = &dst;
            }
            // 6) Farbversatz, Sepia, Negativ, Vignette, Korn
            if (L.rgbShift > 0 || fx.sepia > 0.0 || fx.invert || fx.vignette > 0.0 || fx.grain > 0.0) {
                Target& dst = next();
                Ubo u = base(dst, *cur);
                set(u.p[0], float(L.rgbShift), float(std::clamp(fx.sepia, 0.0, 1.0)), fx.invert ? 1.0f : 0.0f, float(std::clamp(fx.vignette, 0.0, 1.0)));
                set(u.p[1], float(std::clamp(fx.grain, 0.0, 1.0)), float(L.grainSeed % 100000u), 0, 0);
                pass(dst, "post", u, cur->tex, m_dummy, false, false, m_nearest, false);
                cur = &dst;
            }
        }
        // 7) Ins Bild setzen
        Target& out = *m_target;
        double cx = L.cx, cy = L.cy, ow = L.outW, oh = L.outH;
        const bool exact = std::abs(L.angle) < 1e-9 && std::abs(L.outW - L.lw) < 0.51 && std::abs(L.outH - L.lh) < 0.51;
        if (exact) {   // 1:1 ohne Drehung: auf ganze Pixel wie die CPU
            ow = L.lw;
            oh = L.lh;
            cx = std::lround(cx - L.lw / 2.0) + L.lw / 2.0;
            cy = std::lround(cy - L.lh / 2.0) + L.lh / 2.0;
        }
        Ubo u = base(out, *cur);
        set(u.p[0], L.opacity, L.masked ? 1.0f : 0.0f, L.mask.shape == MaskShape::Rectangle ? 1.0f : 2.0f, L.mask.invert ? 1.0f : 0.0f);
        if (L.masked) {
            const Mask& mk = L.mask;
            set(u.p[1], float(mk.cx * m_w), float(mk.cy * m_h), float(std::max(0.5, mk.w * m_w * 0.5)), float(std::max(0.5, mk.h * m_h * 0.5)));
            set(u.p[2], float(std::max(1.0, mk.feather * std::min(m_w, m_h))), 0, 0, 0);
        }
        const double cs = std::cos(L.angle), sn = std::sin(L.angle);
        std::array<float, 16> q;
        auto corner = [&](double uu, double vv, float* o) {
            const double dx = (uu - 0.5) * ow, dy = (vv - 0.5) * oh;
            o[0] = float(cx + dx * cs - dy * sn);
            o[1] = float(cy + dx * sn + dy * cs);
            o[2] = float(uu);
            o[3] = float(vv);
        };
        corner(0, 0, q.data());
        corner(1, 0, q.data() + 4);
        corner(0, 1, q.data() + 8);
        corner(1, 1, q.data() + 12);
        // Weiche Kante beim Drehen/Skalieren: Rand der Ebene läuft wie bei der CPU ins Transparente
        u.src[2] = exact ? 0.0f : 1.0f;
        quadPass(out, "comp", u, cur->tex, exact ? m_nearest : m_linear, q);
        return true;
    }

    bool endFrame(std::vector<std::uint8_t>& rgba) override {
        if (!m_inFrame) return false;
        QRhiReadbackResult rr;
        QRhiResourceUpdateBatch* u = takeUpdates();
        u->readBackTexture(QRhiReadbackDescription(m_out.tex), &rr);
        m_cb->resourceUpdate(u);
        m_inFrame = false;
        if (m_rhi->endOffscreenFrame() != QRhi::FrameOpSuccess) return false;
        ++m_frame;
        const std::size_t bytes = static_cast<std::size_t>(m_w) * m_h * 4;
        if (static_cast<std::size_t>(rr.data.size()) < bytes) return false;
        rgba.resize(bytes);
        std::memcpy(rgba.data(), rr.data.constData(), bytes);
        if (rr.format == QRhiTexture::BGRA8)
            for (std::size_t i = 0; i < bytes; i += 4) std::swap(rgba[i], rgba[i + 2]);
        return true;
    }

private:
    struct Target {
        QRhiTexture* tex = nullptr;
        QRhiTextureRenderTarget* rtClear = nullptr;
        QRhiTextureRenderTarget* rtKeep = nullptr;   // ohne Löschen (Bild, das sich aufbaut)
        QRhiRenderPassDescriptor* rp = nullptr;
        QRhiRenderPassDescriptor* rpKeep = nullptr;
        int w = 0, h = 0;
        QRhiTexture::Format fmt = QRhiTexture::RGBA8;
    };

    QRhi* m_rhi = nullptr;
    QOffscreenSurface* m_surface = nullptr;
    QRhiCommandBuffer* m_cb = nullptr;
    bool m_inFrame = false, m_flip = false, m_software = false;
    QRhiTexture::Format m_work = QRhiTexture::RGBA8;
    QShader m_vs;
    std::map<std::string, QShader> m_fs;
    std::map<std::tuple<std::string, int, bool>, QRhiGraphicsPipeline*> m_pipes;
    QRhiShaderResourceBindings* m_layoutSrb = nullptr;
    QRhiBuffer* m_layoutUbo = nullptr;
    QRhiSampler *m_linear = nullptr, *m_nearest = nullptr;
    QRhiTexture *m_dummy = nullptr, *m_upload = nullptr, *m_lut = nullptr;
    std::uint64_t m_lutKey = 0;
    std::vector<Target> m_targets;   // Arbeitsflächen, Index = Platz
    std::map<std::uint64_t, std::pair<std::uint64_t, Target>> m_cache;   // Titel: (letzte Nutzung, Fläche)
    Target m_out, m_ta, m_tb;
    Target* m_target = nullptr;
    std::vector<QRhiBuffer*> m_ubos, m_vbos;
    std::size_t m_uboUsed = 0, m_vboUsed = 0;
    std::vector<QRhiShaderResourceBindings*> m_srbs;
    QRhiResourceUpdateBatch* m_updates = nullptr;
    std::uint64_t m_frame = 0;
    int m_w = 0, m_h = 0;
    std::string m_name;

    static void set(float* v, float a, float b, float c, float d) {
        v[0] = a;
        v[1] = b;
        v[2] = c;
        v[3] = d;
    }

    QRhiResourceUpdateBatch* updates() {
        if (!m_updates) m_updates = m_rhi->nextResourceUpdateBatch();
        return m_updates;
    }
    QRhiResourceUpdateBatch* takeUpdates() {
        QRhiResourceUpdateBatch* u = updates();
        m_updates = nullptr;
        return u;
    }

    void releaseFrame() {
        for (auto* s : m_srbs) delete s;
        m_srbs.clear();
        m_uboUsed = m_vboUsed = 0;
    }

    void destroy(Target& t) {
        delete t.rtClear;
        delete t.rtKeep;
        delete t.rp;
        delete t.rpKeep;
        delete t.tex;
        t = Target{};
    }

    bool ensure(Target& t, int w, int h, QRhiTexture::Format fmt, bool keep) {
        if (t.tex && t.w == w && t.h == h && t.fmt == fmt) return true;
        destroy(t);
        t.tex = m_rhi->newTexture(fmt, QSize(w, h), 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource);
        if (!t.tex->create()) return false;
        t.rtClear = m_rhi->newTextureRenderTarget({QRhiColorAttachment(t.tex)});
        t.rp = t.rtClear->newCompatibleRenderPassDescriptor();
        t.rtClear->setRenderPassDescriptor(t.rp);
        if (!t.rtClear->create()) return false;
        if (keep) {
            t.rtKeep = m_rhi->newTextureRenderTarget({QRhiColorAttachment(t.tex)}, QRhiTextureRenderTarget::PreserveColorContents);
            t.rpKeep = t.rtKeep->newCompatibleRenderPassDescriptor();
            t.rtKeep->setRenderPassDescriptor(t.rpKeep);
            if (!t.rtKeep->create()) return false;
        }
        t.w = w;
        t.h = h;
        t.fmt = fmt;
        return true;
    }

    Target& work(int slot, int w, int h, QRhiTexture::Format fmt = QRhiTexture::UnknownFormat) {
        if (fmt == QRhiTexture::UnknownFormat) fmt = m_work;
        // feste Größe: Verweise auf Flächen bleiben gültig, während weitere geholt werden
        if (m_targets.empty()) m_targets.resize(kSlots);
        slot = std::clamp(slot, 0, kSlots - 1);
        ensure(m_targets[static_cast<std::size_t>(slot)], w, h, fmt, false);
        return m_targets[static_cast<std::size_t>(slot)];
    }

    void trimCache() {
        while (m_cache.size() >= 24) {
            auto oldest = std::min_element(m_cache.begin(), m_cache.end(), [](const auto& a, const auto& b) { return a.second.first < b.second.first; });
            destroy(oldest->second.second);
            m_cache.erase(oldest);
        }
    }

    QRhiBuffer* ubo() {
        if (m_uboUsed == m_ubos.size()) {
            QRhiBuffer* b = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(Ubo));
            b->create();
            m_ubos.push_back(b);
        }
        return m_ubos[m_uboUsed++];
    }
    QRhiBuffer* vbo() {
        if (m_vboUsed == m_vbos.size()) {
            QRhiBuffer* b = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 16 * sizeof(float));
            b->create();
            m_vbos.push_back(b);
        }
        return m_vbos[m_vboUsed++];
    }

    QRhiGraphicsPipeline* pipeline(const std::string& fs, const Target& t, bool blend) {
        const auto key = std::make_tuple(fs, static_cast<int>(t.fmt), blend);
        auto it = m_pipes.find(key);
        if (it != m_pipes.end()) return it->second;
        QRhiGraphicsPipeline* ps = m_rhi->newGraphicsPipeline();
        ps->setShaderStages({{QRhiShaderStage::Vertex, m_vs}, {QRhiShaderStage::Fragment, m_fs[fs]}});
        QRhiVertexInputLayout il;
        il.setBindings({{4 * sizeof(float)}});
        il.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}, {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)}});
        ps->setVertexInputLayout(il);
        ps->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        ps->setShaderResourceBindings(m_layoutSrb);
        ps->setRenderPassDescriptor(t.rpKeep ? t.rpKeep : t.rp);
        if (blend) {
            QRhiGraphicsPipeline::TargetBlend tb;
            tb.enable = true;
            tb.srcColor = tb.srcAlpha = QRhiGraphicsPipeline::One;
            tb.dstColor = tb.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            ps->setTargetBlends({tb});
        }
        ps->create();
        m_pipes[key] = ps;
        return ps;
    }

    Ubo base(const Target& dst, int sw, int sh) {
        Ubo u{};
        set(u.tgt, float(dst.w), float(dst.h), m_flip ? 1.0f : 0.0f, 0);
        set(u.src, float(sw), float(sh), 0, 0);
        return u;
    }
    Ubo base(const Target& dst, const Target& src) { return base(dst, src.w, src.h); }

    static std::array<float, 16> fullQuad(const Target& dst, const Target&) {
        const float w = float(dst.w), h = float(dst.h);
        return {0, 0, 0, 0, w, 0, 1, 0, 0, h, 0, 1, w, h, 1, 1};
    }

    // Ein Durchgang mit Viereck q (Pixel + UV) ins Ziel
    void quadPass(Target& dst, const std::string& fs, const Ubo& u, QRhiTexture* t1, QRhiSampler* s1, const std::array<float, 16>& q,
                  QRhiTexture* t2 = nullptr, bool clear = false) {
        const bool blend = !clear && (&dst == &m_out || &dst == &m_ta || &dst == &m_tb) && fs != "trans";
        QRhiBuffer* ub = ubo();
        QRhiBuffer* vb = vbo();
        QRhiResourceUpdateBatch* batch = updates();
        batch->updateDynamicBuffer(ub, 0, sizeof(Ubo), &u);
        batch->updateDynamicBuffer(vb, 0, 16 * sizeof(float), q.data());
        auto* srb = m_rhi->newShaderResourceBindings();
        srb->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, ub),
                          QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, t1, s1),
                          QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, t2 ? t2 : m_dummy, s1)});
        srb->create();
        m_srbs.push_back(srb);
        QRhiTextureRenderTarget* rt = (!clear && dst.rtKeep) ? dst.rtKeep : dst.rtClear;
        m_cb->beginPass(rt, QColor(0, 0, 0, 0), {1.0f, 0}, takeUpdates());
        m_cb->setGraphicsPipeline(pipeline(fs, dst, blend));
        m_cb->setViewport({0, 0, float(dst.w), float(dst.h)});
        m_cb->setShaderResources(srb);
        const QRhiCommandBuffer::VertexInput vi(vb, 0);
        m_cb->setVertexInput(0, 1, &vi);
        m_cb->draw(4);
        m_cb->endPass();
    }

    // Vollbild-Durchgang (Ziel wird ersetzt)
    void pass(Target& dst, const std::string& fs, const Ubo& u, QRhiTexture* t1, QRhiTexture* t2, bool, bool, QRhiSampler* s,
              bool /*trans*/) {
        quadPass(dst, fs, u, t1, s, fullQuad(dst, dst), t2, true);
    }

    bool uploadLayer(const GpuLayer& L) {
        if (!m_upload || m_upload->pixelSize() != QSize(L.lw, L.lh)) {
            delete m_upload;
            m_upload = m_rhi->newTexture(QRhiTexture::RGBA8, QSize(L.lw, L.lh));
            if (!m_upload->create()) return false;
        }
        QRhiTextureSubresourceUploadDescription d(L.rgba, static_cast<quint32>(static_cast<std::size_t>(L.lw) * L.lh * 4));
        updates()->uploadTexture(m_upload, QRhiTextureUploadEntry(0, 0, d));
        return true;
    }

    bool uploadLut(const GpuLayer& L) {
        if (m_lut && m_lutKey == L.lutKey && m_lut->pixelSize() == QSize(L.lutSize * L.lutSize, L.lutSize)) return true;
        delete m_lut;
        const int n = L.lutSize;
        m_lut = m_rhi->newTexture(QRhiTexture::RGBA16F, QSize(n * n, n));
        if (!m_lut->create()) return false;
        // Scheiben nach Blau nebeneinander: Texel (b*n + r, g)
        std::vector<qfloat16> px(static_cast<std::size_t>(n) * n * n * 4);
        for (int b = 0; b < n; ++b)
            for (int g = 0; g < n; ++g)
                for (int r = 0; r < n; ++r) {
                    const float* src = L.lutData + (static_cast<std::size_t>(b) * n * n + static_cast<std::size_t>(g) * n + r) * 3;
                    qfloat16* d = &px[(static_cast<std::size_t>(g) * n * n + static_cast<std::size_t>(b) * n + r) * 4];
                    d[0] = qfloat16(src[0]);
                    d[1] = qfloat16(src[1]);
                    d[2] = qfloat16(src[2]);
                    d[3] = qfloat16(1.0f);
                }
        QRhiTextureSubresourceUploadDescription desc(px.data(), static_cast<quint32>(px.size() * sizeof(qfloat16)));
        updates()->uploadTexture(m_lut, QRhiTextureUploadEntry(0, 0, desc));
        m_lutKey = L.lutKey;
        return true;
    }

    // Blockmittel in eine kleine Fläche, dann (optional) als Blöcke zurück
    const Target* pixelatedInto(const Target& src, int block, Target& dst, int smallSlot = 55) {
        const int sw = (src.w + block - 1) / block, sh = (src.h + block - 1) / block;
        Target& small = work(smallSlot, sw, sh);
        Ubo d = base(small, src);
        set(d.p[0], float(block), 0, 0, 0);
        pass(small, "down", d, src.tex, nullptr, false, false, m_nearest, false);
        Ubo u = base(dst, small);
        set(u.p[0], float(block), 1.0f, 0, 0);
        pass(dst, "up", u, small.tex, nullptr, false, false, m_nearest, false);
        return &dst;
    }
    const Target* pixelated(const Target& src, int block, int slot, int smallSlot) {
        if (block < 2) return &src;
        return pixelatedInto(src, block, work(slot, src.w, src.h), smallSlot);
    }

    // Gauß-Unschärfe wie applyBlur (verkleinert ab Radius 6/20), Ergebnis in voller Größe
    const Target* blurredInto(const Target& src, double radius, int slotBase, Target& dst) {
        const int factor = radius >= 20 ? 4 : radius >= 6 ? 2 : 1;
        const int sw = std::max(2, src.w / factor), sh = std::max(2, src.h / factor);
        const int r = std::max(1, static_cast<int>(std::lround(radius * 0.58 / factor)));
        const float sigma = static_cast<float>(std::sqrt(static_cast<double>(r) * (r + 1)));
        const int rad = std::max(1, static_cast<int>(std::ceil(sigma * 3.0f)));
        Target& a = work(slotBase, sw, sh);
        Target& b = work(slotBase + 1, sw, sh);
        Ubo d = base(a, src);
        set(d.p[0], float(factor), 0, 0, 0);
        pass(a, "down", d, src.tex, nullptr, false, false, m_nearest, false);
        Ubo h1 = base(b, a);
        set(h1.p[0], 1, 0, sigma, float(rad));
        pass(b, "blur", h1, a.tex, nullptr, false, false, m_nearest, false);
        Ubo v1 = base(a, b);
        set(v1.p[0], 0, 1, sigma, float(rad));
        pass(a, "blur", v1, b.tex, nullptr, false, false, m_nearest, false);
        Ubo u = base(dst, a);
        set(u.p[0], float(factor), 0.0f, 0, 0);
        pass(dst, "up", u, a.tex, nullptr, false, false, factor == 1 ? m_nearest : m_linear, false);
        return &dst;
    }
    const Target* blurred(const Target& src, double radius, int slot) {
        if (radius < 0.5) return &src;
        return blurredInto(src, radius, slot + 50, work(slot, src.w, src.h));
    }
};

QRhi::Implementation pickApi() {
    const QByteArray want = qgetenv("LOGGX_GPU_API").toLower();
    if (want == "gl" || want == "opengl") return QRhi::OpenGLES2;
    if (want == "vulkan") return QRhi::Vulkan;
    if (want == "d3d11") return QRhi::D3D11;
    if (want == "d3d12") return QRhi::D3D12;
    if (want == "metal") return QRhi::Metal;
#if defined(Q_OS_MACOS) || defined(Q_OS_IOS)
    return QRhi::Metal;
#elif defined(Q_OS_WIN)
    return QRhi::D3D12;
#else
    return QRhi::Vulkan;
#endif
}

std::unique_ptr<RhiBackend> tryCreate(QRhi::Implementation api) {
    auto b = std::make_unique<RhiBackend>();
    if (!b->init(api)) return nullptr;
    return b;
}

}  // namespace

QString initGpuRendering() {
    if (QGuiApplication::platformName() == QLatin1String("offscreen") && !qEnvironmentVariableIsSet("LOGGX_GPU_API")) {
        // Kein Fenstersystem (Tests, Server): Metal/D3D gingen zwar, aber Ergebnisse bleiben vergleichbar
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
        return {};
#endif
    }
    // OpenGL-Flächen vorab im GUI-Thread
    for (int i = 0; i < 6; ++i) {
        QOffscreenSurface* s = QRhiGles2InitParams::newFallbackSurface();
        if (!s || !s->isValid()) {
            delete s;
            break;
        }
        pool().give(s);
    }
    std::vector<QRhi::Implementation> order;
    const QRhi::Implementation first = pickApi();
    order.push_back(first);
#ifdef Q_OS_WIN
    if (first == QRhi::D3D12) order.push_back(QRhi::D3D11);
#endif
    if (first != QRhi::OpenGLES2) order.push_back(QRhi::OpenGLES2);
#if LX_VULKAN
    if (std::find(order.begin(), order.end(), QRhi::Vulkan) != order.end()) {
        g_vulkan = new QVulkanInstance;   // bewusst nie freigegeben
        if (!g_vulkan->create()) {
            delete g_vulkan;
            g_vulkan = nullptr;
        }
    }
#endif
    for (QRhi::Implementation api : order) {
        auto probe = tryCreate(api);
        if (!probe) continue;
        g_api = api;
        g_renderer = QString::fromStdString(probe->name());
        g_software = probe->software();
        break;
    }
    if (g_renderer.isEmpty()) return {};
    setGpuBackendFactory([]() -> std::unique_ptr<GpuBackend> { return tryCreate(g_api); });
    return g_renderer;
}

QString gpuRendererName() { return g_renderer; }
bool gpuIsSoftware() { return g_software; }
