#include "LiveScene.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QPainterPath>
#include <QTextLayout>
#include <algorithm>
#include <cmath>

#include "loggx/media/Media.h"

void LiveFrameSlot::push(const QVideoFrame& f) {
    if (!f.isValid()) return;
    QMutexLocker lock(&mutex);
    frame = f;
    image = {};
    ++serial;
    error.clear();
}

void LiveFrameSlot::push(const QImage& i) {
    if (i.isNull()) return;
    QMutexLocker lock(&mutex);
    image = i;
    frame = {};
    ++serial;
    error.clear();
}

// RGB-Bilder (Bildschirm, Fenster) direkt kopieren; nur YUV (Webcam) braucht den Umweg über Qt
static QImage frameImage(QVideoFrame f) {
    const QImage::Format fmt = QVideoFrameFormat::imageFormatFromPixelFormat(f.pixelFormat());
    if (fmt != QImage::Format_Invalid && fmt != QImage::Format_Grayscale8 && f.map(QVideoFrame::ReadOnly)) {
        QImage view(f.bits(0), f.width(), f.height(), f.bytesPerLine(0), fmt);
        const QRect part = f.surfaceFormat().viewport();
        QImage copy = part.isValid() && part != view.rect() ? view.copy(part) : view.copy();
        f.unmap();
        if (!copy.isNull()) {
            // Bildschirme liefern Alpha manchmal ungesetzt: immer deckend
            if (copy.format() == QImage::Format_ARGB32_Premultiplied || copy.format() == QImage::Format_ARGB32) copy.reinterpretAsFormat(QImage::Format_RGB32);
            return copy;
        }
    }
    return f.toImage();
}

QString LiveSource::inputKey() const {
    if (type == QLatin1String("screen") || type == QLatin1String("window") || type == QLatin1String("camera")) return type + QLatin1Char(':') + device;
    return {};
}

QVariantMap LiveSource::toMap() const {
    return {{"id", id}, {"type", type}, {"name", name}, {"device", device}, {"path", path}, {"text", text},
            {"x", rect.x()}, {"y", rect.y()}, {"w", rect.width()}, {"h", rect.height()},
            {"visible", visible}, {"locked", locked}, {"mirror", mirror}, {"loop", loop}, {"fit", fit}, {"opacity", opacity}, {"round", round},
            {"cropL", cropL}, {"cropT", cropT}, {"cropR", cropR}, {"cropB", cropB},
            {"chroma", chroma}, {"key", key.name()}, {"chromaRange", chromaRange},
            {"color", color.name()}, {"background", background.name(QColor::HexArgb)}, {"fontSize", fontSize}, {"align", align}};
}

LiveSource LiveSource::fromMap(const QVariantMap& m) {
    LiveSource s;
    const auto num = [&](const char* k, double def, double lo, double hi) {
        bool ok = false;
        const double v = m.value(QLatin1String(k), def).toDouble(&ok);
        return ok && std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    };
    const auto on = [&](const char* k, bool def) { return m.value(QLatin1String(k), def).toBool(); };
    const auto col = [&](const char* k, const QColor& def) {
        const QColor c(m.value(QLatin1String(k)).toString());
        return c.isValid() ? c : def;
    };
    s.id = m.value(QStringLiteral("id")).toString();
    s.type = m.value(QStringLiteral("type")).toString();
    s.name = m.value(QStringLiteral("name")).toString();
    s.device = m.value(QStringLiteral("device")).toString();
    s.path = m.value(QStringLiteral("path")).toString();
    s.text = m.value(QStringLiteral("text")).toString();
    s.rect = QRectF(num("x", 0, -4, 4), num("y", 0, -4, 4), num("w", 1, 0.01, 8), num("h", 1, 0.01, 8));
    s.visible = on("visible", true);
    s.locked = on("locked", false);
    s.mirror = on("mirror", false);
    s.loop = on("loop", true);
    s.fit = static_cast<int>(num("fit", 0, 0, 2));
    s.opacity = num("opacity", 1, 0, 1);
    s.round = num("round", 0, 0, 1);
    s.cropL = num("cropL", 0, 0, 0.9);
    s.cropT = num("cropT", 0, 0, 0.9);
    s.cropR = num("cropR", 0, 0, 0.9);
    s.cropB = num("cropB", 0, 0, 0.9);
    s.chroma = on("chroma", false);
    s.key = col("key", s.key);
    s.chromaRange = num("chromaRange", 0.35, 0.05, 1);
    s.color = col("color", s.color);
    s.background = col("background", s.background);
    s.fontSize = num("fontSize", 0.06, 0.01, 0.5);
    s.align = static_cast<int>(num("align", 0, 0, 2));
    return s;
}

