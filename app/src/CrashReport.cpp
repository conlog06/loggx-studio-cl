#include "CrashReport.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>
#include <QUrlQuery>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

// Alles vorab reserviert: im Absturz darf kein Speicher angefordert werden
constexpr int kLines = 32, kLineLen = 240;
char g_log[kLines][kLineLen];
std::atomic<unsigned> g_next{0};
char g_header[1024];
std::atomic<bool> g_inCrash{false};
QtMessageHandler g_previous = nullptr;
QString g_folder;

void onMessage(QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
    const QByteArray utf8 = msg.toUtf8();
    char* line = g_log[g_next.fetch_add(1) % kLines];
    std::snprintf(line, kLineLen, "%s", utf8.constData());
    if (g_previous) g_previous(type, ctx, msg);
}

#ifdef _WIN32
wchar_t g_path[1024];

void put(HANDLE f, const char* s) {
    DWORD n = 0;
    WriteFile(f, s, static_cast<DWORD>(std::strlen(s)), &n, nullptr);
}

void putAddress(HANDLE f, void* address) {
    char name[MAX_PATH] = "?", line[MAX_PATH + 64];
    HMODULE mod = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &mod);
    if (mod) GetModuleFileNameA(mod, name, MAX_PATH);
    const char* base = std::strrchr(name, '\\');
    std::snprintf(line, sizeof line, "%s+0x%llx\r\n", base ? base + 1 : name,
                  static_cast<unsigned long long>(reinterpret_cast<char*>(address) - reinterpret_cast<char*>(mod)));
    put(f, line);
}

void writeReport(const char* reason, void* address) {
    if (g_inCrash.exchange(true)) return;
    HANDLE f = CreateFileW(g_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    put(f, g_header);
    put(f, "Grund: ");
    put(f, reason);
    put(f, "\r\n\r\nAufrufe:\r\n");
    if (address) putAddress(f, address);
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) putAddress(f, frames[i]);
    put(f, "\r\nLetzte Meldungen:\r\n");
    const unsigned next = g_next.load();
    for (unsigned i = next > kLines ? next - kLines : 0; i < next; ++i) {
        put(f, g_log[i % kLines]);
        put(f, "\r\n");
    }
    CloseHandle(f);
}

