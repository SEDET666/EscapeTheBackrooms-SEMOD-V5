#include "Console.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace semod {
namespace {

SRWLOCK gLogLock = SRWLOCK_INIT;
volatile LONG gConsoleReady = FALSE;
volatile LONG gStdoutReady = FALSE;
volatile LONG gStderrReady = FALSE;

void DisableConsoleCloseButton() noexcept {
    const HWND window = GetConsoleWindow();
    if (!window) {
        return;
    }

    const HMENU menu = GetSystemMenu(window, FALSE);
    if (menu) {
        DeleteMenu(menu, SC_CLOSE, MF_BYCOMMAND);
        DrawMenuBar(window);
    }
}

void WriteLog(const char* level, const char* format, va_list args) noexcept {
    char message[4096]{};
    const int result = std::vsnprintf(message, sizeof(message), format, args);
    if (result < 0 && message[0] == '\0') {
        std::snprintf(message, sizeof(message), "%s", "log formatting failed");
    }

    SYSTEMTIME time{};
    GetLocalTime(&time);

    char line[4608]{};
    std::snprintf(
        line,
        sizeof(line),
        "[%02u:%02u:%02u.%03u] [SEMOD V5] [%s] %s\n",
        static_cast<unsigned int>(time.wHour),
        static_cast<unsigned int>(time.wMinute),
        static_cast<unsigned int>(time.wSecond),
        static_cast<unsigned int>(time.wMilliseconds),
        level,
        message);

    AcquireSRWLockExclusive(&gLogLock);
    if (InterlockedCompareExchange(&gConsoleReady, TRUE, TRUE) == TRUE) {
        FILE* target = nullptr;
        if (std::strcmp(level, "ERROR") == 0 &&
            InterlockedCompareExchange(&gStderrReady, TRUE, TRUE) == TRUE) {
            target = stderr;
        } else if (InterlockedCompareExchange(&gStdoutReady, TRUE, TRUE) == TRUE) {
            target = stdout;
        } else if (InterlockedCompareExchange(&gStderrReady, TRUE, TRUE) == TRUE) {
            target = stderr;
        }

        if (target) {
            std::fputs(line, target);
            // stdout is line buffered; forcing FlushFileBuffers-equivalent
            // behavior for every polling log caused avoidable scheduler/I/O
            // pressure. Keep immediate flushing only for errors.
            if (std::strcmp(level, "ERROR") == 0) {
                std::fflush(target);
            }
        } else {
            OutputDebugStringA(line);
        }
    } else {
        OutputDebugStringA(line);
    }
    ReleaseSRWLockExclusive(&gLogLock);
}

} // namespace

bool ConsoleSession::Open() noexcept {
    // Never call AllocConsole/freopen from DllMain. This method is invoked only
    // by the bootstrap thread after the loader lock has been released.
    if (GetConsoleWindow() == nullptr) {
        if (AllocConsole()) {
            ownsConsole_ = true;
        } else if (GetLastError() != ERROR_ACCESS_DENIED) {
            return false;
        }
    }

    SetConsoleTitleW(L"SEMOD V5 - DLL Console");

    // 65001 is UTF-8. Keep the literal value here so the intended code page is
    // explicit even when compiling with a Windows SDK that aliases CP_UTF8.
    SetConsoleOutputCP(65001);
    SetConsoleCP(65001);

    FILE* stdoutStream = nullptr;
    FILE* stderrStream = nullptr;
    FILE* stdinStream = nullptr;

    stdoutReady_ = freopen_s(&stdoutStream, "CONOUT$", "w", stdout) == 0;
    stderrReady_ = freopen_s(&stderrStream, "CONOUT$", "w", stderr) == 0;
    (void)freopen_s(&stdinStream, "CONIN$", "r", stdin);

    if (!stdoutReady_ && !stderrReady_) {
        return false;
    }

    if (stdoutReady_) {
        setvbuf(stdout, nullptr, _IOLBF, 1024);
    }
    if (stderrReady_) {
        setvbuf(stderr, nullptr, _IONBF, 0);
    }

    if (ownsConsole_) {
        DisableConsoleCloseButton();
    }

    InterlockedExchange(&gStdoutReady, stdoutReady_ ? TRUE : FALSE);
    InterlockedExchange(&gStderrReady, stderrReady_ ? TRUE : FALSE);
    InterlockedExchange(&gConsoleReady, TRUE);
    return true;
}

ConsoleSession::~ConsoleSession() noexcept {
    AcquireSRWLockExclusive(&gLogLock);
    InterlockedExchange(&gConsoleReady, FALSE);

    if (stdoutReady_) {
        std::fflush(stdout);
    }
    if (stderrReady_) {
        std::fflush(stderr);
    }

    InterlockedExchange(&gStdoutReady, FALSE);
    InterlockedExchange(&gStderrReady, FALSE);

    if (ownsConsole_) {
        FreeConsole();
    }
    ReleaseSRWLockExclusive(&gLogLock);
}

void LogInfo(const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    WriteLog("INFO", format, args);
    va_end(args);
}

void LogWarning(const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    WriteLog("WARN", format, args);
    va_end(args);
}

void LogError(const char* format, ...) noexcept {
    va_list args;
    va_start(args, format);
    WriteLog("ERROR", format, args);
    va_end(args);
}

} // namespace semod
