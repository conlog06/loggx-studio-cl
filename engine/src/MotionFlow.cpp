// Bewegung im Bild: optischer Fluss (Lucas-Kanade, grob → fein auf einem
// Gitter). Darauf bauen auf: Stabilisieren (Kamerabahn schätzen und glätten)
// und berechnete Zwischenbilder für Zeitlupe.
#include <algorithm>
#include <cmath>

#include "Parallel.h"
#include "loggx/engine/Engine.h"
#include "loggx/media/Media.h"

namespace loggx {

namespace {

struct Plane {
    int w = 0, h = 0;
    std::vector<float> px;
    float at(int x, int y) const { return px[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; }
    float sample(float x, float y) const {
        x = std::clamp(x, 0.0f, static_cast<float>(w - 1));
        y = std::clamp(y, 0.0f, static_cast<float>(h - 1));
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
        const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        const float* a = &px[static_cast<std::size_t>(y0) * w];
        const float* b = &px[static_cast<std::size_t>(y1) * w];
        return (a[x0] * (1 - fx) + a[x1] * fx) * (1 - fy) + (b[x0] * (1 - fx) + b[x1] * fx) * fy;
    }
};

Plane half(const Plane& p) {
    Plane o;
    o.w = std::max(1, p.w / 2);
    o.h = std::max(1, p.h / 2);
    o.px.resize(static_cast<std::size_t>(o.w) * o.h);
    for (int y = 0; y < o.h; ++y)
        for (int x = 0; x < o.w; ++x)
            o.px[static_cast<std::size_t>(y) * o.w + x] =
                0.25f * (p.at(x * 2, y * 2) + p.at(x * 2 + 1, y * 2) + p.at(x * 2, y * 2 + 1) + p.at(x * 2 + 1, y * 2 + 1));
    return o;
}

// RGBA → Graustufen mit Blockmittel auf höchstens maxW Breite
Plane grayOf(const std::uint8_t* rgba, int w, int h, int maxW) {
    Plane g;
    const int f = std::max(1, (w + maxW - 1) / maxW);
    g.w = std::max(1, w / f);
    g.h = std::max(1, h / f);
    g.px.resize(static_cast<std::size_t>(g.w) * g.h);
    parallelRows(0, g.h, [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y)
            for (int x = 0; x < g.w; ++x) {
                int s = 0;
                for (int j = 0; j < f; ++j) {
                    const std::uint8_t* p = rgba + (static_cast<std::size_t>(y * f + j) * w + x * f) * 4;
                    for (int i = 0; i < f; ++i, p += 4) s += 77 * p[0] + 150 * p[1] + 29 * p[2];
                }
                g.px[static_cast<std::size_t>(y) * g.w + x] = static_cast<float>(s) / (256.0f * f * f);
            }
    });
    return g;
}

constexpr int kStep = 4, kRad = 4;

struct Field {          // Vektoren auf einem Gitter (alle kStep Pixel der Ebene)
    int gw = 0, gh = 0;
    int w = 0, h = 0;   // Größe der Ebene
    std::vector<float> u, v, conf;
    float get(const std::vector<float>& f, float x, float y) const {   // in Ebenen-Pixeln
        x = std::clamp((x - kStep / 2.0f) / kStep, 0.0f, static_cast<float>(gw - 1));
        y = std::clamp((y - kStep / 2.0f) / kStep, 0.0f, static_cast<float>(gh - 1));
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y), x1 = std::min(x0 + 1, gw - 1), y1 = std::min(y0 + 1, gh - 1);
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        const auto at = [&](int a, int b) { return f[static_cast<std::size_t>(b) * gw + a]; };
        return (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
    }
};

void median3(const Field& f, std::vector<float>& ch) {
    std::vector<float> out(ch.size());
    parallelRows(0, f.gh, [&](int ya, int yb) {
        float n[9];
        for (int y = ya; y < yb; ++y)
            for (int x = 0; x < f.gw; ++x) {
                int k = 0;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                        n[k++] = ch[static_cast<std::size_t>(std::clamp(y + j, 0, f.gh - 1)) * f.gw + std::clamp(x + i, 0, f.gw - 1)];
                std::nth_element(n, n + 4, n + 9);
                out[static_cast<std::size_t>(y) * f.gw + x] = n[4];
            }
    });
    ch.swap(out);
}

// Fluss von A nach B: Punkt p in A liegt in B bei p + (u,v)
Field flowBetween(const Plane& A0, const Plane& B0) {
    std::vector<Plane> A{A0}, B{B0};
    while (A.size() < 5 && A.back().w >= 48 && A.back().h >= 48) {
        A.push_back(half(A.back()));
        B.push_back(half(B.back()));
    }
    Field prev;
    for (std::size_t l = A.size(); l-- > 0;) {
        const Plane &a = A[l], &b = B[l];
        Field f;
        f.w = a.w;
        f.h = a.h;
        f.gw = std::max(1, a.w / kStep);
        f.gh = std::max(1, a.h / kStep);
        const std::size_t n = static_cast<std::size_t>(f.gw) * f.gh;
        f.u.assign(n, 0.0f);
        f.v.assign(n, 0.0f);
        f.conf.assign(n, 0.0f);
        parallelRows(0, f.gh, [&](int ya, int yb) {
            constexpr int S = 2 * kRad + 1;
            float ia[S * S], ix[S * S], iy[S * S];
            for (int gy = ya; gy < yb; ++gy)
                for (int gx = 0; gx < f.gw; ++gx) {
                    const int cx = gx * kStep + kStep / 2, cy = gy * kStep + kStep / 2;
                    float u = 0, v = 0;
                    if (prev.gw > 0) {
                        u = 2.0f * prev.get(prev.u, cx / 2.0f, cy / 2.0f);
                        v = 2.0f * prev.get(prev.v, cx / 2.0f, cy / 2.0f);
                    }
                    const float u0 = u, v0 = v;
                    float hxx = 0, hxy = 0, hyy = 0;
                    int k = 0;
                    for (int j = -kRad; j <= kRad; ++j)
                        for (int i = -kRad; i <= kRad; ++i, ++k) {
                            const int x = cx + i, y = cy + j;
                            ia[k] = a.at(x, y);
                            ix[k] = 0.5f * (a.at(x + 1, y) - a.at(x - 1, y));
                            iy[k] = 0.5f * (a.at(x, y + 1) - a.at(x, y - 1));
                            hxx += ix[k] * ix[k];
                            hxy += ix[k] * iy[k];
                            hyy += iy[k] * iy[k];
                        }
                    const float eig = 0.5f * (hxx + hyy - std::sqrt((hxx - hyy) * (hxx - hyy) + 4 * hxy * hxy));
                    // etwas Dämpfung: strukturlose Stellen behalten den groben Wert
                    const float reg = 40.0f;
                    const float a11 = hxx + reg, a22 = hyy + reg, det = a11 * a22 - hxy * hxy;
                    float err = 0;
                    for (int it = 0; it < 6; ++it) {
                        float bx = 0, by = 0;
                        err = 0;
                        k = 0;
                        for (int j = -kRad; j <= kRad; ++j)
                            for (int i = -kRad; i <= kRad; ++i, ++k) {
                                const float d = ia[k] - b.sample(static_cast<float>(cx + i) + u, static_cast<float>(cy + j) + v);
                                bx += d * ix[k];
                                by += d * iy[k];
                                err += std::abs(d);
                            }
                        const float du = (a22 * bx - hxy * by) / det, dv = (a11 * by - hxy * bx) / det;
                        u += du;
                        v += dv;
                        if (du * du + dv * dv < 1e-4f) break;
                    }
                    // weggelaufen? groben Wert behalten
                    if (std::abs(u - u0) > 6.0f || std::abs(v - v0) > 6.0f) {
                        u = u0;
                        v = v0;
                        err = 1e6f;
                    }
                    const std::size_t at = static_cast<std::size_t>(gy) * f.gw + gx;
                    f.u[at] = u;
                    f.v[at] = v;
                    f.conf[at] = std::min(1.0f, eig / 400.0f) / (1.0f + err / (S * S) / 8.0f);
                }
        }, 4);
        median3(f, f.u);
        median3(f, f.v);
        prev = std::move(f);
    }
    return prev;
}

struct Rigid {
    double x = 0, y = 0, r = 0;   // Verschiebung in Bildbreiten, Drehung (rad)
    bool ok = false;
};

// Robuste Ähnlichkeitsabbildung aus dem Fluss (bewegte Personen zählen kaum)
Rigid fitRigid(const Field& f) {
    std::vector<std::size_t> idx;
    for (std::size_t i = 0; i < f.conf.size(); ++i)
        if (f.conf[i] > 0.15f) idx.push_back(i);
    Rigid out;
    if (idx.size() < 24) return out;
    const auto median = [&](const std::vector<float>& ch) {
        std::vector<float> v;
        v.reserve(idx.size());
        for (std::size_t i : idx) v.push_back(ch[i]);
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
        return static_cast<double>(v[v.size() / 2]);
    };
    double a = 0, b = 0, tx = median(f.u), ty = median(f.v);   // u = a·x − b·y + tx, v = b·x + a·y + ty
    double inl = 0;
    for (int it = 0; it < 12; ++it) {
        const double s2 = it < 4 ? 4.0 : 0.6;
        double W = 0, X = 0, Y = 0, U = 0, V = 0, R2 = 0, A = 0, B = 0;
        inl = 0;
        for (std::size_t i : idx) {
            const double x = (static_cast<double>(i % f.gw) + 0.5) * kStep - f.w / 2.0, y = (static_cast<double>(i / f.gw) + 0.5) * kStep - f.h / 2.0;
            const double ru = f.u[i] - (a * x - b * y + tx), rv = f.v[i] - (b * x + a * y + ty), e = ru * ru + rv * rv;
            const double w = f.conf[i] / ((1 + e / s2) * (1 + e / s2));
            if (e < 1.0) inl += 1;
            W += w; X += w * x; Y += w * y; U += w * f.u[i]; V += w * f.v[i];
            R2 += w * (x * x + y * y);
            A += w * (x * f.u[i] + y * f.v[i]);
            B += w * (x * f.v[i] - y * f.u[i]);
        }
        if (W < 1e-6) return out;
        const double d = R2 - (X * X + Y * Y) / W;
        if (d < 1e-6) return out;
        a = (A - (X * U + Y * V) / W) / d;
        b = (B - (X * V - Y * U) / W) / d;
        tx = (U - a * X + b * Y) / W;
        ty = (V - b * X - a * Y) / W;
    }
    if (inl < 0.25 * static_cast<double>(idx.size())) return out;   // Schnitt im Material oder nichts Gemeinsames
    out.x = tx / f.w;
    out.y = ty / f.w;
    out.r = std::atan2(b, 1.0 + a);
    out.ok = std::abs(out.x) < 0.3 && std::abs(out.y) < 0.3 && std::abs(out.r) < 0.3;
    return out;
}

std::vector<double> gauss(const std::vector<double>& v, double sigma) {
    const int R = std::max(1, static_cast<int>(std::ceil(sigma * 3)));
    std::vector<double> k(static_cast<std::size_t>(R + 1));
    for (int i = 0; i <= R; ++i) k[static_cast<std::size_t>(i)] = std::exp(-0.5 * i * i / (sigma * sigma));
    const int n = static_cast<int>(v.size());
    std::vector<double> o(v.size());
    parallelRows(0, n, [&](int a, int b) {
        for (int i = a; i < b; ++i) {
            // am Rand symmetrisch verkürzen: gerade Bewegung bleibt gerade
            const int r = std::min({R, i, n - 1 - i});
            double s = v[static_cast<std::size_t>(i)] * k[0], w = k[0];
            for (int j = 1; j <= r; ++j) {
                s += (v[static_cast<std::size_t>(i - j)] + v[static_cast<std::size_t>(i + j)]) * k[static_cast<std::size_t>(j)];
                w += 2 * k[static_cast<std::size_t>(j)];
            }
            o[static_cast<std::size_t>(i)] = s / w;
        }
    });
    return o;
}

// Zoom, damit nach Drehung r und Verschiebung (x,y) kein Rand zu sehen ist
double zoomFor(double x, double y, double r, double aspect) {   // aspect = Höhe/Breite
    const double c = std::cos(r), s = std::sin(r), hx = 0.5, hy = 0.5 * aspect;
    const double ex = c * x + s * y, ey = -s * x + c * y;       // R⁻¹·d
    double z = 1.0;
    for (int k = 0; k < 4; ++k) {
        const double qx = (k & 1 ? hx : -hx), qy = (k & 2 ? hy : -hy);
        const double ux = c * qx + s * qy, uy = -s * qx + c * qy;
        z = std::max(z, std::abs(ux) / std::max(1e-3, hx - std::abs(ex)));
        z = std::max(z, std::abs(uy) / std::max(1e-3, hy - std::abs(ey)));
    }
    return z;
}

}  // namespace

StabilizeResult stabilizeClip(const Project& project, const std::string& clipId, int strength, const std::function<bool(double)>& progress) {
    StabilizeResult res;
    const Clip* c = project.findClip(clipId);
    const MediaAsset* a = c && c->kind == ClipKind::Media ? project.findAsset(c->assetId) : nullptr;
    if (!a || !a->hasVideo || a->isStill) {
        res.error = "Kein Videoclip";
        return res;
    }
    VideoReader reader;
    if (!reader.open(a->path)) {
        res.error = "Video nicht lesbar";
        return res;
    }
    const double fps = a->fps > 1 ? a->fps : 30.0;
    const TimeUs from = c->in, to = std::min(c->sourceTime(c->end()), a->duration > 0 ? a->duration : INT64_MAX);
    const int w = std::min(480, a->width), h = std::max(16, static_cast<int>(std::lround(static_cast<double>(w) * a->height / a->width)));
    std::vector<TimeUs> times;
    std::vector<double> px, py, pr;
    std::vector<std::uint8_t> rgba;
    Plane prev;
    double x = 0, y = 0, r = 0;
    for (TimeUs t = from; t < to;) {
        if (!reader.frameAt(t, w, h, rgba)) break;
        const TimeUs pts = reader.frameTime();
        t = std::max(t + 1000, std::max(reader.frameEnd(), pts + static_cast<TimeUs>(0.5e6 / fps)));
        if (!times.empty() && pts <= times.back()) continue;
        Plane g = grayOf(rgba.data(), w, h, 480);
        if (prev.w == g.w && prev.h == g.h) {
            const Rigid m = fitRigid(flowBetween(prev, g));
            if (m.ok) {
                x += m.x;
                y += m.y;
                r += m.r;
            }
        }
        prev = std::move(g);
        times.push_back(pts);
        px.push_back(x);
        py.push_back(y);
        pr.push_back(r);
        if (progress && !progress(static_cast<double>(pts - from) / static_cast<double>(std::max<TimeUs>(1, to - from)))) {
            res.cancelled = true;
            return res;
        }
    }
    const std::size_t n = times.size();
    if (n < 3) {
        res.error = "Clip zu kurz";
        return res;
    }
    strength = std::clamp(strength, 0, 2);
    const double sigma = fps * (strength == 0 ? 0.3 : strength == 1 ? 0.7 : 1.5);
    const double cap = strength == 0 ? 1.10 : strength == 1 ? 1.18 : 1.30;   // höchster Zoom
    const auto sx = gauss(px, sigma), sy = gauss(py, sigma), sr = gauss(pr, sigma);
    const double aspect = static_cast<double>(a->height) / a->width;
    std::vector<double> dx(n), dy(n), dr(n), amount(n, 1.0);
    for (std::size_t i = 0; i < n; ++i) {
        dx[i] = sx[i] - px[i];
        dy[i] = sy[i] - py[i];
        dr[i] = sr[i] - pr[i];
        if (zoomFor(dx[i], dy[i], dr[i], aspect) > cap) {   // zu viel: nur teilweise ausgleichen
            double lo = 0, hi = 1;
            for (int k = 0; k < 20; ++k) {
                const double m = 0.5 * (lo + hi);
                (zoomFor(dx[i] * m, dy[i] * m, dr[i] * m, aspect) > cap ? hi : lo) = m;
            }
            amount[i] = lo;
        }
    }
    // weich dorthin (erst Minimum im Fenster, dann glätten): kein Ruck beim Begrenzen
    const int win = std::max(1, static_cast<int>(fps * 0.4));
    std::vector<double> low(n, 1.0);
    for (std::size_t i = 0; i < n; ++i)
        for (int k = -win; k <= win; ++k) {
            const long j = static_cast<long>(i) + k;
            if (j >= 0 && j < static_cast<long>(n)) low[i] = std::min(low[i], amount[static_cast<std::size_t>(j)]);
        }
    double sumBefore = 0, sumAfter = 0;
    res.stab.zoom = 1.0;
    for (std::size_t i = 0; i < n; ++i) {
        double s = 0;
        int cnt = 0;
        for (int k = -win; k <= win; ++k) {
            const long j = static_cast<long>(i) + k;
            if (j >= 0 && j < static_cast<long>(n)) s += low[static_cast<std::size_t>(j)], ++cnt;
        }
        const double m = s / cnt;
        dx[i] *= m;
        dy[i] *= m;
        dr[i] *= m;
        res.stab.zoom = std::max(res.stab.zoom, zoomFor(dx[i], dy[i], dr[i], aspect));
        res.stab.frames.push_back({times[i], static_cast<float>(dx[i]), static_cast<float>(dy[i]), static_cast<float>(dr[i])});
        if (i >= 2) {   // Zittern = Änderung der Geschwindigkeit
            const auto j2 = [&](auto get) { return std::abs(get(i) - 2 * get(i - 1) + get(i - 2)); };
            sumBefore += j2([&](std::size_t q) { return px[q]; }) + j2([&](std::size_t q) { return py[q]; });
            sumAfter += j2([&](std::size_t q) { return px[q] + dx[q]; }) + j2([&](std::size_t q) { return py[q] + dy[q]; });
        }
    }
    res.stab.zoom *= 1.002;
    res.stab.strength = strength;
    res.shakeBefore = sumBefore / static_cast<double>(n);
    res.shakeAfter = sumAfter / static_cast<double>(n);
    res.ok = true;
    return res;
}

// ------------------------------------------------------------ Zwischenbilder

struct FrameInterpolator::Impl {
    std::vector<std::uint8_t> a, b;
    int w = 0, h = 0;
    Field ab, ba;
};
FrameInterpolator::FrameInterpolator() : d(std::make_unique<Impl>()) {}
FrameInterpolator::~FrameInterpolator() = default;

void FrameInterpolator::setPair(std::vector<std::uint8_t> a, std::vector<std::uint8_t> b, int w, int h) {
    d->a = std::move(a);
    d->b = std::move(b);
    d->w = w;
    d->h = h;
    const Plane ga = grayOf(d->a.data(), w, h, 480), gb = grayOf(d->b.data(), w, h, 480);
    d->ab = flowBetween(ga, gb);
    d->ba = flowBetween(gb, ga);
}
const std::vector<std::uint8_t>& FrameInterpolator::second() const { return d->b; }

void FrameInterpolator::render(double tau, std::vector<std::uint8_t>& out) const {
    const int w = d->w, h = d->h;
    out.resize(static_cast<std::size_t>(w) * h * 4);
    const float t = static_cast<float>(std::clamp(tau, 0.0, 1.0));
    const float k = static_cast<float>(w) / static_cast<float>(d->ab.w);   // Fluss-Pixel → Bild-Pixel
    const auto fetch = [&](const std::vector<std::uint8_t>& img, float x, float y, float* o) {
        x = std::clamp(x, 0.0f, static_cast<float>(w - 1));
        y = std::clamp(y, 0.0f, static_cast<float>(h - 1));
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y), x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        const std::uint8_t* p00 = &img[(static_cast<std::size_t>(y0) * w + x0) * 4];
        const std::uint8_t* p10 = &img[(static_cast<std::size_t>(y0) * w + x1) * 4];
        const std::uint8_t* p01 = &img[(static_cast<std::size_t>(y1) * w + x0) * 4];
        const std::uint8_t* p11 = &img[(static_cast<std::size_t>(y1) * w + x1) * 4];
        const float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
        for (int c = 0; c < 4; ++c) o[c] = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
    };
    parallelRows(0, h, [&](int ya, int yb) {
        for (int y = ya; y < yb; ++y) {
            std::uint8_t* o = &out[static_cast<std::size_t>(y) * w * 4];
            for (int x = 0; x < w; ++x, o += 4) {
                const float gx = static_cast<float>(x) / k, gy = static_cast<float>(y) / k;
                const float u1 = d->ab.get(d->ab.u, gx, gy) * k, v1 = d->ab.get(d->ab.v, gx, gy) * k;
                const float u2 = d->ba.get(d->ba.u, gx, gy) * k, v2 = d->ba.get(d->ba.v, gx, gy) * k;
                // Zwei Vermutungen (Bewegung wie in A bzw. wie in B); es gewinnt die, bei
                // der beide Bilder am Zielpunkt übereinstimmen (Verdeckungen an Kanten)
                float a1[4], b1[4], a2[4], b2[4];
                const float fx = static_cast<float>(x), fy = static_cast<float>(y);
                fetch(d->a, fx - t * u1, fy - t * v1, a1);
                fetch(d->b, fx + (1 - t) * u1, fy + (1 - t) * v1, b1);
                fetch(d->a, fx + t * u2, fy + t * v2, a2);
                fetch(d->b, fx - (1 - t) * u2, fy - (1 - t) * v2, b2);
                float e1 = 0, e2 = 0;
                for (int c = 0; c < 3; ++c) {
                    e1 += std::abs(a1[c] - b1[c]);
                    e2 += std::abs(a2[c] - b2[c]);
                }
                const float w1 = 1.0f / (1.0f + e1 * e1), w2 = 1.0f / (1.0f + e2 * e2), s = 1.0f / (w1 + w2);
                for (int c = 0; c < 4; ++c) {
                    const float m1 = a1[c] * (1 - t) + b1[c] * t, m2 = a2[c] * (1 - t) + b2[c] * t;
                    o[c] = static_cast<std::uint8_t>(std::clamp((m1 * w1 + m2 * w2) * s + 0.5f, 0.0f, 255.0f));
                }
            }
        }
    }, 8);
}

}  // namespace loggx
