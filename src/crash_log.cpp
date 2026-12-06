#include "crash_log.hpp"

#include <atomic>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// dbghelp.h needs windows.h first.
#include <dbghelp.h>

#include <cstdio>
#include <cwchar>
#endif

namespace formwright_crash {
namespace {

std::atomic<const char *> g_step{"startup"};
// A frame that takes this long is logged as a stall.
constexpr unsigned long long kStallMs = 10000;

#ifdef _WIN32
wchar_t g_directory[MAX_PATH]{};

// Only what is safe in a crashed process: no allocation beyond dbghelp's
// own, one file written with fprintf.
void write_frame(std::FILE *log, HANDLE process, DWORD64 address) {
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256]{};
    auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    IMAGEHLP_MODULE64 module{};
    module.SizeOfStruct = sizeof(module);
    const char *module_name = SymGetModuleInfo64(process, address, &module)
                                  ? module.ModuleName
                                  : "?";
    DWORD64 displacement = 0;
    if (SymFromAddr(process, address, &displacement, symbol)) {
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD column = 0;
        if (SymGetLineFromAddr64(process, address, &column, &line))
            std::fprintf(log, "  %s!%s+0x%llx  %s:%lu\n", module_name,
                         symbol->Name,
                         static_cast<unsigned long long>(displacement),
                         line.FileName, line.LineNumber);
        else
            std::fprintf(log, "  %s!%s+0x%llx\n", module_name, symbol->Name,
                         static_cast<unsigned long long>(displacement));
    } else {
        std::fprintf(
            log, "  %s+0x%llx\n", module_name,
            static_cast<unsigned long long>(address - module.BaseOfImage));
    }
}

void write_stack(std::FILE *log, HANDLE process, HANDLE thread,
                 CONTEXT context) {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(process, nullptr, TRUE);
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = context.Rip;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode =
        AddrModeFlat;
    for (int depth = 0; depth < 48; ++depth) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame,
                         &context, nullptr, SymFunctionTableAccess64,
                         SymGetModuleBase64, nullptr) ||
            frame.AddrPC.Offset == 0)
            break;
        write_frame(log, process, frame.AddrPC.Offset);
    }
    SymCleanup(process);
}

