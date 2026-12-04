// OpenGL-Backend für den Compositor: Farbkorrektur, Unschärfe, Transformation,
// Maske und Überblenden auf der Grafikkarte. Ergebnis wird zurückgelesen
// (Vorschau und Export arbeiten weiter mit RGBA im Speicher).
#include "GpuGl.h"

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QSurfaceFormat>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <list>
#include <map>
#include <mutex>
#include <vector>

#include "loggx/engine/Engine.h"

using namespace loggx;

namespace {

QSurfaceFormat glFormat() {
    QSurfaceFormat f;
    f.setRenderableType(QSurfaceFormat::OpenGL);
    f.setVersion(3, 3);
    f.setProfile(QSurfaceFormat::CoreProfile);
    f.setDepthBufferSize(0);
    f.setStencilBufferSize(0);
    return f;
}

// Offscreen-Flächen dürfen nur im GUI-Thread entstehen: kleiner Vorrat
struct SurfacePool {
    std::mutex m;
    std::vector<QOffscreenSurface*> free;
    QString renderer;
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
    static auto* p = new SurfacePool;   // bewusst nie freigegeben (Programmende)
    return *p;
}

const char* kVs = R"(#version 330 core
layout(location = 0) in vec2 pos;   // Ziel in Pixeln (y nach unten)
layout(location = 1) in vec2 uv;
uniform vec2 target;
out vec2 vUv;
void main() {
    vUv = uv;
    // Bildzeile 0 landet unten im Framebuffer → glReadPixels liefert oben zuerst
    gl_Position = vec4(pos.x / target.x * 2.0 - 1.0, pos.y / target.y * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Gerade Farben → vormultipliziert, optional mit Farbkorrektur (wie applyColorGrade)
const char* kPrepFs = R"(#version 330 core
in vec2 vUv;
uniform sampler2D src;
uniform int grade;
uniform vec3 mulc;      // Belichtung × Weißabgleich
uniform float gainv, lift, invGamma, contrast, sat;
out vec4 o;
void main() {
    vec4 c = texelFetch(src, ivec2(gl_FragCoord.xy), 0);
    vec3 v = c.rgb;
    if (grade == 1) {
        v *= mulc;
        v = gainv * (v + lift * (1.0 - v));
        v = pow(max(v, 0.0), vec3(invGamma));
        v = clamp((v - 0.5) * contrast + 0.5, 0.0, 1.0);
        v = floor(v * 255.0 + 0.5) / 255.0;   // wie die 8-Bit-Tabelle der CPU
        if (sat != 1.0) {
            float l = dot(v, vec3(54.0, 183.0, 19.0) / 256.0);
            v = clamp(l + (v - l) * sat, 0.0, 1.0);
        }
    }
    o = vec4(v * c.a, c.a);
}
)";

// Verkleinern um factor (Blockmittel, wie applyBlur)
const char* kDownFs = R"(#version 330 core
uniform sampler2D src;
uniform int factor;
uniform ivec2 srcSize;
out vec4 o;
void main() {
    ivec2 b = ivec2(gl_FragCoord.xy) * factor;
    vec4 acc = vec4(0.0);
    for (int j = 0; j < factor; ++j)
        for (int i = 0; i < factor; ++i)
            acc += texelFetch(src, min(b + ivec2(i, j), srcSize - 1), 0);
    o = acc / float(factor * factor);
}
)";

// Gauß-Unschärfe in eine Richtung (Rand wird geklemmt wie auf der CPU)
const char* kBlurFs = R"(#version 330 core
uniform sampler2D src;
uniform ivec2 dir;
uniform ivec2 size;
uniform float sigma;
uniform int radius;
out vec4 o;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 acc = vec4(0.0);
    float wsum = 0.0;
    float k = -0.5 / (sigma * sigma);
    for (int i = -radius; i <= radius; ++i) {
        float w = exp(float(i * i) * k);
        acc += w * texelFetch(src, clamp(p + dir * i, ivec2(0), size - 1), 0);
        wsum += w;
    }
    o = acc / wsum;
}
)";

