// Windows: an unhandled exception (access violation, ...) prints the running test case and a
// symbolized stack before the process ends, so a crash in CI names its place. Elsewhere a no-op
// (Linux CI runs sanitizers / gdb where needed).
#include "Test.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// windows.h first
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

namespace {

LONG WINAPI ReportCrash(EXCEPTION_POINTERS* info)
{
    const char* running = Test::CurrentCase();
    std::fprintf(stderr, "\nCrash in test case '%s': exception 0x%08lX at %p\n", running ? running : "(none)",
                 static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode), info->ExceptionRecord->ExceptionAddress);
    const HANDLE process = GetCurrentProcess();
    const HANDLE thread  = GetCurrentThread();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
    CONTEXT      context = *info->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset    = context.Rip;
    frame.AddrPC.Mode      = AddrModeFlat;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrFrame.Mode   = AddrModeFlat;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrStack.Mode   = AddrModeFlat;
    for (int depth = 0; depth < 48 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
                                                  SymFunctionTableAccess64, SymGetModuleBase64, nullptr);
         ++depth) {
        alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 256] = {};
        auto* symbol         = reinterpret_cast<SYMBOL_INFO*>(storage);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen   = 255;
        DWORD64     offset   = 0;
        const char* name     = SymFromAddr(process, frame.AddrPC.Offset, &offset, symbol) ? symbol->Name : "?";
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD column      = 0;
        if (SymGetLineFromAddr64(process, frame.AddrPC.Offset, &column, &line))
            std::fprintf(stderr, "  %s  (%s:%lu)\n", name, line.FileName, static_cast<unsigned long>(line.LineNumber));
        else
            std::fprintf(stderr, "  %s\n", name);
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void Test::InstallCrashReport()
{
    SetUnhandledExceptionFilter(ReportCrash);
}
#else
void Test::InstallCrashReport() {}
#endif
