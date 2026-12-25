// Twitch-Chat mitlesen (anonym, ohne Anmeldung) über IRC mit TLS
#pragma once

#include <QObject>
#include <QSslSocket>
#include <QTimer>
#include <vector>

#include "LiveScene.h"

class LiveChat : public QObject {
    Q_OBJECT
public:
    explicit LiveChat(QObject* parent = nullptr);
    void join(const QString& channel);   // leer = trennen
    bool connected() const { return m_joined; }
    const std::vector<LiveChatLine>& lines() const { return m_lines; }
    static bool parse(const QString& irc, LiveChatLine* out);   // PRIVMSG-Zeile
    static QString cleanChannel(const QString& nameOrUrl);
    void receive(const QByteArray& data);   // auch für Tests

signals:
    void changed();

private:
    void connectNow();
    QSslSocket m_socket;
    QTimer m_retry;
    QByteArray m_buffer;
    QString m_channel;
    bool m_joined = false;
    std::vector<LiveChatLine> m_lines;
};
