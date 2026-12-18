#include "DjVideo.h"

#include <QPainter>

#include "DjController.h"

DjVideoItem::DjVideoItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    m_timer.setInterval(33);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        if (isVisible()) update();
    });
    m_timer.start();
}

void DjVideoItem::setController(DjController* c) {
    m_controller = c;
    emit changed();
    update();
}

void DjVideoItem::paint(QPainter* p) {
    if (!m_controller) return;
    bool has = false;
    const QImage img = m_mix.render(m_controller->mixer(), static_cast<int>(width()), static_cast<int>(height()), &has);
    p->drawImage(QRectF(0, 0, width(), height()), img);
    if (has != m_hasVideo) {
        m_hasVideo = has;
        emit hasVideoChanged();
    }
}
