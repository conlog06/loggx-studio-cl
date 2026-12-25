// Live-Modus (wie OBS): Szenen mit Quellen, Mischpult, Streaming an mehrere
// Plattformen zugleich, Aufnahme und Sofort-Replay. In QML als „live“.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <map>
#include <memory>

#include "LiveChat.h"
#include "LiveEngine.h"

class DjController;

class LiveStudio : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList scenes READ scenes NOTIFY scenesChanged)
    Q_PROPERTY(QString currentScene READ currentScene WRITE setCurrentScene NOTIFY scenesChanged)   // wird bearbeitet
    Q_PROPERTY(QString programScene READ programScene NOTIFY scenesChanged)                         // geht raus
    Q_PROPERTY(QVariantList sources READ sources NOTIFY sourcesChanged)                             // oben → unten
    Q_PROPERTY(QString selected READ selected WRITE setSelected NOTIFY sourcesChanged)
    Q_PROPERTY(QVariantMap source READ source NOTIFY sourcesChanged)
    Q_PROPERTY(bool studioMode READ studioMode WRITE setStudioMode NOTIFY settingsChanged)
    Q_PROPERTY(QVariantMap settings READ settings NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList targets READ targets NOTIFY targetsChanged)
    Q_PROPERTY(QVariantList audio READ audio NOTIFY audioChanged)
    Q_PROPERTY(QVariantList levels READ levels NOTIFY tick)
    Q_PROPERTY(QVariantMap stats READ stats NOTIFY tick)
    Q_PROPERTY(QVariantList chat READ chat NOTIFY chatChanged)
    Q_PROPERTY(bool chatConnected READ chatConnected NOTIFY chatChanged)
    Q_PROPERTY(bool streaming READ streaming NOTIFY outputChanged)
    Q_PROPERTY(bool recording READ recording NOTIFY outputChanged)
    Q_PROPERTY(bool replay READ replay NOTIFY outputChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY outputChanged)        // Ausgabe wird gerade beendet
    Q_PROPERTY(QUrl lastFile READ lastFile NOTIFY outputChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)   // Seite sichtbar
public:
    explicit LiveStudio(DjController* dj = nullptr, QObject* parent = nullptr, const QString& configFile = {});
    ~LiveStudio() override;

    // ---- Szenen
    QVariantList scenes() const;
    QString currentScene() const { return m_current; }
    void setCurrentScene(const QString& id);
    QString programScene() const { return m_program; }
    Q_INVOKABLE void selectScene(int index);              // Tasten 1–9
    Q_INVOKABLE void takeToProgram();                     // Studio-Modus: Vorschau auf Sendung
    Q_INVOKABLE QString addScene(const QString& name = {});
    Q_INVOKABLE void renameScene(const QString& id, const QString& name);
    Q_INVOKABLE void duplicateScene(const QString& id);
    Q_INVOKABLE void removeScene(const QString& id);
    Q_INVOKABLE void moveScene(const QString& id, int by);

    // ---- Quellen der bearbeiteten Szene
    QVariantList sources() const;
    QString selected() const { return m_selected; }
    void setSelected(const QString& id);
    QVariantMap source() const;
    Q_INVOKABLE QString addSource(const QVariantMap& source);
    Q_INVOKABLE void changeSource(const QString& id, const QVariantMap& values);
    Q_INVOKABLE void removeSource(const QString& id);
    Q_INVOKABLE void moveSource(const QString& id, int by);   // +1 = weiter nach vorn
    Q_INVOKABLE void placeSource(const QString& id, int where);   // 0 Vollbild, 1–4 Ecken (LO RO LU RU), 5 Mitte
    Q_INVOKABLE QString sourceAt(double x, double y) const;
    Q_INVOKABLE int addFiles(const QList<QUrl>& urls);
    Q_INVOKABLE QVariantList devices(const QString& type) const;   // {id, name} für screen, window, camera
    Q_INVOKABLE void setupGaming(int screen, int camera);          // fertige Szenen anlegen

    bool studioMode() const { return m_studio; }
    void setStudioMode(bool on);
    QVariantMap settings() const { return m_settings; }
    Q_INVOKABLE void changeSettings(const QVariantMap& values);    // Größe/Bildrate nur, wenn nichts läuft

    // ---- Mischpult
    QVariantList audio() const;
    QVariantList levels() const { return m_levels; }
    Q_INVOKABLE void setAudio(int channel, const QVariantMap& values);
    Q_INVOKABLE QVariantList audioInputs() const;
    Q_INVOKABLE bool desktopAudioBuiltIn() const { return DesktopAudio::available(); }

    // ---- Ausgabe
    QVariantList targets() const;
    Q_INVOKABLE QVariantList platforms() const;
    Q_INVOKABLE void setTarget(int index, const QVariantMap& values);   // index −1 = neu
    Q_INVOKABLE void removeTarget(int index);
    Q_INVOKABLE bool startStreaming();
    Q_INVOKABLE void stopStreaming();
    Q_INVOKABLE bool startRecording();
    Q_INVOKABLE void stopRecording();
    Q_INVOKABLE void setReplay(bool on);
    Q_INVOKABLE QString saveReplay();
    bool streaming() const { return m_streaming; }
    bool recording() const { return m_recordId > 0; }
    bool replay() const { return m_replay; }
    bool busy() const { return m_closing > 0; }
    QUrl lastFile() const { return m_lastFile; }
    QVariantMap stats() const { return m_stats; }

    Q_INVOKABLE void joinChat(const QString& channel);
    QVariantList chat() const;
    bool chatConnected() const { return m_chat.connected(); }

    QString status() const { return m_status; }
    bool active() const { return m_active; }
    void setActive(bool on);
    QImage image(bool preview) const { return m_engine.image(preview); }
    LiveMixer& mixer() { return m_mixer; }
    void hotkey(int id);   // 1–9 Szene, 10 Mikrofon, 11 Replay, 12 Aufnahme

    // Für Tests: Bild statt eines Geräts
    std::shared_ptr<LiveFrameSlot> testInput(const QString& key);

