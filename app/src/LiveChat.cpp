#include "LiveChat.h"

#include <QRandomGenerator>
#include <QRegularExpression>

LiveChat::LiveChat(QObject* parent) : QObject(parent) {
    m_retry.setSingleShot(true);
    m_retry.setInterval(5000);
    connect(&m_retry, &QTimer::timeout, this, &LiveChat::connectNow);
    connect(&m_socket, &QSslSocket::encrypted, this, [this] {
        m_socket.write("CAP REQ :twitch.tv/tags\r\n");
        m_socket.write("NICK justinfan" + QByteArray::number(QRandomGenerator::global()->bounded(10000, 99999)) + "\r\n");
        m_socket.write("JOIN #" + m_channel.toUtf8() + "\r\n");
    });
    connect(&m_socket, &QSslSocket::readyRead, this, [this] { receive(m_socket.readAll()); });
    const auto lost = [this] {
        if (m_joined) {
            m_joined = false;
            emit changed();
        }
        if (!m_channel.isEmpty()) m_retry.start();
    };
    connect(&m_socket, &QSslSocket::disconnected, this, lost);
    connect(&m_socket, &QSslSocket::errorOccurred, this, lost);
}

QString LiveChat::cleanChannel(const QString& in) {
    QString c = in.trimmed().toLower();
    c = c.section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty);
    c.remove(QRegularExpression(QStringLiteral("[^a-z0-9_]")));   // nichts, was die IRC-Zeile verlassen kann
    return c.left(25);
}

void LiveChat::join(const QString& channel) {
    const QString c = cleanChannel(channel);
    if (c == m_channel) return;
    m_channel.clear();
    m_socket.abort();
    m_retry.stop();
    m_channel = c;
    m_lines.clear();
    m_joined = false;
    if (!c.isEmpty()) connectNow();
    emit changed();
}

void LiveChat::connectNow() {
    if (m_channel.isEmpty()) return;
    m_buffer.clear();
    m_socket.abort();
    m_retry.stop();
    m_socket.connectToHostEncrypted(QStringLiteral("irc.chat.twitch.tv"), 6697);
}

void LiveChat::receive(const QByteArray& data) {
    m_buffer += data;
    if (m_buffer.size() > 1 << 20) m_buffer.clear();
    bool news = false;
    for (qsizetype i; (i = m_buffer.indexOf('\n')) >= 0;) {
        const QString line = QString::fromUtf8(m_buffer.left(i)).trimmed();
        m_buffer.remove(0, i + 1);
        LiveChatLine msg;
        if (line.startsWith(QLatin1String("PING"))) {
            m_socket.write("PONG" + line.mid(4).toUtf8() + "\r\n");
        } else if (parse(line, &msg)) {
            m_lines.push_back(msg);
            if (m_lines.size() > 60) m_lines.erase(m_lines.begin());
            news = true;
        } else if (line.contains(QLatin1String(" JOIN #"))) {
            m_joined = news = true;
        } else if (line.contains(QLatin1String(" RECONNECT"))) {
            m_socket.disconnectFromHost();
        }
    }
    if (news) emit changed();
}

bool LiveChat::parse(const QString& line, LiveChatLine* out) {
    static const QRegularExpression re(QStringLiteral("^(?:@(\\S+) )?:([^!\\s]+)!\\S+ PRIVMSG #\\S+ :(.*)$"));
    const auto m = re.match(line);
    if (!m.hasMatch()) return false;
    out->name = m.captured(2);
    out->text = m.captured(3);
    if (out->text.startsWith(QStringLiteral("\001ACTION "))) out->text = out->text.mid(8).remove(QChar(1));   // /me
    out->text = out->text.simplified().left(400);
    const QStringList tags = m.captured(1).split(QLatin1Char(';'));
    for (const QString& t : tags) {
        const QString v = t.section(QLatin1Char('='), 1);
        if (t.startsWith(QLatin1String("display-name=")) && !v.isEmpty()) out->name = v;
        if (t.startsWith(QLatin1String("color=")) && !v.isEmpty()) out->color = QColor(v);
    }
    if (!out->color.isValid()) out->color = QColor::fromHsv(static_cast<int>(qHash(out->name, 7) % 360), 150, 255);
    return true;
}
