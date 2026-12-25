// Nur für die Tests: Bei einem Absturz unter Windows die Aufrufe mit Namen ausgeben
#include <cstdio>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <objbase.h>

static LONG WINAPI trace(EXCEPTION_POINTERS* e) {
    const HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(proc, nullptr, TRUE);
    std::fprintf(stderr, "ABSTURZ 0x%08lx, Thread %lu\n", e->ExceptionRecord->ExceptionCode, GetCurrentThreadId());
    CONTEXT c = *e->ContextRecord;
    STACKFRAME64 f{};
    f.AddrPC.Offset = c.Rip;
    f.AddrFrame.Offset = c.Rbp;
    f.AddrStack.Offset = c.Rsp;
    f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, GetCurrentThread(), &f, &c, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && f.AddrPC.Offset; ++i) {
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512] = {};
        auto* s = reinterpret_cast<SYMBOL_INFO*>(buf);
        s->SizeOfStruct = sizeof(SYMBOL_INFO);
        s->MaxNameLen = 511;
        DWORD64 off = 0;
        IMAGEHLP_MODULE64 m{};
        m.SizeOfStruct = sizeof m;
        SymGetModuleInfo64(proc, f.AddrPC.Offset, &m);
        const bool named = SymFromAddr(proc, f.AddrPC.Offset, &off, s);
        std::fprintf(stderr, "  %s!%s+0x%llx\n", m.ModuleName, named ? s->Name : "?", static_cast<unsigned long long>(named ? off : f.AddrPC.Offset - m.BaseOfImage));
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}
void installCrashTrace() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetUnhandledExceptionFilter(trace);
}
void enterGuiApartment() { CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
#else
void enterGuiApartment() {}
void installCrashTrace() { std::setvbuf(stdout, nullptr, _IOLBF, 0); }
#endif
