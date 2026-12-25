// Eigene, gezeichnete Sticker (keine fremden Bilder): weißer Rand, kräftige Farben.
// Zeichnet in ein Quadrat von −1 … 1 um den Ursprung.
#include "Stickers.h"

#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>
#include <cmath>
#include <tuple>

namespace {

QPainterPath poly(const QList<QPointF>& pts) {
    QPainterPath p;
    p.addPolygon(QPolygonF(pts));
    p.closeSubpath();
    return p;
}

QPainterPath starPath(int points, double inner, double phase = -M_PI_2) {
    QList<QPointF> pts;
    for (int i = 0; i < points * 2; ++i) {
        const double r = i % 2 ? inner : 0.95, a = phase + i * M_PI / points;
        pts << QPointF(r * std::cos(a), r * std::sin(a));
    }
    return poly(pts);
}

QPainterPath heartPath() {
    QPainterPath p(QPointF(0, 0.9));
    p.cubicTo(-1.5, -0.15, -0.75, -1.15, 0, -0.45);
    p.cubicTo(0.75, -1.15, 1.5, -0.15, 0, 0.9);
    return p;
}

QPainterPath textPath(const QString& t, double height, double maxWidth) {
    QFont f;
    f.setPixelSize(100);
    f.setWeight(QFont::Black);
    QPainterPath raw;
    raw.addText(0, 0, f, t);
    const QRectF b = raw.boundingRect();
    if (b.isEmpty()) return raw;
    const double k = std::min(height / b.height(), maxWidth / b.width());
    QTransform tr;
    tr.scale(k, k);
    tr.translate(-b.center().x(), -b.center().y());
    return tr.map(raw);
}

// Form mit weißem Rand und leichtem Schatten
void body(QPainter& p, const QPainterPath& path, const QColor& fill) {
    p.save();
    p.translate(0.03, 0.05);
    p.strokePath(path, QPen(QColor(0, 0, 0, 70), 0.17, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.restore();
    p.strokePath(path, QPen(Qt::white, 0.17, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.fillPath(path, fill);
}

void face(QPainter& p, const QString& kind) {
    QPainterPath head;
    head.addEllipse(QPointF(0, 0), 0.88, 0.88);
    body(p, head, QColor(0xff, 0xcf, 0x3f));
    const QColor dark(0x3a, 0x26, 0x10);
    const QPen line(dark, 0.09, Qt::SolidLine, Qt::RoundCap);
    p.setPen(Qt::NoPen);
    p.setBrush(dark);
    const auto eyes = [&](double r) {
        p.drawEllipse(QPointF(-0.32, -0.2), r * 0.8, r);
        p.drawEllipse(QPointF(0.32, -0.2), r * 0.8, r);
    };
    if (kind == QLatin1String("lachen")) {
        p.setPen(line);
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(-0.5, -0.38, 0.36, 0.36), 0, 180 * 16);
        p.drawArc(QRectF(0.14, -0.38, 0.36, 0.36), 0, 180 * 16);
        p.setPen(Qt::NoPen);
        p.setBrush(dark);
        p.drawPie(QRectF(-0.5, -0.4, 1.0, 1.05), 180 * 16, 180 * 16);
        p.setBrush(QColor(0x55, 0xb8, 0xff));
        p.drawEllipse(QPointF(-0.68, 0.12), 0.11, 0.17);
        p.drawEllipse(QPointF(0.68, 0.12), 0.11, 0.17);
    } else if (kind == QLatin1String("verliebt")) {
        for (double x : {-0.33, 0.33}) {
            p.save();
            p.translate(x, -0.2);
            p.scale(0.27, 0.27);
            p.fillPath(heartPath(), QColor(0xff, 0x3b, 0x5c));
            p.restore();
        }
        p.setBrush(dark);
        p.drawPie(QRectF(-0.4, -0.2, 0.8, 0.8), 180 * 16, 180 * 16);
    } else if (kind == QLatin1String("wow")) {
        eyes(0.15);
        p.drawEllipse(QPointF(0, 0.42), 0.18, 0.25);
    } else if (kind == QLatin1String("cool")) {
        QPainterPath g;
        g.addRoundedRect(QRectF(-0.66, -0.4, 0.58, 0.36), 0.12, 0.12);
        g.addRoundedRect(QRectF(0.08, -0.4, 0.58, 0.36), 0.12, 0.12);
        g.addRect(QRectF(-0.12, -0.36, 0.24, 0.09));
        p.fillPath(g, QColor(0x18, 0x1a, 0x22));
        p.setPen(line);
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(-0.4, -0.15, 0.8, 0.7), 200 * 16, 140 * 16);
    } else if (kind == QLatin1String("traurig")) {
        eyes(0.12);
        p.setPen(line);
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(-0.36, 0.26, 0.72, 0.5), 25 * 16, 130 * 16);
    } else {   // lächeln
        eyes(0.13);
        p.setPen(line);
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(-0.48, -0.35, 0.96, 0.9), 205 * 16, 130 * 16);
    }
}

}  // namespace

