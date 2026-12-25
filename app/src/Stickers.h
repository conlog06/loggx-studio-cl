#pragma once
#include <QStringList>
class QPainter;
QStringList stickerNames();
bool drawSticker(QPainter& p, const QString& name);
