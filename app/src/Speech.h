// Text vorlesen mit den Stimmen des Betriebssystems (offline, ohne Konto):
// Windows-Sprachausgabe, macOS „say“, Linux espeak-ng (falls installiert).
#pragma once
#include <vector>

#include <QString>

struct SpeechVoice {
    QString id, name, language;   // Sprache wie „de-DE“
};
std::vector<SpeechVoice> speechVoices();
// Schreibt eine WAV-Datei. rate 1.0 = normal (0,5–2). In einem Arbeits-Thread aufrufen.
bool speakToFile(const QString& text, const QString& voiceId, double rate, const QString& wavPath, QString* error);