signals:
    void scenesChanged();
    void sourcesChanged();
    void settingsChanged();
    void targetsChanged();
    void audioChanged();
    void chatChanged();
    void outputChanged();
    void statusChanged();
    void activeChanged();
    void tick();
    void frameReady();

private:
    struct Capture;
    struct Hotkeys;
    struct Target {
        QString platform, name, server, key, error;
        bool enabled = true, remember = false;
        int outputId = 0;
    };
    LiveScene* scene(const QString& id);
    const LiveScene* scene(const QString& id) const;
    LiveSource* sourceIn(const QString& id);
    QString freshId();
    void pushState();          // alles an den Live-Thread
    void changed(bool sceneList);
    void syncInputs();         // Aufnahmegeräte passend zu den Quellen
    void syncAudio();
    void openInput(const QString& key, const std::shared_ptr<Capture>& c);
    bool ensureEncoder();
    void releaseEncoder();
    void setStatus(const QString& s);
    void load();
    void save() const;
    void onTick();
    bool running() const { return m_active || m_encoder; }
    QString folder() const;

    QPointer<DjController> m_dj;
    QString m_configFile;
    std::vector<LiveScene> m_scenes;
    QString m_current, m_program, m_selected;
    bool m_studio = false, m_active = false, m_streaming = false, m_replay = false;
    QVariantMap m_settings, m_stats;
    QVariantList m_levels;
    std::vector<Target> m_targets;
    LiveMixer m_mixer;
    LiveEngine m_engine;
    LiveChat m_chat;
    std::shared_ptr<loggx::LiveEncoder> m_encoder;
    int m_recordId = 0, m_closing = 0, m_next = 1;
    QString m_recordPath, m_status;
    QUrl m_lastFile;
    double m_liveSince = -1, m_recordSince = -1;
    std::map<QString, std::shared_ptr<Capture>> m_captures;
    std::unique_ptr<LiveAudioInput> m_micInput, m_deskInput;
    std::unique_ptr<DesktopAudio> m_desktop;
    QString m_micDevice, m_deskDevice, m_micOpen, m_deskOpen;
    bool m_djTap = false;
    QTimer m_tick;
    mutable QTimer m_saveTimer;
    QList<QPointer<QThread>> m_threads;   // laufende Abschlüsse
    std::unique_ptr<Hotkeys> m_hotkeys;
};
