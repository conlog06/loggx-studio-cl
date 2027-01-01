// Brücke zu anderen eigenen Programmen (YTSPConverter): nimmt Dateien an, auch
// wenn LXStudio schon läuft, und schickt Links zum Laden zurück.
//   "LoggX Studio" --send dj|deck1|deck2|media [--playlist NAME] DATEI …
// Ein zweiter Start mit --send reicht die Dateien über einen lokalen Kanal (nur
// für denselben Benutzer) an das laufende Fenster weiter und beendet sich.
// Für QML als „bridge“ verfügbar.
#pragma once

#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QStringList>

class AppController;
class DjController;

class Bridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool converterInstalled READ converterInstalled NOTIFY changed)

public:
    Bridge(AppController* app, DjController* dj, QObject* parent = nullptr);

    // „--send …“ aus der Kommandozeile lesen (leer, wenn nicht vorhanden oder ungültig)
    static QJsonObject parseArguments(const QStringList& args);
    // An ein laufendes LXStudio übergeben; false, wenn keins läuft
    static bool forward(const QJsonObject& message, const QString& name = serverName());
    static QString serverName();

    bool listen(const QString& name = serverName());
    // Dateien einsortieren; false bei ungültigem Ziel oder ohne lesbare Datei
    bool handle(const QJsonObject& message);

    bool converterInstalled() const;
    // ytsp-Adresse für YTSPConverter; leer, wenn der Link nicht passt
    Q_INVOKABLE QString downloadUrl(const QString& link, const QString& target, const QString& playlist = {}) const;
    Q_INVOKABLE bool requestDownload(const QString& link, const QString& target, const QString& playlist = {});

signals:
    void changed();
    void received(const QString& target);   // dj, deck1, deck2, media

private:
    AppController* m_app;
    DjController* m_dj;
    QLocalServer m_server;
};
