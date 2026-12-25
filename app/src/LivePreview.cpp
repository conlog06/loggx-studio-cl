#include "LivePreview.h"

#include <QQuickWindow>
#include <QSGSimpleTextureNode>

LivePreviewItem::LivePreviewItem(QQuickItem* parent) : QQuickItem(parent) { setFlag(ItemHasContents); }

void LivePreviewItem::setStudio(LiveStudio* s) {
    if (m_studio == s) return;
    if (m_studio) disconnect(m_studio, nullptr, this, nullptr);
    m_studio = s;
    if (s) connect(s, &LiveStudio::frameReady, this, [this] {
        if (isVisible()) update();
    });
    emit studioChanged();
}

QSGNode* LivePreviewItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* node = static_cast<QSGSimpleTextureNode*>(old);
    const QImage img = m_studio ? m_studio->image(m_preview) : QImage();
    if (img.isNull() || !window()) {
        delete node;
        return nullptr;
    }
    if (!node) {
        node = new QSGSimpleTextureNode;
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Linear);
    }
    node->setTexture(window()->createTextureFromImage(img, QQuickWindow::TextureIsOpaque));
    node->setRect(boundingRect());
    return node;
}
