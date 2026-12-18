// AppController: Schneiden per Text (Transkript-Wörter markieren und löschen)
#include <algorithm>

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include "AppController.h"
#include "ModelManager.h"

using namespace loggx;

namespace {
const char* const kTextWhisperIds[] = {"whisper-base", "whisper-small", "whisper-turbo"};
QString qstr(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QString& s) { return s.toStdString(); }
}

bool AppController::transcribeForText(int quality, const QString& language) {
    if (m_task) return false;
    if (!transcribeAvailable()) {
        setStatus(tr("Diese Version wurde ohne Spracherkennung gebaut"));
        return false;
    }
    // Quellen wie beim Pausen-Entfernen: Kameraton zuerst, sonst Tonspuren
    struct Src {
        std::string assetId, path;
        TimeUs from, to;
    };
    std::vector<Src> srcs;
    for (int pass = 0; pass < 2 && srcs.empty(); ++pass)
        for (const Track& tr : m_project.tracks) {
            if (tr.muted || (pass == 0) != (tr.kind == TrackKind::Video)) continue;
            for (const Clip& c : tr.clips) {
                if (c.kind != ClipKind::Media || c.audioOff || !c.bgOf.empty()) continue;
                const MediaAsset* a = m_project.findAsset(c.assetId);
                if (!a || !a->hasAudio) continue;
                const double speed = c.speed > 0 ? c.speed : 1.0;
                srcs.push_back({c.assetId, a->path, c.in, c.in + static_cast<TimeUs>(static_cast<double>(c.duration) * speed)});
            }
        }
    if (srcs.empty()) {
        setStatus(tr("Keine Clips mit Ton im Projekt"));
        return false;
    }
    const QString modelId = QString::fromLatin1(kTextWhisperIds[std::clamp(quality, 0, 2)]);
    const std::string lang = language.isEmpty() ? std::string("auto") : str(language);
    ensureModels({modelId}, [this, srcs, modelId, lang] {
        const std::string modelPath = str(m_models->pathFor(*findStemModel(str(modelId))));
        auto words = std::make_shared<std::vector<TextWord>>();
        auto error = std::make_shared<std::string>();
        runTask(tr("Text wird erkannt …"),
                [srcs, modelPath, lang, words, error](const std::function<void(double)>& progress, const std::atomic<bool>& cancel) {
                    for (std::size_t i = 0; i < srcs.size() && !cancel.load(); ++i) {
                        // Bereich schon erkannt (gleiches Medium, überlappend)? Dann überspringen
                        bool known = false;
                        for (std::size_t k = 0; k < i; ++k)
                            known = known || (srcs[k].assetId == srcs[i].assetId && srcs[k].from <= srcs[i].from && srcs[k].to >= srcs[i].to);
                        if (known) continue;
                        TranscribeOptions o;
                        o.language = lang;
                        o.from = srcs[i].from;
                        o.to = srcs[i].to;
                        // Füllwörter mitschreiben lassen, damit man sie löschen kann
                        o.prompt = "Ähm, also, äh, ich meine, ähm, ja. Um, uh, so, like, um.";
                        const TranscribeResult r = transcribe(srcs[i].path, modelPath, o, [&](double p) {
                            progress((static_cast<double>(i) + p) / static_cast<double>(srcs.size()));
                            return !cancel.load();
                        });
                        if (!r.ok) {
                            if (!r.cancelled) *error = r.error;
                            continue;
                        }
                        for (const TranscriptSegment& seg : r.segments) {
                            bool first = true;
                            for (const TranscriptWord& w : seg.words) {
                                std::string t = w.text;
                                while (!t.empty() && t.front() == ' ') t.erase(t.begin());
                                if (t.empty()) continue;
                                words->push_back({srcs[i].assetId, t, w.start, std::max(w.end, w.start + 10'000), first});
                                first = false;
                            }
                        }
                    }
                },
                [this, words, error] {
                    if (words->empty()) {
                        setStatus(error->empty() ? tr("Keine Sprache erkannt") : qstr(*error));
                        return;
                    }
                    apply([&](Project& p) {
                        p.transcript = *words;
                        return true;
                    });
                    setStatus(tr("%1 Wörter erkannt – Wörter markieren und mit Entf rausschneiden").arg(words->size()));
                    if (m_pendingHighlights[1] > 0) {
                        computeHighlights(m_pendingHighlights[0], m_pendingHighlights[1]);
                        m_pendingHighlights[0] = m_pendingHighlights[1] = 0;
                    }
                });
    }, [this](const QString& e) { setStatus(tr("Sprachmodell nicht verfügbar: %1").arg(e)); });
    return true;
}

QVariantList AppController::textWords() const {
    QVariantList out;
    const auto placed = placeTextWords(m_project, m_project.transcript);
    out.reserve(static_cast<qsizetype>(placed.size()));
    for (std::size_t k = 0; k < placed.size(); ++k) {
        const TextWord& w = m_project.transcript[static_cast<std::size_t>(placed[k].index)];
        // Absatz: neues Segment oder längere Pause davor
        const bool para = k > 0 && (w.paragraph && placed[k].start - placed[k - 1].end > 700'000);
        out << QVariantMap{{QStringLiteral("i"), static_cast<int>(k)},
                           {QStringLiteral("text"), qstr(w.text)},
                           {QStringLiteral("start"), static_cast<double>(placed[k].start) / kSecond},
                           {QStringLiteral("end"), static_cast<double>(placed[k].end) / kSecond},
                           {QStringLiteral("para"), para},
                           {QStringLiteral("filler"), isFillerWord(w.text)}};
    }
    return out;
}

bool AppController::cutTextRanges(const std::vector<TimeRange>& rangesIn, const QString& what) {
    std::vector<TimeRange> ranges;
    for (const TimeRange& r : rangesIn)
        if (r.end > r.start) ranges.push_back(r);
    if (ranges.empty()) return false;
    std::sort(ranges.begin(), ranges.end(), [](const TimeRange& a, const TimeRange& b) { return a.start < b.start; });
    TimeUs total = 0;
    apply([&](Project& p) {
        // von hinten nach vorn, damit frühere Zeiten gültig bleiben
        for (auto it = ranges.rbegin(); it != ranges.rend(); ++it) total += p.rippleDeleteRange(it->start, it->end);
        return total > 0;
    });
    if (total <= 0) return false;
    seekUs(std::min(ranges.front().start, m_project.duration()));
    setStatus(tr("%1 rausgeschnitten (%2 s)").arg(what).arg(static_cast<double>(total) / kSecond, 0, 'f', 1));
    return true;
}

bool AppController::cutTextWords(int first, int last) {
    const auto placed = placeTextWords(m_project, m_project.transcript);
    if (placed.empty() || first < 0 || first >= static_cast<int>(placed.size())) return false;
    const TimeRange r = textCutRange(placed, first, std::max(first, last));
    const int n = std::clamp(last, first, static_cast<int>(placed.size()) - 1) - first + 1;
    return cutTextRanges({r}, n == 1 ? tr("1 Wort") : tr("%1 Wörter").arg(n));
}

int AppController::cutFillerWords() {
    const auto placed = placeTextWords(m_project, m_project.transcript);
    std::vector<TimeRange> ranges;
    for (std::size_t k = 0; k < placed.size(); ++k)
        if (isFillerWord(m_project.transcript[static_cast<std::size_t>(placed[k].index)].text))
            ranges.push_back(textCutRange(placed, static_cast<int>(k), static_cast<int>(k), true));
    if (ranges.empty()) {
        setStatus(tr("Keine Füllwörter im Text"));
        return 0;
    }
    cutTextRanges(ranges, tr("%1 Füllwörter").arg(ranges.size()));
    return static_cast<int>(ranges.size());
}

void AppController::clearTranscript() {
    if (m_project.transcript.empty()) return;
    apply([](Project& p) {
        p.transcript.clear();
        return true;
    });
}

// ------------------------------------------------------------ Highlights / Shorts

bool AppController::findHighlights(double minSec, double maxSec) {
    if (m_task) return false;
    if (maxSec < minSec) std::swap(minSec, maxSec);
    if (m_project.transcript.empty()) {
        m_pendingHighlights[0] = minSec;
        m_pendingHighlights[1] = maxSec;
        if (transcribeForText(1, QString())) return true;
        m_pendingHighlights[0] = m_pendingHighlights[1] = 0;
        return false;
    }
    computeHighlights(minSec, maxSec);
    return true;
}

void AppController::computeHighlights(double minSec, double maxSec) {
    const auto placed = placeTextWords(m_project, m_project.transcript);
    std::vector<HighlightWord> words;
    words.reserve(placed.size());
    for (const PlacedWord& p : placed) {
        const TextWord& w = m_project.transcript[static_cast<std::size_t>(p.index)];
        words.push_back({w.text, p.start, p.end, w.paragraph});
    }
    const auto found = loggx::findHighlights(words, static_cast<TimeUs>(minSec * kSecond), static_cast<TimeUs>(maxSec * kSecond), 5);
    m_highlights.clear();
    for (const Highlight& h : found)
        m_highlights << QVariantMap{{QStringLiteral("start"), static_cast<double>(h.start) / kSecond},
                                    {QStringLiteral("end"), static_cast<double>(h.end) / kSecond},
                                    {QStringLiteral("score"), h.score},
                                    {QStringLiteral("preview"), qstr(h.preview)},
                                    {QStringLiteral("reason"), qstr(h.reason)}};
    emit highlightsChanged();
    setStatus(found.empty() ? tr("Keine passenden Abschnitte gefunden (zu kurz oder kein Text)")
                            : tr("%1 Highlights gefunden – ansehen, dann „Als Short anlegen“").arg(found.size()));
}

QString AppController::createShort(int index, bool vertical) {
    if (index < 0 || index >= m_highlights.size()) return {};
    const QVariantMap h = m_highlights.at(index).toMap();
    const TimeUs a = static_cast<TimeUs>(h.value(QStringLiteral("start")).toDouble() * kSecond);
    const TimeUs b = static_cast<TimeUs>(h.value(QStringLiteral("end")).toDouble() * kSecond);
    Project p = m_project;
    if (b < p.duration()) p.rippleDeleteRange(b, p.duration());
    if (a > 0) p.rippleDeleteRange(0, a);
    if (vertical) {
        p.width = 1080;
        p.height = 1920;
    }
    QString folder = m_filePath.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/LoggX Shorts")
                                          : QFileInfo(m_filePath).absolutePath();
    if (!QDir().mkpath(folder)) {
        setStatus(tr("Ordner kann nicht angelegt werden: %1").arg(folder));
        return {};
    }
    QString path;
    for (int n = index + 1;; ++n) {
        path = folder + QLatin1Char('/') + projectName() + tr(" – Short %1.loggx").arg(n);
        if (!QFileInfo::exists(path)) break;
    }
    std::string error;
    if (!p.saveFile(str(path), &error)) {
        setStatus(tr("Short nicht gespeichert: %1").arg(qstr(error)));
        return {};
    }
    setStatus(tr("Short gespeichert: %1").arg(QDir::toNativeSeparators(path)));
    return path;
}

bool AppController::openShort(const QString& path, bool vertical, bool subtitles) {
    if (!openProjectFile(path)) return false;
    if (subtitles) subtitlesFromTranscript(1);
    if (vertical) autoReframe(m_project.width, m_project.height, false, 1);
    return true;
}
