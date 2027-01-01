#include "Bridge.h"

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>

#include "AppController.h"
#include "DjController.h"

namespace {
constexpr qint64 kMaxMessage = 4 * 1024 * 1024;

bool validTarget(const QString& t) {
    static const QStringList targets = {QStringLiteral("dj"), QStringLiteral("deck1"), QStringLiteral("deck2"), QStringLiteral("media")};
    return targets.contains(t);
}
}  // namespace

Bridge::Bridge(AppController* app, DjController* dj, QObject* parent) : QObject(parent), m_app(app), m_dj(dj) {
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* s = m_server.nextPendingConnection()) {
            connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
            auto read = [this, s] {
                if (s->bytesAvailable() > kMaxMessage) {
                    s->abort();
                    return;
                }
                if (!s->canReadLine()) return;
                const bool ok = handle(QJsonDocument::fromJson(s->readLine()).object());
                s->write(ok ? "ok\n" : "fehler\n");
                s->flush();
                s->disconnectFromServer();
            };
            connect(s, &QLocalSocket::readyRead, this, read);
            read();   // die Nachricht kann schon da sein
        }
    });
}

QString Bridge::serverName() {
    // Je Benutzer ein eigener Name (mehrere angemeldete Benutzer stören sich nicht)
    const QByteArray id = QCryptographicHash::hash(QDir::homePath().toUtf8(), QCryptographicHash::Sha1).toHex().left(12);
    return QStringLiteral("lxstudio-bridge-") + QString::fromLatin1(id);
}

QJsonObject Bridge::parseArguments(const QStringList& args) {
    const int at = static_cast<int>(args.indexOf(QStringLiteral("--send")));
    if (at < 0 || at + 1 >= args.size() || !validTarget(args[at + 1])) return {};
    QJsonObject m{{QStringLiteral("target"), args[at + 1]}};
    QJsonArray files;
    for (int i = at + 2; i < args.size(); ++i) {
        if (args[i] == QLatin1String("--playlist") && i + 1 < args.size())
            m[QStringLiteral("playlist")] = args[++i];
        else
            files << QFileInfo(args[i]).absoluteFilePath();
    }
    m[QStringLiteral("files")] = files;
    return m;
}

bool Bridge::forward(const QJsonObject& message, const QString& name) {
    QLocalSocket s;
    s.connectToServer(name);
    if (!s.waitForConnected(1500)) return false;
    s.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    if (!s.waitForBytesWritten(3000)) return false;
    // Angenommen ist die Nachricht jetzt; auf die Antwort nur kurz warten (Import läuft evtl. noch)
    s.waitForReadyRead(5000);
    return true;
}

bool Bridge::listen(const QString& name) {
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    {   // Läuft schon ein LXStudio, behält dieses den Kanal
        QLocalSocket probe;
        probe.connectToServer(name);
        if (probe.waitForConnected(200)) return false;
    }
    QLocalServer::removeServer(name);   // Rest nach einem Absturz (Linux/macOS)
    return m_server.listen(name);
}

bool Bridge::handle(const QJsonObject& message) {
    const QString target = message.value(QStringLiteral("target")).toString();
    if (!validTarget(target)) return false;
    QStringList files;
    QList<QUrl> urls;
    for (const QJsonValue& v : message.value(QStringLiteral("files")).toArray()) {
        const QFileInfo f(v.toString());
        if (!f.isAbsolute() || !f.isFile()) continue;
        files << f.absoluteFilePath();
        urls << QUrl::fromLocalFile(f.absoluteFilePath());
    }
    if (files.isEmpty()) return false;
    if (target == QLatin1String("media")) {
        m_app->importMedia(urls);
    } else {
        m_dj->importFiles(urls);
        const QString list = message.value(QStringLiteral("playlist")).toString().simplified().left(120);
        if (!list.isEmpty()) {
            const QVariantList all = m_dj->playlists();
            int index = -1;
            for (int i = 0; i < all.size() && index < 0; ++i)
                if (all[i].toMap().value(QStringLiteral("name")).toString() == list) index = i;
            if (index < 0) index = m_dj->createPlaylist(list);
            m_dj->addToPlaylist(index, files);
        }
        if (target != QLatin1String("dj")) m_dj->loadTrack(target == QLatin1String("deck1") ? 0 : 1, files.first());
    }
    emit received(target);
    return true;
}

bool Bridge::converterInstalled() const {
#ifdef Q_OS_WIN
    const QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\ytsp\\shell\\open\\command"), QSettings::NativeFormat);
    return !reg.value(QStringLiteral(".")).toString().isEmpty();
#else
    return false;
#endif
}

QString Bridge::downloadUrl(const QString& link, const QString& target, const QString& playlist) const {
    const QUrl url(link.trimmed(), QUrl::StrictMode);
    const QString host = url.host().toLower();
    const auto site = [&host](const char* name) {
        const QString n = QString::fromLatin1(name);
        return host == n || host.endsWith(QLatin1Char('.') + n);
    };
    if (!url.isValid() || url.scheme() != QLatin1String("https") || !validTarget(target)) return {};
    if (!site("youtube.com") && !site("youtu.be") && !site("spotify.com") && !site("soundcloud.com")) return {};
    QString out = QStringLiteral("ytsp://add?url=") + QString::fromLatin1(QUrl::toPercentEncoding(url.toString(QUrl::FullyEncoded))) + QStringLiteral("&for=") + target;
    if (!playlist.trimmed().isEmpty()) out += QStringLiteral("&list=") + QString::fromLatin1(QUrl::toPercentEncoding(playlist.trimmed()));
    return out;
}

bool Bridge::requestDownload(const QString& link, const QString& target, const QString& playlist) {
    const QString url = downloadUrl(link, target, playlist);
    return !url.isEmpty() && QDesktopServices::openUrl(QUrl(url, QUrl::StrictMode));
}
