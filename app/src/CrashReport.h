// Absturzberichte: Beim Absturz wird nur eine kleine Textdatei auf dem Rechner
// geschrieben. Beim nächsten Start wird gefragt; gesendet wird nichts von allein.
#pragma once

#include <QObject>
#include <QString>

class CrashReport : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(QString text READ text NOTIFY changed)
public:
    explicit CrashReport(QObject* parent = nullptr);
    // Handler anmelden (einmal, früh im Programm). folder leer = Datenordner der App
    static void install(const QString& folder = {});
    // Persönliches entfernen: Benutzerordner, Benutzername, Schlüssel in Adressen
    static QString scrub(QString text);
    static QString folder();
    // Adresse für ein neues GitHub-Issue (gekürzt, damit der Browser sie annimmt)
    static QUrl issueUrl(const QString& text, const QString& note);

    bool pending() const { return !m_text.isEmpty(); }
    QString text() const { return m_text; }
    Q_INVOKABLE void openIssue(const QString& note);
    Q_INVOKABLE void copy(const QString& note);
    Q_INVOKABLE void discard();

signals:
    void changed();

private:
    QString m_text;
};