void liveChromaKey(QImage& img, const QColor& key, double range) {
    if (img.format() != QImage::Format_ARGB32) img = img.convertToFormat(QImage::Format_ARGB32);
    // Abstand in der Farbebene (Cb/Cr), Helligkeit zählt nicht
    const auto cb = [](int r, int g, int b) { return (-43 * r - 85 * g + 128 * b) / 256; };
    const auto cr = [](int r, int g, int b) { return (128 * r - 107 * g - 21 * b) / 256; };
    const int kb = cb(key.red(), key.green(), key.blue()), kr = cr(key.red(), key.green(), key.blue());
    const double keyLen = std::max(20.0, std::hypot(kb, kr));
    const double in = keyLen * range, out = in + keyLen * 0.25;
    const int in2 = static_cast<int>(in * in), out2 = static_cast<int>(out * out);
    const bool green = key.green() >= key.blue();
    for (int y = 0; y < img.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const int r = qRed(line[x]), g = qGreen(line[x]), b = qBlue(line[x]);
            const int db = cb(r, g, b) - kb, dr = cr(r, g, b) - kr, d2 = db * db + dr * dr;
            if (d2 <= in2) {
                line[x] = 0;
                continue;
            }
            int a = 255;
            if (d2 < out2) a = static_cast<int>(255 * (std::sqrt(static_cast<double>(d2)) - in) / (out - in));
            // Farbsaum: Schlüsselfarbe höchstens so stark wie die anderen
            const int g2 = green ? std::min(g, std::max(r, b)) : g, b2 = green ? b : std::min(b, std::max(r, g));
            const bool edge = d2 < out2 * 3;
            line[x] = qRgba(r, edge ? g2 : g, edge ? b2 : b, a);
        }
    }
}

