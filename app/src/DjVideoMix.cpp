#include "DjVideoMix.h"

#include <QPainter>
#include <algorithm>

#include "loggx/engine/Dj.h"

using namespace loggx;

std::array<double, 2> DjVideoMix::weights(const DjMixer& m) {
    const double xf = m.crossfader();
    std::array<double, 2> w{};
    for (int d = 0; d < 2; ++d) {
        if (!m.track(d)) continue;
        const double side = d == 0 ? std::clamp(1.0 - xf, 0.0, 1.0) : std::clamp(1.0 + xf, 0.0, 1.0);
        w[static_cast<std::size_t>(d)] = std::clamp(m.fader(d), 0.0, 1.0) * side * (m.playing(d) ? 1.0 : 0.6);
    }
    return w;
}

QImage DjVideoMix::render(const DjMixer& mixer, int w, int h, bool* hasVideo) {
    QImage out(std::max(2, w), std::max(2, h), QImage::Format_RGBA8888);
    out.fill(Qt::black);
    const auto wt = weights(mixer);
    bool any = false;
    // Zuerst das schwächere Deck, darüber das stärkere mit seinem Anteil
    std::array<int, 2> order = {0, 1};
    if (wt[0] > wt[1]) std::swap(order[0], order[1]);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    double drawnWeight = 0;
    for (int d : order) {
        Deck& dk = m_decks[static_cast<std::size_t>(d)];
        const auto t = mixer.track(d);
        const std::string path = t ? t->path : std::string();
        if (path != dk.path) {
            dk = {};
            dk.path = path;
            if (!path.empty()) {
                MediaAsset a;
                dk.video = probeMedia(path, a) && a.hasVideo && !a.isStill && a.width > 0;
                if (dk.video) {
                    dk.reader = std::make_unique<VideoReader>();
                    dk.video = dk.reader->open(path);
                    dk.w = a.width;
                    dk.h = a.height;
                }
            }
        }
        if (!dk.video) continue;
        any = true;
        const double weight = wt[static_cast<std::size_t>(d)];
        if (weight <= 0.01) continue;
        // ins Bild einpassen
        const double k = std::min(static_cast<double>(out.width()) / dk.w, static_cast<double>(out.height()) / dk.h);
        const int vw = std::max(2, static_cast<int>(dk.w * k)), vh = std::max(2, static_cast<int>(dk.h * k));
        const TimeUs pos = static_cast<TimeUs>(mixer.position(d) * 1e6);
        if (!dk.reader->frameAt(pos, vw, vh, dk.px)) continue;
        const QImage frame(dk.px.data(), vw, vh, vw * 4, QImage::Format_RGBA8888);
        // Anteil: das erste (schwächere) Deck deckend, das zweite nach Verhältnis
        const double total = wt[0] + wt[1];
        p.setOpacity(drawnWeight <= 0 ? 1.0 : std::clamp(weight / std::max(1e-6, total), 0.0, 1.0));
        p.drawImage(QPointF((out.width() - vw) / 2.0, (out.height() - vh) / 2.0), frame);
        drawnWeight += weight;
    }
    p.end();
    if (hasVideo) *hasVideo = any;
    return out;
}
