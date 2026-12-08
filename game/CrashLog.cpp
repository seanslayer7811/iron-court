// Iron Court - crash log: on an unhandled exception, write the exception and the call stack (with function
// names and source lines from IronCourt.pdb, when it sits next to the exe) to IronCourt-crash.txt.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>

namespace ic {

static LONG WINAPI OnCrash(EXCEPTION_POINTERS* ep) {
    FILE* f = nullptr;
    if (fopen_s(&f, "IronCourt-crash.txt", "w") != 0 || !f) return EXCEPTION_CONTINUE_SEARCH;
    std::fprintf(f, "exception 0x%08lX at %p, thread %lu\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress, GetCurrentThreadId());
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
        std::fprintf(f, "%s address %p\n", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading", (void*)ep->ExceptionRecord->ExceptionInformation[1]);
    HANDLE proc = GetCurrentProcess(), thread = GetCurrentThread();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(proc, nullptr, TRUE);
    CONTEXT ctx = *ep->ContextRecord;
    STACKFRAME64 sf{};
    sf.AddrPC.Offset = ctx.Rip; sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp; sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp; sf.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &sf, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); i++) {
        DWORD64 addr = sf.AddrPC.Offset;
        if (!addr) break;
        char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO* sym = (SYMBOL_INFO*)buf; sym->SizeOfStruct = sizeof(SYMBOL_INFO); sym->MaxNameLen = 255;
        DWORD64 disp = 0; DWORD lineDisp = 0;
        IMAGEHLP_LINE64 line{}; line.SizeOfStruct = sizeof line;
        bool hasSym = SymFromAddr(proc, addr, &disp, sym) != FALSE, hasLine = SymGetLineFromAddr64(proc, addr, &lineDisp, &line) != FALSE;
        std::fprintf(f, "  %2d  %s +0x%llx   %s:%lu\n", i, hasSym ? sym->Name : "?", (unsigned long long)disp, hasLine ? line.FileName : "", hasLine ? line.LineNumber : 0ul);
    }
    std::fclose(f);
    return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashLog() { SetUnhandledExceptionFilter(OnCrash); }

} // namespace ic
