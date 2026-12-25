// Zeigt das Live-Bild (Programm oder Vorschau); skaliert wird auf der Grafikkarte
#pragma once

#include <QPointer>
#include <QQuickItem>

#include "LiveStudio.h"

class LivePreviewItem : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(LiveStudio* studio READ studio WRITE setStudio NOTIFY studioChanged)
    Q_PROPERTY(bool preview MEMBER m_preview)
public:
    explicit LivePreviewItem(QQuickItem* parent = nullptr);
    LiveStudio* studio() const { return m_studio; }
    void setStudio(LiveStudio* s);

signals:
    void studioChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;

private:
    QPointer<LiveStudio> m_studio;
    bool m_preview = false;
};