QStringList stickerNames() {
    return {"herz", "stern", "pfeil", "kringel", "haken", "kreuz", "blitz", "feuer", "krone", "glitzer", "frage", "ausruf",
            "laecheln", "lachen", "verliebt", "wow", "cool", "traurig", "abo", "glocke", "neu", "blase"};
}

bool drawSticker(QPainter& p, const QString& n) {
    const QColor red(0xff, 0x3b, 0x5c), yellow(0xff, 0xc8, 0x2e), blue(0x4f, 0x8c, 0xff), green(0x2e, 0xc4, 0x71), purple(0x9b, 0x5b, 0xff);
    if (n == QLatin1String("herz")) body(p, heartPath(), red);
    else if (n == QLatin1String("stern")) body(p, starPath(5, 0.42), yellow);
    else if (n == QLatin1String("pfeil"))
        body(p, poly({{-0.9, -0.22}, {0.1, -0.22}, {0.1, -0.65}, {0.92, 0}, {0.1, 0.65}, {0.1, 0.22}, {-0.9, 0.22}}), red);
    else if (n == QLatin1String("kringel")) {   // von Hand gezogener Kreis zum Markieren
        QPainterPath c;
        for (int i = 0; i <= 80; ++i) {
            const double a = -2.0 + i / 80.0 * 7.0, r = 0.74 + 0.05 * std::sin(a * 1.7) + i * 0.0014;
            const QPointF q(r * 1.1 * std::cos(a), r * 0.86 * std::sin(a));
            i ? c.lineTo(q) : c.moveTo(q);
        }
        p.strokePath(c, QPen(Qt::white, 0.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.strokePath(c, QPen(red, 0.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    } else if (n == QLatin1String("haken")) body(p, poly({{-0.85, 0.05}, {-0.55, -0.25}, {-0.22, 0.12}, {0.58, -0.72}, {0.88, -0.42}, {-0.22, 0.74}}), green);
    else if (n == QLatin1String("kreuz")) {
        QPainterPath a;
        a.addRoundedRect(QRectF(-0.9, -0.2, 1.8, 0.4), 0.08, 0.08);
        QTransform r1, r2;
        r1.rotate(45);
        r2.rotate(-45);
        body(p, r1.map(a).united(r2.map(a)), red);
    } else if (n == QLatin1String("blitz")) body(p, poly({{0.2, -0.95}, {-0.6, 0.12}, {-0.06, 0.12}, {-0.25, 0.95}, {0.6, -0.22}, {0.07, -0.22}}), yellow);
    else if (n == QLatin1String("feuer")) {
        QPainterPath f(QPointF(0.02, -0.95));
        f.cubicTo(0.1, -0.45, 0.78, -0.2, 0.7, 0.35);
        f.cubicTo(0.62, 0.85, 0.2, 0.93, 0, 0.93);
        f.cubicTo(-0.45, 0.93, -0.72, 0.6, -0.68, 0.22);
        f.cubicTo(-0.65, -0.08, -0.45, -0.2, -0.4, -0.45);
        f.cubicTo(-0.2, -0.3, -0.15, -0.15, -0.14, 0.0);
        f.cubicTo(0.1, -0.3, 0.08, -0.6, 0.02, -0.95);
        body(p, f, QColor(0xff, 0x6a, 0x1f));
        QPainterPath in(QPointF(0.05, 0.1));
        in.cubicTo(0.4, 0.35, 0.42, 0.85, 0, 0.88);
        in.cubicTo(-0.4, 0.85, -0.32, 0.45, 0.05, 0.1);
        p.fillPath(in, yellow);
    } else if (n == QLatin1String("krone")) {
        body(p, poly({{-0.85, 0.6}, {-0.92, -0.45}, {-0.42, 0.02}, {0, -0.75}, {0.42, 0.02}, {0.92, -0.45}, {0.85, 0.6}}), yellow);
        p.setPen(Qt::NoPen);
        p.setBrush(red);
        for (double x : {-0.45, 0.0, 0.45}) p.drawEllipse(QPointF(x, 0.36), 0.1, 0.1);
    } else if (n == QLatin1String("glitzer")) {
        const QPainterPath s = starPath(4, 0.26);
        for (const auto& [x, y, k] : {std::tuple{-0.18, 0.12, 0.75}, std::tuple{0.62, -0.58, 0.38}, std::tuple{0.6, 0.62, 0.28}}) {
            QTransform t;
            t.translate(x, y);
            t.scale(k, k);
            body(p, t.map(s), yellow);
        }
    } else if (n == QLatin1String("frage")) body(p, textPath(QStringLiteral("?"), 1.7, 1.7), purple);
    else if (n == QLatin1String("ausruf")) body(p, textPath(QStringLiteral("!"), 1.7, 1.7), red);
    else if (n == QLatin1String("abo")) {
        QPainterPath b;
        b.addRoundedRect(QRectF(-0.92, -0.3, 1.84, 0.6), 0.14, 0.14);
        body(p, b, QColor(0xe6, 0x21, 0x2d));
        p.fillPath(textPath(QStringLiteral("ABONNIEREN"), 0.26, 1.5), Qt::white);
    } else if (n == QLatin1String("glocke")) {
        QPainterPath g(QPointF(-0.75, 0.5));
        g.cubicTo(-0.45, 0.25, -0.62, -0.75, 0, -0.8);
        g.cubicTo(0.62, -0.75, 0.45, 0.25, 0.75, 0.5);
        g.closeSubpath();
        QPainterPath c;
        c.addEllipse(QPointF(0, 0.62), 0.2, 0.2);
        c.addEllipse(QPointF(0, -0.82), 0.1, 0.1);
        body(p, g.united(c), yellow);
    } else if (n == QLatin1String("neu")) {
        body(p, starPath(12, 0.76), red);
        p.save();
        p.rotate(-12);
        p.fillPath(textPath(QStringLiteral("NEU!"), 0.45, 1.15), Qt::white);
        p.restore();
    } else if (n == QLatin1String("blase")) {
        QPainterPath b;
        b.addRoundedRect(QRectF(-0.92, -0.72, 1.84, 1.16), 0.35, 0.35);
        QPainterPath tail = poly({{-0.5, 0.35}, {-0.62, 0.9}, {-0.05, 0.38}});
        body(p, b.united(tail), blue);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        for (double x : {-0.42, 0.0, 0.42}) p.drawEllipse(QPointF(x, -0.14), 0.12, 0.12);
    } else if (stickerNames().contains(n)) face(p, n);
    else return false;
    return true;
}
