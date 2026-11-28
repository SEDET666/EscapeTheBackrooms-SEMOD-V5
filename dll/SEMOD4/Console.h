#pragma once

#include <Windows.h>

namespace semod {

class ConsoleSession final {
public:
    ConsoleSession() noexcept = default;
    ConsoleSession(const ConsoleSession&) = delete;
    ConsoleSession& operator=(const ConsoleSession&) = delete;

    bool Open() noexcept;
    ~ConsoleSession() noexcept;

private:
    bool ownsConsole_{false};
    bool stdoutReady_{false};
    bool stderrReady_{false};
};

void LogInfo(const char* format, ...) noexcept;
void LogWarning(const char* format, ...) noexcept;
void LogError(const char* format, ...) noexcept;

} // namespace semod