// Ins Bild setzen: Deckkraft, Maske, „über“ mit vormultipliziertem Alpha
const char* kCompFs = R"(#version 330 core
in vec2 vUv;
uniform sampler2D src;
uniform float opacity;
uniform int masked;
uniform int shape;      // 1 Rechteck, 2 Ellipse
uniform vec2 mc;        // Mittelpunkt (Pixel)
uniform vec2 mhalf;     // halbe Größe (Pixel)
uniform float feather;
uniform int invertMask;
out vec4 o;
void main() {
    vec4 c = texture(src, vUv) * opacity;
    if (masked == 1) {
        vec2 p = gl_FragCoord.xy - mc;
        float dist;
        if (shape == 1) dist = max(abs(p.x) - mhalf.x, abs(p.y) - mhalf.y);
        else dist = (length(p / mhalf) - 1.0) * min(mhalf.x, mhalf.y);
        float a = clamp(0.5 - dist / feather, 0.0, 1.0);
        a = a * a * (3.0 - 2.0 * a);
        if (invertMask == 1) a = 1.0 - a;
        c *= a;
    }
    o = c;
}
)";

struct Target {
    GLuint fbo = 0, tex = 0;
    int w = 0, h = 0;
    GLenum fmt = 0;
};

class GlBackend final : public GpuBackend {
public:
    ~GlBackend() override {
        if (m_ctx && m_surface && m_ctx->makeCurrent(m_surface)) {
            auto* f = m_f;
            for (auto& [k, t] : m_targets) release(t);
            for (auto& c : m_cache) release(c.second);
            release(m_out);
            if (m_upload) f->glDeleteTextures(1, &m_upload);
            if (m_vbo) f->glDeleteBuffers(1, &m_vbo);
            if (m_vao) f->glDeleteVertexArrays(1, &m_vao);
            for (GLuint p : {m_prep, m_down, m_blur, m_comp})
                if (p) f->glDeleteProgram(p);
            m_ctx->doneCurrent();
        }
        delete m_ctx;
        if (m_surface) pool().give(m_surface);
    }

    bool init() {
        m_surface = pool().take();
        if (!m_surface) return false;
        m_ctx = new QOpenGLContext;
        m_ctx->setFormat(glFormat());
        if (!m_ctx->create() || !m_ctx->makeCurrent(m_surface)) return false;
        const QSurfaceFormat got = m_ctx->format();
        if (got.majorVersion() * 10 + got.minorVersion() < 33) return false;
        m_f = m_ctx->extraFunctions();
        m_prep = program(kVs, kPrepFs);
        m_down = program(kVs, kDownFs);
        m_blur = program(kVs, kBlurFs);
        m_comp = program(kVs, kCompFs);
        if (!m_prep || !m_down || !m_blur || !m_comp) return false;
        m_f->glGenVertexArrays(1, &m_vao);
        m_f->glGenBuffers(1, &m_vbo);
        m_f->glBindVertexArray(m_vao);
        m_f->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        m_f->glEnableVertexAttribArray(0);
        m_f->glEnableVertexAttribArray(1);
        m_f->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
        m_f->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        m_f->glGenTextures(1, &m_upload);
        // Probe: ein Bild in 16-Bit-Float rendern können wir?
        Target t;
        m_ok16f = makeTarget(t, 4, 4, GL_RGBA16F);
        release(t);
        m_name = QStringLiteral("OpenGL – %1").arg(QString::fromLatin1(reinterpret_cast<const char*>(m_f->glGetString(GL_RENDERER)))).toStdString();
        return m_f->glGetError() == GL_NO_ERROR;
    }

    std::string name() const override { return m_name; }

