#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace SDK {
class UFunction;
}

namespace semod {

// Core exception-reporting helper used by the SEMOD_EX CrashDetector migration
// and all SEMOD-owned guarded execution surfaces. CrashDetector intercepts the
// UE/game VEH registration exactly through MinHook and only bypasses that VEH
// while an explicit FunctionHook Safe* SEH boundary is active. CrashGuard stores
// the captured exception and writes diagnostics after the protected call unwinds.
class CrashGuard final {
public:
    struct Snapshot final {
        DWORD code = 0;
        std::uintptr_t instruction = 0;
        std::uintptr_t faultAddress = 0;
        ULONG_PTR accessType = 0;
        bool hasAccessAddress = false;
        DWORD threadId = 0;
        // Values from the faulting context, before SEH unwinds. Never follow
        // arbitrary register pointers while handling a damaged engine call.
        std::uintptr_t registers[16]{}; // RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8..R15
        std::uintptr_t stackWords[16]{};
        unsigned stackWordCount = 0;
    };

    static CrashGuard& Instance() noexcept;

    void SetEnabled(bool enabled) noexcept;
    bool IsEnabled() const noexcept;

    // Used directly as an __except filter expression.  Keep this routine
    // allocation-free and exception-free.
    static LONG CaptureFilter(EXCEPTION_POINTERS* info) noexcept;
    static Snapshot ConsumeThreadSnapshot() noexcept;

    // Runs after the protected call has unwound.  It is safe to allocate here.
    std::string WriteReport(
        SDK::UFunction* function,
        bool originalProcessEvent,
        const Snapshot& snapshot,
        const char* scope = nullptr) noexcept;

    // Report using a name copied before the fault.  FunctionHook uses this
    // overload inside its SEH filter so it never dereferences a damaged
    // UFunction while logging the crash.
    std::string WriteReportNamed(
        const char* functionName,
        bool originalProcessEvent,
        const Snapshot& snapshot,
        const char* scope = nullptr) noexcept;

private:
    CrashGuard() = default;

    std::atomic<bool> enabled_{false};
};

} // namespace semod
