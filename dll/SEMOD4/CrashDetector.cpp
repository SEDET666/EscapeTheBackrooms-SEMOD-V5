#include "CrashDetector.h"

#include "Console.h"
#include "CrashGuard.h"
#include "MinHook.h"
#include "GameThreadDispatcher.h"
#include "Engine_classes.hpp"

#include <Psapi.h>
#include <intrin.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

namespace semod {
namespace {

using AddVectoredExceptionHandlerFunction =
    PVOID(WINAPI*)(ULONG, PVECTORED_EXCEPTION_HANDLER);
using SetUnhandledExceptionFilterFunction =
    LPTOP_LEVEL_EXCEPTION_FILTER(WINAPI*)(LPTOP_LEVEL_EXCEPTION_FILTER);
using VectoredExceptionHandlerFunction = LONG(WINAPI*)(EXCEPTION_POINTERS*);

AddVectoredExceptionHandlerFunction gOriginalAddVectoredExceptionHandler = nullptr;
SetUnhandledExceptionFilterFunction gOriginalSetUnhandledExceptionFilter = nullptr;
VectoredExceptionHandlerFunction gOriginalUe4Veh = nullptr;
void* gUe4VehTarget = nullptr;
bool gUe4VehHookCreated = false;

thread_local bool gInsideSafeCall = false;
thread_local bool gSafeCallOriginal = false;
thread_local char gOwnedUFunctionName[1024] = "Unknown";
thread_local const char* gCurrentUFunctionName = gOwnedUFunctionName;
thread_local const char* gSafeCallScope = "ProcessEvent";
bool IsOkOrAlreadyInitialized(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED;
}

bool IsOkOrAlreadyCreated(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_ALREADY_CREATED;
}

bool IsOkOrAlreadyEnabled(MH_STATUS status) noexcept {
    return status == MH_OK || status == MH_ERROR_ENABLED;
}

std::string ModuleFileNameOnly(HMODULE module) {
    char path[MAX_PATH]{};
    if (!module || !GetModuleFileNameA(module, path, MAX_PATH)) return {};
    std::string result(path);
    const std::size_t separator = result.find_last_of("\\/");
    return separator == std::string::npos
        ? result
        : result.substr(separator + 1);
}

std::string Lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool IsLikelyUeOrGameModule(HMODULE module) {
    const std::string originalName = ModuleFileNameOnly(module);
    if (originalName.empty()) return false;
    const std::string name = Lower(originalName);
    if (name == "backrooms-win64-shipping.exe") return true;

    const bool engineLike =
        name.find("ue4") != std::string::npos ||
        name.find("unreal") != std::string::npos ||
        name.find("engine") != std::string::npos ||
        name.find("core") != std::string::npos;
    if (!engineLike) return false;

    return name.find("kernel") == std::string::npos &&
        name.find("ntdll") == std::string::npos &&
        name.find("ucrt") == std::string::npos &&
        name.find("vcruntime") == std::string::npos;
}

void* KernelApiAddress(const char* name) noexcept {
    HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
    void* address = kernel32
        ? reinterpret_cast<void*>(GetProcAddress(kernel32, name))
        : nullptr;
    if (address) return address;
    HMODULE kernelBase = GetModuleHandleA("KernelBase.dll");
    return kernelBase
        ? reinterpret_cast<void*>(GetProcAddress(kernelBase, name))
        : nullptr;
}

void CopyThreadText(
    char* destination,
    std::size_t capacity,
    const char* value) noexcept {
    if (!destination || capacity == 0) return;
    const char* source = value && *value ? value : "Unknown";
    std::snprintf(destination, capacity, "%s", source);
    destination[capacity - 1] = '\0';
}

} // namespace

CrashDetector& CrashDetector::Instance() noexcept {
    static CrashDetector detector;
    return detector;
}

#include "ActorTickGuard.inl"
#include "RepNotifyGuard.inl"
#include "BinnedAllocatorGuard.inl"
#include "PlayerViewGuard.inl"

void CrashDetector::Initialize() noexcept {
    bool expected = false;
    if (!installed_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) {
        return;
    }

    CrashGuard::Instance().SetEnabled(true);
    lastReportedInstruction_.store(0, std::memory_order_relaxed);
    lastReportedCode_.store(0, std::memory_order_relaxed);
    lastReportTickMs_.store(0, std::memory_order_relaxed);
    suppressedDuplicateCount_.store(0, std::memory_order_relaxed);

    const MH_STATUS initializeStatus = MH_Initialize();
    minHookReady_ = IsOkOrAlreadyInitialized(initializeStatus);
    if (!minHookReady_) {
        installed_.store(false, std::memory_order_release);
        LogError("CrashDetector MH_Initialize failed: %s",
            MH_StatusToString(initializeStatus));
        return;
    }

    // Preserve the existing SEMOD_EX engine VEH integration: AddVectoredExceptionHandler is hooked with a real
    // MinHook trampoline, and the engine's registered VEH remains in the OS
    // chain with its real handle.
    void* addVehTarget = KernelApiAddress("AddVectoredExceptionHandler");
    if (addVehTarget) {
        const MH_STATUS createStatus = MH_CreateHook(
            addVehTarget,
            reinterpret_cast<LPVOID>(&CrashDetector::HookedAddVectoredExceptionHandler),
            reinterpret_cast<LPVOID*>(&gOriginalAddVectoredExceptionHandler));
        if (IsOkOrAlreadyCreated(createStatus)) {
            const MH_STATUS enableStatus = MH_EnableHook(addVehTarget);
            hookedAddVectoredExceptionHandler_ =
                IsOkOrAlreadyEnabled(enableStatus);
            if (!hookedAddVectoredExceptionHandler_) {
                LogError("CrashDetector AddVectoredExceptionHandler enable failed: %s",
                    MH_StatusToString(enableStatus));
            }
        } else {
            LogError("CrashDetector AddVectoredExceptionHandler create failed: %s",
                MH_StatusToString(createStatus));
        }
    }

    void* setUnhandledTarget = KernelApiAddress("SetUnhandledExceptionFilter");
    if (setUnhandledTarget) {
        const MH_STATUS createStatus = MH_CreateHook(
            setUnhandledTarget,
            reinterpret_cast<LPVOID>(&CrashDetector::HookedSetUnhandledExceptionFilter),
            reinterpret_cast<LPVOID*>(&gOriginalSetUnhandledExceptionFilter));
        if (IsOkOrAlreadyCreated(createStatus)) {
            const MH_STATUS enableStatus = MH_EnableHook(setUnhandledTarget);
            hookedSetUnhandledExceptionFilter_ =
                IsOkOrAlreadyEnabled(enableStatus);
            if (!hookedSetUnhandledExceptionFilter_) {
                LogError("CrashDetector SetUnhandledExceptionFilter enable failed: %s",
                    MH_StatusToString(enableStatus));
            }
        } else {
            LogError("CrashDetector SetUnhandledExceptionFilter create failed: %s",
                MH_StatusToString(createStatus));
        }
    }

    // Exact SEMOD_EX behavior: clear the currently installed top-level filter,
    // then reject later replacement attempts through the hooked API. Protected
    // ProcessEvent faults are handled by the local Safe* SEH boundaries; the UE
    // VEH is only bypassed while those boundaries are active.
    if (gOriginalSetUnhandledExceptionFilter) {
        gOriginalSetUnhandledExceptionFilter(nullptr);
    } else {
        SetUnhandledExceptionFilter(nullptr);
    }

    (void)InstallAllocatorGuard();
    (void)InstallPlayerViewGuard();

    LogInfo(
        "SEMOD_EX CrashDetector enabled: MinHook VEH trampoline mode active (AddVEH=%s, SetUnhandled=%s).",
        hookedAddVectoredExceptionHandler_ ? "hooked" : "unavailable",
        hookedSetUnhandledExceptionFilter_ ? "hooked" : "unavailable");
}

void CrashDetector::Shutdown() noexcept {
    DisableAllocatorGuard();
    DisablePlayerViewGuard();
    FlushDeferredGuardReports();
    DisableRepNotifyGuard();
    DisableActorTickGuard();
    bool expected = true;
    if (!installed_.compare_exchange_strong(
            expected, false, std::memory_order_acq_rel)) {
        return;
    }

    if (gUe4VehTarget && gUe4VehHookCreated) {
        MH_DisableHook(gUe4VehTarget);
        MH_RemoveHook(gUe4VehTarget);
        gUe4VehTarget = nullptr;
        gOriginalUe4Veh = nullptr;
        gUe4VehHookCreated = false;
    }

    void* addVehTarget = KernelApiAddress("AddVectoredExceptionHandler");
    if (addVehTarget && hookedAddVectoredExceptionHandler_) {
        MH_DisableHook(addVehTarget);
        MH_RemoveHook(addVehTarget);
        hookedAddVectoredExceptionHandler_ = false;
    }

    void* setUnhandledTarget = KernelApiAddress("SetUnhandledExceptionFilter");
    if (setUnhandledTarget && hookedSetUnhandledExceptionFilter_) {
        MH_DisableHook(setUnhandledTarget);
        MH_RemoveHook(setUnhandledTarget);
        hookedSetUnhandledExceptionFilter_ = false;
    }

    gOriginalAddVectoredExceptionHandler = nullptr;
    gOriginalSetUnhandledExceptionFilter = nullptr;
    minHookReady_ = false;
    CrashGuard::Instance().SetEnabled(false);
    LogInfo("SEMOD_EX CrashDetector disabled.");
}

bool CrashDetector::IsInstalled() const noexcept {
    return installed_.load(std::memory_order_acquire);
}

bool& CrashDetector::GetInsideSafeCallFlag() noexcept {
    return gInsideSafeCall;
}

CrashDetector::SafeState CrashDetector::SaveSafeState() noexcept {
    return {gInsideSafeCall, gSafeCallOriginal, gSafeCallScope, gCurrentUFunctionName};
}

void CrashDetector::RestoreSafeState(SafeState state) noexcept {
    gInsideSafeCall = state.inside;
    gSafeCallOriginal = state.original;
    gSafeCallScope = state.scope;
    gCurrentUFunctionName = state.function;
}

void CrashDetector::SetCurrentUFunctionName(const char* name) noexcept {
    CopyThreadText(
        gOwnedUFunctionName,
        sizeof(gOwnedUFunctionName),
        name && *name ? name : "Unknown");
    gCurrentUFunctionName = gOwnedUFunctionName;
}

void CrashDetector::SetCurrentUFunctionNameBorrowed(const char* name) noexcept {
    gCurrentUFunctionName = name && *name ? name : "Unknown";
}

const char* CrashDetector::GetCurrentUFunctionName() const noexcept {
    return gCurrentUFunctionName && *gCurrentUFunctionName
        ? gCurrentUFunctionName
        : "Unknown";
}

void CrashDetector::SetSafeCallScope(
    const char* scope,
    bool originalProcessEvent) noexcept {
    gSafeCallScope = scope && *scope ? scope : "ProcessEvent";
    gSafeCallOriginal = originalProcessEvent;
}

bool CrashDetector::LogCrashFromSEH(EXCEPTION_POINTERS* info) noexcept {
    CrashGuard::CaptureFilter(info);
    const CrashGuard::Snapshot snapshot = CrashGuard::ConsumeThreadSnapshot();

    // Protection remains active for every SEMOD_EX Safe* call. Only duplicate
    // diagnostics are coalesced. The old V4 implementation wrote a full symbol
    // stack, file and clipboard entry for the same stale runtime instruction on
    // every ProcessEvent, which made innocent InputAxis/UMG/CameraShake names
    // appear to be crashing continuously and could itself stall the game.
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    const std::uintptr_t previousInstruction =
        lastReportedInstruction_.load(std::memory_order_relaxed);
    const DWORD previousCode =
        lastReportedCode_.load(std::memory_order_relaxed);
    const std::uint64_t previousTick =
        lastReportTickMs_.load(std::memory_order_relaxed);
    const bool duplicate = snapshot.instruction != 0 &&
        snapshot.instruction == previousInstruction &&
        snapshot.code == previousCode && previousTick != 0 &&
        nowMs >= previousTick && nowMs - previousTick < 2000;
    if (duplicate) {
        suppressedDuplicateCount_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    lastReportedInstruction_.store(snapshot.instruction, std::memory_order_relaxed);
    lastReportedCode_.store(snapshot.code, std::memory_order_relaxed);
    lastReportTickMs_.store(nowMs, std::memory_order_relaxed);
    const std::uint32_t suppressed =
        suppressedDuplicateCount_.exchange(0, std::memory_order_relaxed);
    if (suppressed != 0) {
        LogWarning(
            "CrashDetector coalesced %u repeated fault reports from the previous instruction.",
            static_cast<unsigned int>(suppressed));
    }

    (void)CrashGuard::Instance().WriteReportNamed(
        GetCurrentUFunctionName(),
        gSafeCallOriginal,
        snapshot,
        gSafeCallScope);
    return true;
}

void CrashDetector::LogCppException(
    const char* scope,
    bool originalProcessEvent) noexcept {
    CrashGuard::Snapshot snapshot{};
    snapshot.code = 0xE06D7363UL;
    (void)CrashGuard::Instance().WriteReportNamed(
        GetCurrentUFunctionName(),
        originalProcessEvent,
        snapshot,
        scope && *scope ? scope : "C++ exception");
}

PVOID WINAPI CrashDetector::HookedAddVectoredExceptionHandler(
    ULONG first,
    PVECTORED_EXCEPTION_HANDLER handler) {
    if (!gOriginalAddVectoredExceptionHandler) return nullptr;

    HMODULE caller = nullptr;
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(_ReturnAddress()),
        &caller);
    if (handler && IsLikelyUeOrGameModule(caller) && !gUe4VehHookCreated) {
        const MH_STATUS createStatus = MH_CreateHook(
            reinterpret_cast<LPVOID>(handler),
            reinterpret_cast<LPVOID>(&CrashDetector::HookedUe4Veh),
            reinterpret_cast<LPVOID*>(&gOriginalUe4Veh));
        if (IsOkOrAlreadyCreated(createStatus)) {
            const MH_STATUS enableStatus = MH_EnableHook(
                reinterpret_cast<LPVOID>(handler));
            if (IsOkOrAlreadyEnabled(enableStatus)) {
                gUe4VehTarget = reinterpret_cast<void*>(handler);
                gUe4VehHookCreated = true;
                LogInfo(
                    "CrashDetector hooked UE/Game VEH from %s: handler=%p.",
                    ModuleFileNameOnly(caller).c_str(),
                    reinterpret_cast<void*>(handler));
            } else {
                LogError("CrashDetector UE VEH enable failed: %s",
                    MH_StatusToString(enableStatus));
            }
        } else {
            LogError("CrashDetector UE VEH create failed: %s",
                MH_StatusToString(createStatus));
        }
    }

    // Never return a fake handle. Preserve the real OS VEH registration and
    // RemoveVectoredExceptionHandler contract exactly as SEMOD_EX does.
    return gOriginalAddVectoredExceptionHandler(first, handler);
}

LONG WINAPI CrashDetector::HookedUe4Veh(EXCEPTION_POINTERS* info) {
    if (RecoverPlayerViewQuery(info)) return EXCEPTION_CONTINUE_EXECUTION;
    // While FunctionHook is inside an explicit Safe* call, UE's VEH must not
    // consume/terminate the exception. Let Windows continue searching so the
    // nearest local __except receives it. Outside those regions UE keeps its
    // original behavior through the MinHook trampoline.
    if (GetInsideSafeCallFlag()) return EXCEPTION_CONTINUE_SEARCH;
    return gOriginalUe4Veh
        ? gOriginalUe4Veh(info)
        : EXCEPTION_CONTINUE_SEARCH;
}

LPTOP_LEVEL_EXCEPTION_FILTER WINAPI
CrashDetector::HookedSetUnhandledExceptionFilter(
    LPTOP_LEVEL_EXCEPTION_FILTER) {
    // SEMOD_EX deliberately blocks late UE replacement. Do not call the API
    // again here or the hook recurses.
    return nullptr;
}

} // namespace semod