    bool beginFrame(int w, int h) override {
        if (!m_ctx->makeCurrent(m_surface)) return false;
        if (m_out.w != w || m_out.h != h) {
            release(m_out);
            if (!makeTarget(m_out, w, h, GL_RGBA8)) return false;
        }
        m_w = w;
        m_h = h;
        m_f->glBindFramebuffer(GL_FRAMEBUFFER, m_out.fbo);
        m_f->glViewport(0, 0, w, h);
        m_f->glClearColor(0, 0, 0, 1);
        m_f->glClear(GL_COLOR_BUFFER_BIT);
        ++m_frame;
        return true;
    }

    bool drawLayer(const GpuLayer& L) override {
        if (!L.rgba || L.lw <= 0 || L.lh <= 0) return true;
        const GLenum work = m_ok16f ? GL_RGBA16F : GL_RGBA8;
        // 1) vormultiplizierte (und farbkorrigierte) Ebene – Titel aus dem Zwischenspeicher
        const Target* layer = nullptr;
        if (L.cacheKey) {
            auto it = m_cache.find(L.cacheKey);
            if (it != m_cache.end() && it->second.w == L.lw && it->second.h == L.lh) {
                layer = &it->second;
                m_cacheUse[L.cacheKey] = m_frame;
            }
        }
        if (!layer) {
            // Ziel zuerst anlegen: makeTarget bindet seine Textur und würde sonst
            // die hochgeladene Ebene aus Einheit 0 verdrängen
            Target* dst;
            if (L.cacheKey) {
                trimCache();
                dst = &m_cache[L.cacheKey];
                m_cacheUse[L.cacheKey] = m_frame;
                if (dst->w != L.lw || dst->h != L.lh) {
                    release(*dst);
                    if (!makeTarget(*dst, L.lw, L.lh, work)) return false;
                }
            } else {
                dst = &target(0, L.lw, L.lh, work);
            }
            m_f->glActiveTexture(GL_TEXTURE0);
            m_f->glBindTexture(GL_TEXTURE_2D, m_upload);
            m_f->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            if (m_uploadW != L.lw || m_uploadH != L.lh) {
                m_f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, L.lw, L.lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, L.rgba);
                m_uploadW = L.lw;
                m_uploadH = L.lh;
            } else {
                m_f->glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, L.lw, L.lh, GL_RGBA, GL_UNSIGNED_BYTE, L.rgba);
            }
            setFilter(GL_NEAREST);
            m_f->glUseProgram(m_prep);
            uni1i(m_prep, "src", 0);
            uni1i(m_prep, "grade", L.grade ? 1 : 0);
            if (L.grade) {
                const ColorGrade& g = L.color;
                const double expo = std::pow(2.0, g.exposure);
                m_f->glUniform3f(loc(m_prep, "mulc"), float(expo * (1.0 + 0.12 * g.temperature)), float(expo * (1.0 - 0.10 * g.tint)),
                                 float(expo * (1.0 - 0.12 * g.temperature)));
                uni1f(m_prep, "gainv", float(g.gain));
                uni1f(m_prep, "lift", float(g.lift));
                uni1f(m_prep, "invGamma", float(1.0 / std::max(0.05, g.gamma)));
                uni1f(m_prep, "contrast", float(g.contrast));
                uni1f(m_prep, "sat", float(std::lround(g.saturation * 256.0) / 256.0));
            }
            pass(*dst, m_prep);
            layer = dst;
        }
        // 2) Unschärfe (auf verkleinerter Ebene wie die CPU)
        const Target* src = layer;
        int factor = 1;
        if (L.blurRadius >= 0.5 && L.lw >= 2 && L.lh >= 2) {
            factor = L.blurRadius >= 20 ? 4 : L.blurRadius >= 6 ? 2 : 1;
            const int sw = std::max(2, L.lw / factor), sh = std::max(2, L.lh / factor);
            const int r = std::max(1, static_cast<int>(std::lround(L.blurRadius * 0.58 / factor)));
            const float sigma = static_cast<float>(std::sqrt(static_cast<double>(r) * (r + 1)));   // 3 Box-Durchgänge ≈ Gauß
            const int rad = std::max(1, static_cast<int>(std::ceil(sigma * 3.0f)));
            Target& a = target(1, sw, sh, work);
            Target& b = target(2, sw, sh, work);
            bindTex(src->tex, GL_NEAREST);
            m_f->glUseProgram(m_down);
            uni1i(m_down, "src", 0);
            uni1i(m_down, "factor", factor);
            m_f->glUniform2i(loc(m_down, "srcSize"), src->w, src->h);
            pass(a, m_down);
            m_f->glUseProgram(m_blur);
            uni1i(m_blur, "src", 0);
            m_f->glUniform2i(loc(m_blur, "size"), sw, sh);
            uni1f(m_blur, "sigma", sigma);
            uni1i(m_blur, "radius", rad);
            bindTex(a.tex, GL_NEAREST);
            m_f->glUniform2i(loc(m_blur, "dir"), 1, 0);
            pass(b, m_blur);
            bindTex(b.tex, GL_NEAREST);
            m_f->glUniform2i(loc(m_blur, "dir"), 0, 1);
            pass(a, m_blur);
            src = &a;
        }
        // 3) ins Ausgabebild
        m_f->glBindFramebuffer(GL_FRAMEBUFFER, m_out.fbo);
        m_f->glViewport(0, 0, m_w, m_h);
        m_f->glEnable(GL_BLEND);
        m_f->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        m_f->glUseProgram(m_comp);
        uni1i(m_comp, "src", 0);
        uni1f(m_comp, "opacity", L.opacity);
        uni1i(m_comp, "masked", L.masked ? 1 : 0);
        if (L.masked) {
            const Mask& mk = L.mask;
            uni1i(m_comp, "shape", mk.shape == MaskShape::Rectangle ? 1 : 2);
            m_f->glUniform2f(loc(m_comp, "mc"), float(mk.cx * m_w), float(mk.cy * m_h));
            m_f->glUniform2f(loc(m_comp, "mhalf"), float(std::max(0.5, mk.w * m_w * 0.5)), float(std::max(0.5, mk.h * m_h * 0.5)));
            uni1f(m_comp, "feather", float(std::max(1.0, mk.feather * std::min(m_w, m_h))));
            uni1i(m_comp, "invertMask", mk.invert ? 1 : 0);
        }
        // Gleiche Größe ohne Drehung: auf ganze Pixel setzen (wie die CPU, 1:1)
        double cx = L.cx, cy = L.cy;
        const bool exact = std::abs(L.angle) < 1e-9 && std::abs(L.outW - L.lw) < 0.51 && std::abs(L.outH - L.lh) < 0.51;
        double ow = L.outW, oh = L.outH;
        if (exact) {
            ow = L.lw;
            oh = L.lh;
            cx = std::lround(cx - L.lw / 2.0) + L.lw / 2.0;
            cy = std::lround(cy - L.lh / 2.0) + L.lh / 2.0;
        }
        // Rand: durchsichtig außerhalb (weiche Kanten beim Drehen); verkleinerte Unschärfe am Rand klemmen wie die CPU
        bindTex(src->tex, exact && factor == 1 ? GL_NEAREST : GL_LINEAR, factor == 1);
        const double cs = std::cos(L.angle), sn = std::sin(L.angle);
        // Ecken (u,v) → gedreht um den Mittelpunkt (gleiche Drehrichtung wie die CPU)
        const float u1 = float(src->w) / float(texW(*src)), v1 = float(src->h) / float(texH(*src));
        auto corner = [&](double u, double v, float* out) {
            const double dx = (u - 0.5) * ow, dy = (v - 0.5) * oh;
            out[0] = float(cx + dx * cs - dy * sn);
            out[1] = float(cy + dx * sn + dy * cs);
            out[2] = float(u) * u1;
            out[3] = float(v) * v1;
        };
        float q[16];
        corner(0, 0, q);
        corner(1, 0, q + 4);
        corner(0, 1, q + 8);
        corner(1, 1, q + 12);
        quad(q);
        m_f->glDisable(GL_BLEND);
        return m_f->glGetError() == GL_NO_ERROR;
    }

    bool endFrame(std::vector<std::uint8_t>& rgba) override {
        rgba.resize(static_cast<std::size_t>(m_w) * m_h * 4);
        m_f->glBindFramebuffer(GL_FRAMEBUFFER, m_out.fbo);
        m_f->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        m_f->glReadPixels(0, 0, m_w, m_h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        return m_f->glGetError() == GL_NO_ERROR;
    }

private:
    QOffscreenSurface* m_surface = nullptr;
    QOpenGLContext* m_ctx = nullptr;
    QOpenGLExtraFunctions* m_f = nullptr;
    GLuint m_prep = 0, m_down = 0, m_blur = 0, m_comp = 0, m_vao = 0, m_vbo = 0, m_upload = 0;
    int m_uploadW = 0, m_uploadH = 0;
    bool m_ok16f = false;
    Target m_out;
    std::map<std::tuple<int, int, int, GLenum>, Target> m_targets;
    std::map<std::uint64_t, Target> m_cache;
    std::map<std::uint64_t, std::uint64_t> m_cacheUse;
    std::uint64_t m_frame = 0;
    int m_w = 0, m_h = 0;
    std::string m_name;

    static int texW(const Target& t) { return t.w; }
    static int texH(const Target& t) { return t.h; }

    GLint loc(GLuint p, const char* n) { return m_f->glGetUniformLocation(p, n); }
    void uni1i(GLuint p, const char* n, int v) { m_f->glUniform1i(loc(p, n), v); }
    void uni1f(GLuint p, const char* n, float v) { m_f->glUniform1f(loc(p, n), v); }

    GLuint program(const char* vs, const char* fs) {
        auto shader = [&](GLenum type, const char* src) -> GLuint {
            GLuint s = m_f->glCreateShader(type);
            m_f->glShaderSource(s, 1, &src, nullptr);
            m_f->glCompileShader(s);
            GLint ok = 0;
            m_f->glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                char log[1024] = {};
                m_f->glGetShaderInfoLog(s, sizeof log, nullptr, log);
                qWarning("GPU-Shader: %s", log);
                m_f->glDeleteShader(s);
                return 0;
            }
            return s;
        };
        GLuint v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
        if (!v || !f) return 0;
        GLuint p = m_f->glCreateProgram();
        m_f->glAttachShader(p, v);
        m_f->glAttachShader(p, f);
        m_f->glLinkProgram(p);
        m_f->glDeleteShader(v);
        m_f->glDeleteShader(f);
        GLint ok = 0;
        m_f->glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            m_f->glDeleteProgram(p);
            return 0;
        }
        return p;
    }

    bool makeTarget(Target& t, int w, int h, GLenum fmt) {
        m_f->glGenTextures(1, &t.tex);
        m_f->glBindTexture(GL_TEXTURE_2D, t.tex);
        m_f->glTexImage2D(GL_TEXTURE_2D, 0, fmt, w, h, 0, GL_RGBA, fmt == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, nullptr);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        m_f->glGenFramebuffers(1, &t.fbo);
        m_f->glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        m_f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
        t.w = w;
        t.h = h;
        t.fmt = fmt;
        const bool ok = m_f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        m_f->glGetError();
        return ok;
    }
    void release(Target& t) {
        if (t.fbo) m_f->glDeleteFramebuffers(1, &t.fbo);
        if (t.tex) m_f->glDeleteTextures(1, &t.tex);
        t = Target{};
    }
    Target& target(int slot, int w, int h, GLenum fmt) {
        Target& t = m_targets[{slot, w, h, fmt}];
        if (!t.fbo) makeTarget(t, w, h, fmt);
        // Alte Größen dieses Platzes aufräumen (Fenstergröße geändert)
        for (auto it = m_targets.begin(); it != m_targets.end();) {
            if (std::get<0>(it->first) == slot && &it->second != &t) {
                release(it->second);
                it = m_targets.erase(it);
            } else {
                ++it;
            }
        }
        return m_targets[{slot, w, h, fmt}];
    }
    void trimCache() {
        while (m_cache.size() >= 24) {   // ältesten Titel verwerfen
            auto oldest = std::min_element(m_cacheUse.begin(), m_cacheUse.end(),
                                           [](const auto& a, const auto& b) { return a.second < b.second; });
            release(m_cache[oldest->first]);
            m_cache.erase(oldest->first);
            m_cacheUse.erase(oldest);
        }
    }
    void setFilter(GLenum filter) {
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    void bindTex(GLuint tex, GLenum filter, bool border = false) {
        m_f->glActiveTexture(GL_TEXTURE0);
        m_f->glBindTexture(GL_TEXTURE_2D, tex);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        // Außerhalb durchsichtig (wie die CPU: fehlende Nachbarn zählen nicht)
        const GLenum wrap = border ? GL_CLAMP_TO_BORDER : GL_CLAMP_TO_EDGE;
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        m_f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
        if (border) {
            const float zero[4] = {0, 0, 0, 0};
            m_f->glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, zero);
        }
    }
    // Vollbild-Durchgang in ein Ziel
    void pass(const Target& dst, GLuint prog) {
        m_f->glBindFramebuffer(GL_FRAMEBUFFER, dst.fbo);
        m_f->glViewport(0, 0, dst.w, dst.h);
        m_f->glDisable(GL_BLEND);
        m_f->glUniform2f(loc(prog, "target"), float(dst.w), float(dst.h));
        const float w = float(dst.w), h = float(dst.h);
        const float q[16] = {0, 0, 0, 0, w, 0, 1, 0, 0, h, 0, 1, w, h, 1, 1};
        quad(q);
    }
    void quad(const float* q) {
        GLint prog = 0;
        m_f->glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
        if (prog == static_cast<GLint>(m_comp)) m_f->glUniform2f(loc(m_comp, "target"), float(m_w), float(m_h));
        m_f->glBindVertexArray(m_vao);
        m_f->glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        m_f->glBufferData(GL_ARRAY_BUFFER, 16 * sizeof(float), q, GL_STREAM_DRAW);
        m_f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
};

