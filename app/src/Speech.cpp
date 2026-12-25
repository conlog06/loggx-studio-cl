#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.SpeechSynthesis.h>
#include <winrt/Windows.Storage.Streams.h>
#endif

#include "Speech.h"

#include <algorithm>

#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>

#ifdef _WIN32
namespace {
QString qs(const winrt::hstring& h) { return QString::fromWCharArray(h.c_str(), static_cast<int>(h.size())); }
}  // namespace

std::vector<SpeechVoice> speechVoices() {
    std::vector<SpeechVoice> out;
    try {
        using winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer;
        for (const auto& v : SpeechSynthesizer::AllVoices()) out.push_back({qs(v.Id()), qs(v.DisplayName()), qs(v.Language())});
    } catch (...) {
    }
    return out;
}

bool speakToFile(const QString& text, const QString& voiceId, double rate, const QString& wavPath, QString* error) {
    try {
        using namespace winrt::Windows::Media::SpeechSynthesis;
        winrt::init_apartment();   // Arbeits-Thread
        SpeechSynthesizer synth;
        for (const auto& v : SpeechSynthesizer::AllVoices())
            if (qs(v.Id()) == voiceId) synth.Voice(v);
        synth.Options().SpeakingRate(std::clamp(rate, 0.5, 2.0));
        const auto stream = synth.SynthesizeTextToStreamAsync(winrt::hstring(text.toStdWString())).get();
        const auto size = static_cast<std::uint32_t>(stream.Size());
        winrt::Windows::Storage::Streams::DataReader reader(stream.GetInputStreamAt(0));
        reader.LoadAsync(size).get();
        std::vector<std::uint8_t> bytes(size);
        reader.ReadBytes(bytes);
        QFile f(wavPath);
        if (size < 100 || !f.open(QIODevice::WriteOnly) || f.write(reinterpret_cast<const char*>(bytes.data()), size) != static_cast<qint64>(size)) {
            if (error) *error = QStringLiteral("Datei kann nicht geschrieben werden");
            return false;
        }
        return true;
    } catch (const winrt::hresult_error& e) {
        if (error) *error = qs(e.message());
    } catch (...) {
        if (error) *error = QStringLiteral("Windows-Sprachausgabe nicht verfügbar");
    }
    return false;
}

#else

namespace {
#ifdef __APPLE__
QString program() { return QStringLiteral("/usr/bin/say"); }
#else
QString program() {
    const QString p = QStandardPaths::findExecutable(QStringLiteral("espeak-ng"));
    return p.isEmpty() ? QStandardPaths::findExecutable(QStringLiteral("espeak")) : p;
}
#endif
}  // namespace

std::vector<SpeechVoice> speechVoices() {
    std::vector<SpeechVoice> out;
    if (program().isEmpty()) return out;
    QProcess p;
#ifdef __APPLE__
    p.start(program(), {QStringLiteral("-v"), QStringLiteral("?")});
    static const QRegularExpression line(QStringLiteral("^(.+?)\\s+([a-z]{2,3})[_-]([A-Za-z0-9]+)\\s+#"));
#else
    p.start(program(), {QStringLiteral("--voices")});
    static const QRegularExpression line(QStringLiteral("^\\s*\\d+\\s+(\\S+)\\s+\\S+\\s+(\\S+)"));
#endif
    if (!p.waitForFinished(8000)) return out;
    const QStringList lines = QString::fromUtf8(p.readAllStandardOutput()).split(QLatin1Char('\n'));
    for (const QString& l : lines) {
        const auto m = line.match(l);
        if (!m.hasMatch()) continue;
#ifdef __APPLE__
        out.push_back({m.captured(1), m.captured(1), m.captured(2) + QLatin1Char('-') + m.captured(3)});
#else
        out.push_back({m.captured(1), QString(m.captured(2)).replace(QLatin1Char('_'), QLatin1Char(' ')), m.captured(1)});
#endif
    }
    return out;
}

bool speakToFile(const QString& text, const QString& voiceId, double rate, const QString& wavPath, QString* error) {
    if (program().isEmpty()) {
        if (error) *error = QStringLiteral("Keine Sprachausgabe gefunden (Linux: Paket espeak-ng installieren)");
        return false;
    }
    // Text über eine Datei übergeben: So kann er nie als Option verstanden werden
    QTemporaryFile file;
    if (!file.open()) return false;
    file.write(text.toUtf8());
    file.close();
    rate = std::clamp(rate, 0.5, 2.0);
    QStringList args;
    if (!voiceId.isEmpty()) args << QStringLiteral("-v") << voiceId;
#ifdef __APPLE__
    args << QStringLiteral("-r") << QString::number(static_cast<int>(180 * rate)) << QStringLiteral("-o") << wavPath
         << QStringLiteral("--file-format=WAVE") << QStringLiteral("--data-format=LEI16@22050") << QStringLiteral("-f") << file.fileName();
#else
    args << QStringLiteral("-s") << QString::number(static_cast<int>(160 * rate)) << QStringLiteral("-w") << wavPath << QStringLiteral("-f") << file.fileName();
#endif
    QProcess p;
    p.start(program(), args);
    if (!p.waitForFinished(10 * 60 * 1000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0 || !QFile::exists(wavPath)) {
        if (error) *error = QString::fromUtf8(p.readAllStandardError()).trimmed();
        if (error && error->isEmpty()) *error = QStringLiteral("Sprachausgabe fehlgeschlagen");
        p.kill();
        p.waitForFinished(1000);
        return false;
    }
    return true;
}
#endif
