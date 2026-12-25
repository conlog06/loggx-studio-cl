// Szenen und Quellen des Live-Modus und das Zusammensetzen des Bildes
#pragma once

#include <QColor>
#include <QImage>
#include <QMutex>
#include <QPainter>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVideoFrame>
#include <map>
#include <memory>
#include <vector>

struct LiveSource {
    QString id, type, name;   // type: screen window camera image video text color chat
    QString device;           // Bildschirm-Name, Fenstertitel, Kamera-ID
    QString path;             // Bild oder Video
    QString text;             // Text, bei chat ungenutzt
    QRectF rect{0, 0, 1, 1};  // Lage im Bild (0..1)
    bool visible = true, locked = false, mirror = false, loop = true;
    int fit = 0;              // 0 einpassen, 1 füllen, 2 strecken
    double opacity = 1, round = 0;                       // round 1 = Kreis/Ellipse
    double cropL = 0, cropT = 0, cropR = 0, cropB = 0;   // Anteile der Quelle
    bool chroma = false;      // Greenscreen
    QColor key{0, 200, 60};
    double chromaRange = 0.35;
    QColor color{255, 255, 255}, background{0, 0, 0, 0};
    double fontSize = 0.06;   // Anteil der Bildhöhe
    int align = 0;            // 0 links, 1 Mitte, 2 rechts
    QVariantMap toMap() const;
    static LiveSource fromMap(const QVariantMap& m);
    QString inputKey() const; // gemeinsame Aufnahme für gleiche Geräte, sonst leer
};

struct LiveScene {
    QString id, name;
    std::vector<LiveSource> sources;   // unten → oben
};

// Letztes Bild eines Geräts; Aufnahme schreibt, Live-Thread liest
struct LiveFrameSlot {
    QMutex mutex;
    QVideoFrame frame;
    QImage image;
    quint64 serial = 0;
    QString error;
    void push(const QVideoFrame& f);
    void push(const QImage& i);
};
using LiveSlots = std::map<QString, std::shared_ptr<LiveFrameSlot>>;

struct LiveChatLine {
    QString name, text;
    QColor color;
};

struct LiveContext {
    double seconds = 0;       // seit Beginn des Streams (für {live})
    double clock = 0;         // laufende Zeit für Videos
    QString song;             // DJ: aktueller Titel
    std::vector<LiveChatLine> chat;
};

// Grün (oder eine andere Farbe) durchsichtig machen, Farbstich am Rand mindern
void liveChromaKey(QImage& argb, const QColor& key, double range);
QString liveExpandText(const QString& text, const LiveContext& ctx);

class LiveComposer {
public:
    LiveComposer();
    ~LiveComposer();
    void draw(QPainter& p, const LiveScene& scene, QSize size, const LiveContext& ctx, const LiveSlots& slotMap);
    // Ton der sichtbaren Videos für diesen Takt dazumischen (48 kHz Stereo)
    void addAudio(const LiveScene& scene, float* stereo, std::size_t frames);
    void prune(const std::vector<const LiveScene*>& scenes);   // nicht mehr Gebrauchtes freigeben

private:
    struct Video;
    struct Cached {
        QImage image;
        quint64 serial = 0;
        QString key;
    };
    QImage sourceImage(const LiveSource& s, QSize size, const LiveContext& ctx, const LiveSlots& slotMap);
    std::map<QString, Cached> m_frames, m_keyed;
    std::map<QString, std::unique_ptr<Video>> m_videos;
};