QString g_renderer;
bool g_software = false;

}  // namespace

QString initGpuRendering() {
    if (!QOpenGLContext::supportsThreadedOpenGL()) return {};
    SurfacePool& p = pool();
    for (int i = 0; i < 6; ++i) {
        auto* s = new QOffscreenSurface;
        s->setFormat(glFormat());
        s->create();
        if (!s->isValid()) {
            delete s;
            break;
        }
        p.give(s);
    }
    // Probe im GUI-Thread: kann die GPU unsere Shader?
    {
        GlBackend probe;
        if (!probe.init()) return {};
        g_renderer = QString::fromStdString(probe.name());
        const QString r = g_renderer.toLower();
        g_software = r.contains(QLatin1String("llvmpipe")) || r.contains(QLatin1String("softpipe")) || r.contains(QLatin1String("swiftshader")) ||
                     r.contains(QLatin1String("basic render")) || r.contains(QLatin1String("gdi generic")) || r.contains(QLatin1String("software"));
    }
    setGpuBackendFactory([]() -> std::unique_ptr<GpuBackend> {
        auto b = std::make_unique<GlBackend>();
        if (!b->init()) return nullptr;
        return b;
    });
    return g_renderer;
}

QString gpuRendererName() { return g_renderer; }
bool gpuIsSoftware() { return g_software; }