LONG WINAPI onException(EXCEPTION_POINTERS* e) {
    char reason[64];
    std::snprintf(reason, sizeof reason, "Ausnahme 0x%08lx", e->ExceptionRecord->ExceptionCode);
    writeReport(reason, e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
}

void onAbort(int) { writeReport("abort", nullptr); }
#else
char g_path[2048];

void put(int f, const char* s) {
    const auto n = write(f, s, std::strlen(s));
    (void)n;
}

void onSignal(int sig) {
    if (!g_inCrash.exchange(true)) {
        const int f = open(g_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (f >= 0) {
            put(f, g_header);
            put(f, "Grund: ");
            put(f, sig == SIGSEGV ? "SIGSEGV" : sig == SIGABRT ? "SIGABRT" : sig == SIGBUS ? "SIGBUS" : sig == SIGFPE ? "SIGFPE" : "SIGILL");
            put(f, "\n\nAufrufe:\n");
            void* frames[48];
            backtrace_symbols_fd(frames, backtrace(frames, 48), f);
            put(f, "\nLetzte Meldungen:\n");
            const unsigned next = g_next.load();
            for (unsigned i = next > kLines ? next - kLines : 0; i < next; ++i) {
                put(f, g_log[i % kLines]);
                put(f, "\n");
            }
            close(f);
        }
    }
    // normales Verhalten (Beenden, Speicherabbild) nachholen
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

}  // namespace

QString CrashReport::folder() {
    return g_folder.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/crashes") : g_folder;
}

void CrashReport::install(const QString& dir) {
    g_folder = dir;
    QDir().mkpath(folder());
    const QString path = QDir(folder()).filePath(QStringLiteral("crash-%1-%2.txt").arg(QDateTime::currentSecsSinceEpoch()).arg(QCoreApplication::applicationPid()));
    const QByteArray head = QStringLiteral("LXStudio %1\nSystem: %2 (%3)\nQt %4\n")
                                .arg(QCoreApplication::applicationVersion(), QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture(), QString::fromLatin1(qVersion()))
                                .toUtf8();
    std::snprintf(g_header, sizeof g_header, "%s", head.constData());
    g_previous = qInstallMessageHandler(onMessage);
#ifdef _WIN32
    const std::wstring w = QDir::toNativeSeparators(path).toStdWString();
    wcsncpy_s(g_path, w.c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(onException);
    std::signal(SIGABRT, onAbort);
#else
    std::snprintf(g_path, sizeof g_path, "%s", QFile::encodeName(path).constData());
    // backtrace() lädt beim ersten Aufruf eine Bibliothek – hier, nicht im Absturz
    void* warm[4];
    backtrace(warm, 4);
    // eigener Stapel, damit auch ein Stapelüberlauf gemeldet wird
    static char stack[64 * 1024];
    stack_t ss{};
    ss.ss_sp = stack;
    ss.ss_size = sizeof stack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) sigaction(s, &sa, nullptr);
#endif
}

QString CrashReport::scrub(QString t) {
    const QString home = QDir::homePath();
    if (home.size() > 1) {
        t.replace(home, QStringLiteral("~"), Qt::CaseInsensitive);
        t.replace(QDir::toNativeSeparators(home), QStringLiteral("~"), Qt::CaseInsensitive);
        const QString user = home.section(QLatin1Char('/'), -1);
        if (user.size() > 2) t.replace(QRegularExpression(QStringLiteral("\\b") + QRegularExpression::escape(user) + QStringLiteral("\\b"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("<nutzer>"));
    }
    // Stream-Schlüssel, API-Schlüssel und Parameter in Adressen
    t.replace(QRegularExpression(QStringLiteral("(rtmps?://[^/\\s]+/)\\S+")), QStringLiteral("\\1<entfernt>"));
    t.replace(QRegularExpression(QStringLiteral("(https?://[^\\s?]+)\\?\\S+")), QStringLiteral("\\1?<entfernt>"));
    t.replace(QRegularExpression(QStringLiteral("[0-9a-fA-F-]{30,}(:fx)?")), QStringLiteral("<entfernt>"));
    return t;
}

CrashReport::CrashReport(QObject* parent) : QObject(parent) {
    const QDir dir(folder());
    const QStringList files = dir.entryList({QStringLiteral("crash-*.txt")}, QDir::Files, QDir::Name | QDir::Reversed);
    if (files.isEmpty()) return;
    QFile f(dir.filePath(files.first()));
    if (f.open(QIODevice::ReadOnly)) m_text = scrub(QString::fromUtf8(f.read(64 * 1024))).trimmed();
}

QUrl CrashReport::issueUrl(const QString& text, const QString& note) {
    QString body = (note.trimmed().isEmpty() ? QString() : note.trimmed() + QStringLiteral("\n\n")) + QStringLiteral("```\n%1\n```");
    QUrl url;
    for (qsizetype keep = std::min<qsizetype>(text.size(), 6000);; keep = keep * 3 / 4) {
        url = QUrl(QStringLiteral("https://github.com/conlog06/loggx-studio-cl/issues/new"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("title"), QStringLiteral("Absturz in LXStudio %1").arg(QCoreApplication::applicationVersion()));
        q.addQueryItem(QStringLiteral("labels"), QStringLiteral("absturz"));
        q.addQueryItem(QStringLiteral("body"), QString::fromLatin1(QUrl::toPercentEncoding(body.arg(text.left(keep)))));
        url.setQuery(q);
        if (url.toEncoded().size() < 7500 || keep < 200) return url;
    }
}

void CrashReport::openIssue(const QString& note) {
    QDesktopServices::openUrl(issueUrl(m_text, note));
    discard();
}

void CrashReport::copy(const QString& note) {
    QGuiApplication::clipboard()->setText(note.trimmed().isEmpty() ? m_text : note.trimmed() + QStringLiteral("\n\n") + m_text);
}

void CrashReport::discard() {
    QDir dir(folder());
    for (const QString& f : dir.entryList({QStringLiteral("crash-*.txt")}, QDir::Files)) dir.remove(f);
    m_text.clear();
    emit changed();
}
