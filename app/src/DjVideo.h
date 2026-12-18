// Video-DJ: Anzeige des gemischten Bildes (Vorschau im DJ-Modus, Video-Fenster)
#pragma once

#include <QPointer>
#include <QQuickPaintedItem>
#include <QTimer>

#include "DjVideoMix.h"

class DjController;

class DjVideoItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(DjController* controller READ controller WRITE setController NOTIFY changed)
    Q_PROPERTY(bool hasVideo READ hasVideo NOTIFY hasVideoChanged)
public:
    explicit DjVideoItem(QQuickItem* parent = nullptr);
    DjController* controller() const { return m_controller; }
    void setController(DjController* c);
    bool hasVideo() const { return m_hasVideo; }
    void paint(QPainter* p) override;
signals:
    void changed();
    void hasVideoChanged();

private:
    QPointer<DjController> m_controller;
    DjVideoMix m_mix;
    QTimer m_timer;
    bool m_hasVideo = false;
};