QString liveExpandText(const QString& text, const LiveContext& ctx) {
    if (!text.contains(QLatin1Char('{'))) return text;
    QString t = text;
    const QDateTime now = QDateTime::currentDateTime();
    t.replace(QStringLiteral("{uhr}"), now.toString(QStringLiteral("HH:mm:ss")));
    t.replace(QStringLiteral("{datum}"), now.toString(QStringLiteral("dd.MM.yyyy")));
    const int s = static_cast<int>(ctx.seconds);
    t.replace(QStringLiteral("{live}"), QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0')));
    t.replace(QStringLiteral("{song}"), ctx.song);
    // {bis 20:15} = Countdown zur Uhrzeit
    for (qsizetype i = t.indexOf(QStringLiteral("{bis ")); i >= 0; i = t.indexOf(QStringLiteral("{bis "), i + 1)) {
        const qsizetype e = t.indexOf(QLatin1Char('}'), i);
        const QTime at = e > i ? QTime::fromString(t.mid(i + 5, e - i - 5).trimmed(), QStringLiteral("H:mm")) : QTime();
        if (!at.isValid()) continue;
        int left = now.time().secsTo(at);
        if (left < -12 * 3600) left += 24 * 3600;   // nach Mitternacht
        left = std::max(0, left);
        const QString c = left >= 3600 ? QStringLiteral("%1:%2:%3").arg(left / 3600).arg(left / 60 % 60, 2, 10, QLatin1Char('0')).arg(left % 60, 2, 10, QLatin1Char('0'))
                                       : QStringLiteral("%1:%2").arg(left / 60, 2, 10, QLatin1Char('0')).arg(left % 60, 2, 10, QLatin1Char('0'));
        t.replace(i, e - i + 1, c);
    }
    return t;
}

// ------------------------------------------------------------ Videos als Quelle

struct LiveComposer::Video {
    loggx::VideoReader video;
    loggx::AudioReader audio;
    loggx::MediaAsset asset;
    QString path;
    double start = -1, last = 0;
    bool ok = false, sound = false;
    std::vector<std::uint8_t> px;
    std::vector<float> buf;
    QImage image;

    explicit Video(const QString& p) : path(p) {
        const std::string f = p.toStdString();
        ok = loggx::probeMedia(f, asset) && asset.hasVideo && video.open(f);
        sound = ok && asset.hasAudio && audio.open(f, 48000);
    }
    void render(double clock, QSize size, bool loop) {
        if (!ok) return;
        if (start < 0 || clock - last > 1.0) {   // (wieder) sichtbar: von vorn
            start = clock;
            if (sound) audio.seek(0);
        }
        last = clock;
        const double len = std::max(0.05, static_cast<double>(asset.duration) / 1e6);
        double t = clock - start;
        if (t >= len) t = loop ? std::fmod(t, len) : len - 0.02;
        const double k = std::min({1.0, static_cast<double>(size.width()) / asset.width, static_cast<double>(size.height()) / asset.height});
        const int w = std::max(2, static_cast<int>(asset.width * k)) & ~1, h = std::max(2, static_cast<int>(asset.height * k)) & ~1;
        if (video.frameAt(static_cast<loggx::TimeUs>(t * 1e6), w, h, px)) image = QImage(px.data(), w, h, w * 4, QImage::Format_RGBA8888).convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
};

LiveComposer::LiveComposer() = default;
LiveComposer::~LiveComposer() = default;

void LiveComposer::prune(const std::vector<const LiveScene*>& scenes) {
    const auto used = [&](const QString& id, bool device) {
        for (const LiveScene* sc : scenes)
            for (const LiveSource& s : sc->sources)
                if (device ? s.inputKey() == id : s.id == id) return true;
        return false;
    };
    for (auto it = m_videos.begin(); it != m_videos.end();) it = used(it->first, false) ? std::next(it) : m_videos.erase(it);
    for (auto it = m_keyed.begin(); it != m_keyed.end();) it = used(it->first, false) ? std::next(it) : m_keyed.erase(it);
    for (auto it = m_frames.begin(); it != m_frames.end();) it = used(it->first, true) || used(it->first, false) ? std::next(it) : m_frames.erase(it);
}

void LiveComposer::addAudio(const LiveScene& scene, float* out, std::size_t frames) {
    for (const LiveSource& s : scene.sources) {
        if (!s.visible || s.type != QLatin1String("video")) continue;
        const auto it = m_videos.find(s.id);
        if (it == m_videos.end() || !it->second->sound || it->second->start < 0) continue;
        Video& v = *it->second;
        v.buf.assign(frames * 2, 0.0f);
        const std::size_t n = v.audio.read(v.buf.data(), frames);
        if (n < frames && s.loop) {
            v.audio.seek(0);
            v.audio.read(v.buf.data() + n * 2, frames - n);
        }
        for (std::size_t i = 0; i < frames * 2; ++i) out[i] += v.buf[i];
    }
}

QImage LiveComposer::sourceImage(const LiveSource& s, QSize box, const LiveContext& ctx, const LiveSlots& slotMap) {
    const QString key = s.inputKey();
    QImage img;
    quint64 serial = 0;
    if (!key.isEmpty()) {
        const auto it = slotMap.find(key);
        if (it == slotMap.end()) return {};
        Cached& c = m_frames[key];
        QVideoFrame f;
        QImage direct;
        {
            QMutexLocker lock(&it->second->mutex);
            if (it->second->serial == 0) return {};
            if (it->second->serial != c.serial) {
                f = it->second->frame;
                direct = it->second->image;
                c.serial = it->second->serial;
            }
        }
        if (f.isValid()) direct = frameImage(f);
        if (!direct.isNull()) c.image = direct;
        img = c.image;
        serial = c.serial;
    } else if (s.type == QLatin1String("image")) {
        Cached& c = m_frames[s.id];
        if (c.key != s.path) {
            c.key = s.path;
            c.image = QImage(s.path);
            if (c.image.width() > 4096 || c.image.height() > 4096) c.image = c.image.scaled(4096, 4096, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            if (!c.image.isNull()) c.image = c.image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            ++c.serial;
        }
        img = c.image;
        serial = c.serial;
    } else if (s.type == QLatin1String("video")) {
        auto& v = m_videos[s.id];
        if (!v || v->path != s.path) v = std::make_unique<Video>(s.path);
        v->render(ctx.clock, box, s.loop);
        img = v->image;
        serial = static_cast<quint64>(ctx.clock * 1000) + 1;
    }
    if (img.isNull() || !s.chroma) return img;
    Cached& k = m_keyed[s.id];
    const QString want = QStringLiteral("%1|%2|%3").arg(s.key.name()).arg(s.chromaRange).arg(box.width());
    if (k.serial != serial || k.key != want) {
        // nur so groß rechnen, wie es im Bild erscheint
        QImage small = img;
        if (img.width() > box.width() * 1.3 && img.height() > box.height() * 1.3) small = img.scaled(box, Qt::KeepAspectRatioByExpanding, Qt::FastTransformation);
        liveChromaKey(small, s.key, s.chromaRange);
        k.image = small.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        k.serial = serial;
        k.key = want;
    }
    return k.image;
}

namespace {
QFont liveFont(double px, bool bold) {
    QFont f;
    f.setPixelSize(std::max(4, static_cast<int>(std::lround(px))));
    f.setWeight(bold ? QFont::DemiBold : QFont::Normal);
    return f;
}

void drawText(QPainter& p, const LiveSource& s, const QRectF& r, double canvasH, const LiveContext& ctx) {
    const QString text = liveExpandText(s.text, ctx);
    p.setFont(liveFont(s.fontSize * canvasH, true));
    const double pad = s.background.alpha() > 0 ? s.fontSize * canvasH * 0.35 : 0;
    const int flags = Qt::TextWordWrap | Qt::AlignVCenter | (s.align == 1 ? Qt::AlignHCenter : s.align == 2 ? Qt::AlignRight : Qt::AlignLeft);
    const QRectF in = r.adjusted(pad, pad * 0.6, -pad, -pad * 0.6);
    if (s.background.alpha() > 0) {
        QRectF box = p.boundingRect(in, flags, text).adjusted(-pad, -pad * 0.6, pad, pad * 0.6);
        p.setPen(Qt::NoPen);
        p.setBrush(s.background);
        p.drawRoundedRect(box, pad * 0.6, pad * 0.6);
    } else {   // Schatten, damit Text auf jedem Bild lesbar ist
        p.setPen(QColor(0, 0, 0, 160));
        p.drawText(in.translated(canvasH * 0.002, canvasH * 0.0025), flags, text);
    }
    p.setPen(s.color);
    p.drawText(in, flags, text);
}

void drawChat(QPainter& p, const LiveSource& s, const QRectF& r, double canvasH, const LiveContext& ctx) {
    if (s.background.alpha() > 0) p.fillRect(r, s.background);
    const double px = s.fontSize * canvasH;
    const QFont bold = liveFont(px, true), normal = liveFont(px, false);
    const QFontMetricsF bm(bold);
    double y = r.bottom() - px * 0.3;
    p.save();
    p.setClipRect(r, Qt::IntersectClip);
    for (auto it = ctx.chat.rbegin(); it != ctx.chat.rend() && y > r.top(); ++it) {   // neueste unten
        const QString name = it->name + QStringLiteral(": ");
        // Name fett in seiner Farbe, dann der Text, umbrochen
        QTextLayout layout(name + it->text, normal);
        QTextCharFormat fmt;
        fmt.setFont(bold);
        fmt.setForeground(it->color.isValid() ? it->color : s.color);
        layout.setFormats({{0, static_cast<int>(name.size()), fmt}});
        layout.beginLayout();
        double h = 0;
        for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(std::max(10.0, r.width() - px * 0.6));
            line.setPosition(QPointF(0, h));
            h += line.height();
        }
        layout.endLayout();
        y -= h + px * 0.15;
        if (s.background.alpha() == 0) {
            p.setPen(QColor(0, 0, 0, 170));
            QTextLayout::FormatRange shadow{0, static_cast<int>(name.size() + it->text.size()), {}};
            shadow.format.setForeground(QColor(0, 0, 0, 170));
            layout.draw(&p, QPointF(r.left() + px * 0.3 + canvasH * 0.0015, y + canvasH * 0.002), {shadow});
        }
        p.setPen(s.color);
        layout.draw(&p, QPointF(r.left() + px * 0.3, y));
    }
    p.restore();
}
}  // namespace

void LiveComposer::draw(QPainter& p, const LiveScene& scene, QSize size, const LiveContext& ctx, const LiveSlots& slotMap) {
    for (const LiveSource& s : scene.sources) {
        if (!s.visible || s.opacity <= 0) continue;
        const QRectF r(s.rect.x() * size.width(), s.rect.y() * size.height(), s.rect.width() * size.width(), s.rect.height() * size.height());
        p.save();
        p.setOpacity(p.opacity() * s.opacity);
        if (s.type == QLatin1String("text")) {
            p.setRenderHint(QPainter::Antialiasing);
            drawText(p, s, r, size.height(), ctx);
        } else if (s.type == QLatin1String("chat")) {
            drawChat(p, s, r, size.height(), ctx);
        } else {
            QRectF target = r;
            QImage img;
            QRectF src;
            if (s.type != QLatin1String("color")) {
                img = sourceImage(s, r.size().toSize().expandedTo(QSize(2, 2)), ctx, slotMap);
                if (img.isNull()) {
                    p.restore();
                    continue;
                }
                const double cw = std::max(0.05, 1 - s.cropL - s.cropR), ch = std::max(0.05, 1 - s.cropT - s.cropB);
                src = QRectF(s.cropL * img.width(), s.cropT * img.height(), cw * img.width(), ch * img.height());
                if (s.fit == 0) {
                    const QSizeF z = src.size().scaled(r.size(), Qt::KeepAspectRatio);
                    target = QRectF(r.center().x() - z.width() / 2, r.center().y() - z.height() / 2, z.width(), z.height());
                } else if (s.fit == 1) {
                    const QSizeF z = r.size().scaled(src.size(), Qt::KeepAspectRatio);
                    src = QRectF(src.center().x() - z.width() / 2, src.center().y() - z.height() / 2, z.width(), z.height());
                }
            }
            if (s.round > 0) {
                QPainterPath path;
                path.addRoundedRect(target, target.width() / 2 * s.round, target.height() / 2 * s.round);
                p.setRenderHint(QPainter::Antialiasing);
                p.setClipPath(path, Qt::IntersectClip);
            }
            if (s.type == QLatin1String("color")) {
                p.fillRect(target, s.color);
            } else {
                if (s.mirror) {
                    p.translate(target.center().x() * 2, 0);
                    p.scale(-1, 1);
                }
                const bool same = std::abs(src.width() - target.width()) < 0.5 && std::abs(src.height() - target.height()) < 0.5;
                p.setRenderHint(QPainter::SmoothPixmapTransform, !same);
                p.drawImage(target, img, src);
            }
        }
        p.restore();
    }
}
