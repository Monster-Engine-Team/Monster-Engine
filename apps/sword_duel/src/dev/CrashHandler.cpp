// Prints a symbolised call stack to stderr when the game crashes (Windows only).
#ifdef _WIN32

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>

#pragma comment(lib, "dbghelp.lib")

namespace SwordDuel {

namespace {

void PrintStack(CONTEXT* context) {
    HANDLE process = GetCurrentProcess();
    HANDLE thread  = GetCurrentThread();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);

    CONTEXT ctx;
    if (context) ctx = *context;
    else RtlCaptureContext(&ctx);

    STACKFRAME64 frame{};
    frame.AddrPC.Offset    = ctx.Rip;
    frame.AddrPC.Mode      = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode   = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode   = AddrModeFlat;

    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
    for (int i = 0; i < 40; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &ctx, nullptr, SymFunctionTableAccess64,
                         SymGetModuleBase64, nullptr) ||
            frame.AddrPC.Offset == 0) {
            break;
        }
        auto* symbol         = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen   = 255;
        DWORD64         displacement = 0;
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD lineDisp    = 0;
        const char* name  = SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol) ? symbol->Name : "?";
        if (SymGetLineFromAddr64(process, frame.AddrPC.Offset, &lineDisp, &line)) {
            std::fprintf(stderr, "  #%02d %s  (%s:%lu)\n", i, name, line.FileName, line.LineNumber);
        } else {
            std::fprintf(stderr, "  #%02d %s\n", i, name);
        }
    }
    std::fflush(stderr);
}

LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* info) {
    std::fprintf(stderr, "[crash] exception 0x%08lX\n", info->ExceptionRecord->ExceptionCode);
    PrintStack(info->ContextRecord);
    return EXCEPTION_EXECUTE_HANDLER;
}

void OnTerminate() {
    std::fprintf(stderr, "[crash] std::terminate\n");
    PrintStack(nullptr);
    std::_Exit(3);
}

void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
    std::fprintf(stderr, "[crash] invalid CRT parameter\n");
    PrintStack(nullptr);
    std::_Exit(4);
}

void OnAbort(int) {
    std::fprintf(stderr, "[crash] abort\n");
    PrintStack(nullptr);
    std::_Exit(5);
}

}  // namespace

void InstallCrashHandler() {
    SetUnhandledExceptionFilter(OnUnhandled);
    std::set_terminate(OnTerminate);
    _set_invalid_parameter_handler(OnInvalidParameter);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::signal(SIGABRT, OnAbort);
}

}  // namespace SwordDuel

#else

namespace SwordDuel {
void InstallCrashHandler() {}
}  // namespace SwordDuel

#endif