LONG WINAPI on_crash(EXCEPTION_POINTERS *info) {
    wchar_t path[MAX_PATH + 32];
    std::swprintf(path, MAX_PATH + 32, L"%ls\\crash.log", g_directory);
    std::FILE *log = nullptr;
    if (_wfopen_s(&log, path, L"a") != 0 || log == nullptr)
        return EXCEPTION_CONTINUE_SEARCH;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fprintf(log,
                 "\n%04u-%02u-%02u %02u:%02u:%02u exception 0x%08lx at %p, "
                 "step: %s\n",
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                 now.wSecond, info->ExceptionRecord->ExceptionCode,
                 info->ExceptionRecord->ExceptionAddress,
                 g_step.load(std::memory_order_relaxed));
    const HANDLE process = GetCurrentProcess();
    write_stack(log, process, GetCurrentThread(), *info->ContextRecord);
    std::fclose(log);
    std::swprintf(path, MAX_PATH + 32, L"%ls\\crash.dmp", g_directory);
    const HANDLE dump =
        CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dump != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION exception{GetCurrentThreadId(), info,
                                                 FALSE};
        MiniDumpWriteDump(process, GetCurrentProcessId(), dump,
                          MiniDumpWithIndirectlyReferencedMemory, &exception,
                          nullptr, nullptr);
        CloseHandle(dump);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

std::atomic<unsigned long long> g_beat{0};
std::atomic<unsigned long long> g_input{0};
std::atomic<HWND> g_window{nullptr};
std::atomic<bool> g_input_stalled{false};
// Input the window should have had but has not: this long.
constexpr unsigned long long kInputStallMs = 5000;

// The user is at the window: it has the focus, the pointer is over it, and
// the mouse or keyboard was used in the last two seconds.
bool user_at_window() {
    const HWND window = g_window.load(std::memory_order_relaxed);
    if (window == nullptr || GetForegroundWindow() != window)
        return false;
    POINT at{};
    RECT box{};
    if (!GetCursorPos(&at) || !GetWindowRect(window, &box) ||
        !PtInRect(&box, at))
        return false;
    LASTINPUTINFO last{sizeof(LASTINPUTINFO), 0};
    return GetLastInputInfo(&last) &&
           GetTickCount() - last.dwTime < 2000;
}

// The main thread's stack, once per stall: where a frame is stuck, or where
// input stopped being taken.
DWORD WINAPI watch(void *main_thread) {
    const auto main = static_cast<HANDLE>(main_thread);
    bool reported = false, input_reported = false;
    for (;;) {
        Sleep(1000);
        const auto now_ms = GetTickCount64();
        const auto idle = now_ms - g_beat.load(std::memory_order_relaxed);
        const auto deaf = now_ms - g_input.load(std::memory_order_relaxed);
        const char *what = nullptr;
        unsigned long long how_long = 0;
        if (idle >= kStallMs) {
            if (!reported) {
                reported = true;
                what = "stall: no frame for";
                how_long = idle;
            }
        } else {
            reported = false;
        }
        if (deaf < kInputStallMs) {
            input_reported = false;
        } else if (!input_reported && what == nullptr && user_at_window()) {
            input_reported = true;
            g_input_stalled.store(true, std::memory_order_relaxed);
            what = "input stall: the window has the user and no input event "
                   "reached the queue for";
            how_long = deaf;
        }
        if (what == nullptr)
            continue;
        wchar_t path[MAX_PATH + 32];
        std::swprintf(path, MAX_PATH + 32, L"%ls\\crash.log", g_directory);
        std::FILE *log = nullptr;
        if (_wfopen_s(&log, path, L"a") != 0 || log == nullptr)
            continue;
        SYSTEMTIME now{};
        GetLocalTime(&now);
        std::fprintf(log,
                     "\n%04u-%02u-%02u %02u:%02u:%02u %s %llu ms, step: %s\n",
                     now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                     now.wSecond, what, how_long,
                     g_step.load(std::memory_order_relaxed));
        if (SuspendThread(main) != static_cast<DWORD>(-1)) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_FULL;
            const bool got = GetThreadContext(main, &context) != 0;
            if (got)
                write_stack(log, GetCurrentProcess(), main, context);
            ResumeThread(main);
        }
        std::fclose(log);
    }
}
#endif

} // namespace

void install() {
#ifdef _WIN32
    const DWORD n =
        GetEnvironmentVariableW(L"LOCALAPPDATA", g_directory, MAX_PATH - 16);
    if (n == 0 || n >= MAX_PATH - 16)
        return;
    wcscat_s(g_directory, MAX_PATH, L"\\Formwright");
    CreateDirectoryW(g_directory, nullptr);
    SetUnhandledExceptionFilter(on_crash);
#endif
}

void heartbeat() noexcept {
#ifdef _WIN32
    g_beat.store(GetTickCount64(), std::memory_order_relaxed);
#endif
}

void input_seen() noexcept {
#ifdef _WIN32
    g_input.store(GetTickCount64(), std::memory_order_relaxed);
#endif
}

void set_window(void *window) noexcept {
#ifdef _WIN32
    g_window.store(static_cast<HWND>(window), std::memory_order_relaxed);
    input_seen();
#else
    (void)window;
#endif
}

bool take_input_stall() noexcept {
#ifdef _WIN32
    return g_input_stalled.exchange(false, std::memory_order_relaxed);
#else
    return false;
#endif
}

void watch_for_stalls() {
#ifdef _WIN32
    if (g_directory[0] == 0)
        return;
    HANDLE main = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                         GetCurrentProcess(), &main,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                             THREAD_QUERY_INFORMATION,
                         FALSE, 0))
        return;
    heartbeat();
    CreateThread(nullptr, 0, watch, main, 0, nullptr);
#endif
}

void step(const char *step) noexcept {
    g_step.store(step, std::memory_order_relaxed);
}

} // namespace formwright_crash
