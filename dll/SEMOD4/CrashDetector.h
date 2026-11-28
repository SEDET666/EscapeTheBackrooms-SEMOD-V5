#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>

namespace semod {

// SEMOD_EX-compatible crash detector. The important part is not a generic
// top-level exception filter: it intercepts UE/game VEH registration and makes
// the UE VEH return EXCEPTION_CONTINUE_SEARCH only while one of FunctionHook's
// explicit __try/__except regions is active. This lets the local Safe* handler
// receive the fault without permanently replacing or recursively calling the
// engine's VEH.
class CrashDetector final {
public:
    static CrashDetector& Instance() noexcept;
    static CrashDetector& Get() noexcept { return Instance(); }

    void Initialize() noexcept;
    void Shutdown() noexcept;
    bool IsInstalled() const noexcept;
    bool IsActive() const noexcept { return IsInstalled(); }
    bool InstallAllocatorGuard() noexcept;
    void DisableAllocatorGuard() noexcept;
    void FlushAllocatorGuardReports() noexcept;
    bool InstallPlayerViewGuard() noexcept;
    void DisablePlayerViewGuard() noexcept;
    void FlushDeferredGuardReports() noexcept;
    bool InstallActorTickGuard() noexcept;
    void DisableActorTickGuard() noexcept;
    bool InstallRepNotifyGuard() noexcept;
    void DisableRepNotifyGuard() noexcept;

    // Exact compatibility surface used by SEMOD_EX FunctionHook.cpp.
    static bool& GetInsideSafeCallFlag() noexcept;
    void SetCurrentUFunctionName(const char* name) noexcept;
    void SetCurrentUFunctionNameBorrowed(const char* name) noexcept;
    const char* GetCurrentUFunctionName() const noexcept;
    void SetSafeCallScope(const char* scope, bool originalProcessEvent) noexcept;
    // POD save/restore: nested VM/ProcessEvent calls must not turn off an
    // enclosing native SEH boundary. No destructor is needed inside __try.
    struct SafeState { bool inside; bool original; const char* scope; const char* function; };
    static SafeState SaveSafeState() noexcept;
    static void RestoreSafeState(SafeState state) noexcept;
    // Returns true only when a report was emitted. Repeated faults at
    // the same instruction are still suppressed by the Safe* boundary,
    // but are coalesced so a bad runtime callback cannot flood the console,
    // disk and clipboard every frame.
    bool LogCrashFromSEH(EXCEPTION_POINTERS* info) noexcept;
    void LogCppException(const char* scope, bool originalProcessEvent) noexcept;

private:
    CrashDetector() = default;
    ~CrashDetector() = default;
    CrashDetector(const CrashDetector&) = delete;
    CrashDetector& operator=(const CrashDetector&) = delete;

    static PVOID WINAPI HookedAddVectoredExceptionHandler(
        ULONG first,
        PVECTORED_EXCEPTION_HANDLER handler);
    static LONG WINAPI HookedUe4Veh(EXCEPTION_POINTERS* info);
    static LPTOP_LEVEL_EXCEPTION_FILTER WINAPI HookedSetUnhandledExceptionFilter(
        LPTOP_LEVEL_EXCEPTION_FILTER filter);

    std::atomic<bool> installed_{false};
    std::atomic<std::uintptr_t> lastReportedInstruction_{0};
    std::atomic<DWORD> lastReportedCode_{0};
    std::atomic<std::uint64_t> lastReportTickMs_{0};
    std::atomic<std::uint32_t> suppressedDuplicateCount_{0};
    bool minHookReady_ = false;
    bool hookedAddVectoredExceptionHandler_ = false;
    bool hookedSetUnhandledExceptionFilter_ = false;
};

// Preserve the historical SEMOD_EX spelling.
using CrashDetecter = CrashDetector;

} // namespace semod
