#include "FunctionHook.h"
#include "NativeCallStatus.h"
#include "EngineStringCopy.h"
#include "FunctionNameIdentity.h"
#include "ScriptVmTargetResolver.h"
#include "ScriptVmEntryChain.h"
#include "ScriptVmHookLifecycle.h"
#include "NativeExecBinding.h"
#include <Psapi.h>

#include "Console.h"
#include "CrashDetector.h"
#include "DebugFunctionRegistry.h"
#include "GameThreadDispatcher.h"
#include "NativeRuntime.h"
#include "VestLightGuard.h"
#include "MinHook.h"
#include "Modules.h"

#include "CoreUObject_classes.hpp"
#include "BPFL_ChatUtilities_classes.hpp"
#include "MP_GameMode_classes.hpp"
#include "MP_PlayerController_classes.hpp"
#include "MP_PS_classes.hpp"
#include "MP_PS_parameters.hpp"
#include "BPCharacter_Demo_classes.hpp"
#include "Engine_classes.hpp"
#include "SmoothSyncPlugin_classes.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace semod {
namespace {

std::mutex gHookMutex;
std::atomic<ProcessEventFunction> gOriginalProcessEvent{nullptr};
std::atomic<void*> gProcessEventTarget{nullptr};
std::atomic<bool> gHookCreated{false};
std::atomic<bool> gHookEnabled{false};
std::atomic<bool> gDispatchWakeRequested{false};
std::atomic<bool> gRuntimeWakeRequested{false};
std::atomic<bool> gRuntimeWakeStop{false};
std::atomic<bool> gServerMovementBlockEnabled{false};
std::atomic<std::uint64_t> gServerMovementBlockedCount{0};
std::atomic<SDK::UFunction*> gClientAckGoodMoveFunction{nullptr};
std::atomic<std::uint64_t> gPackedMoveResponseDecodeFailures{0};
std::atomic<std::uint64_t> gPackedMoveResponseSyntheticAckFailures{0};
std::atomic<std::uint64_t> gServerMovementReassertCount{0};
std::atomic<std::uint64_t> gServerMovementReassertFailures{0};
std::atomic<bool> gLobbyFreezeProtectionEnabled{false};
std::atomic<std::uint64_t> gLobbyFreezeBlockedCount{0};
std::atomic<SDK::UFunction*> gSmoothSyncTeleportFunction{nullptr};
std::atomic<SDK::UFunction*> gActorGetComponentByClassFunction{nullptr};

// Anti-lag Blueprint VM hook. It is created lazily and enabled only while
// "防止自己和房员卡顿" is on, so disabled users pay zero local-script hook tax.
std::atomic<ProcessLocalScriptFunction_t> gOriginalProcessLocalScriptFunction{nullptr};
std::atomic<void*> gProcessLocalScriptFunctionTarget{nullptr};
std::atomic<bool> gLocalScriptHookCreated{false};
std::atomic<bool> gLocalScriptHookEnabled{false};
std::atomic<bool> gAntiLagSharedEnabled{false};
std::atomic<bool> gAntiLagSelfEnabled{false};
std::atomic<std::uint64_t> gAntiLagNormalBlockedCount{0};
std::atomic<std::uint64_t> gAntiLagLocalBlockedCount{0};
std::atomic<std::uint64_t> gAntiLagCensorBypassCount{0};
std::atomic<std::int32_t> gProfanityTableComparisonIndex{-1};
std::atomic<std::uint32_t> gProfanityTableNumber{0};
std::atomic<std::int32_t> gProfanityDefaultTableComparisonIndex{-1};
std::atomic<std::uint32_t> gProfanityDefaultTableNumber{0};
std::atomic<SDK::UClass*> gChatUtilitiesClass{nullptr};
std::atomic<SDK::UClass*> gMpGameModeClass{nullptr};
std::atomic<SDK::UClass*> gMpPlayerControllerClass{nullptr};
std::atomic<SDK::UClass*> gStringTableLibraryClass{nullptr};

// Debug-only Blueprint VM hook.  Unlike ProcessEvent this observes the
// UFunction::Invoke -> ExecFunction(ProcessInternal) path, so local Blueprint
// calls made from bytecode are visible to the Debug recorder/block-list too.
std::atomic<ProcessInternalFunction_t> gOriginalProcessInternal{nullptr};
std::atomic<void*> gProcessInternalTarget{nullptr};
std::atomic<bool> gProcessInternalHookCreated{false};
std::atomic<bool> gProcessInternalHookEnabled{false};
std::atomic<bool> gDebugBlueprintVmEnabled{false};
using SkipScriptFunction_t = void(__fastcall*)(SDK::UObject*, FFrame*, void*, SDK::UFunction*);
std::atomic<SkipScriptFunction_t> gSkipScriptFunction{nullptr};

// Native UFunction execution is not guaranteed to travel through
// UObject::ProcessEvent.  Keep a fixed, lock-free lookup table for the
// incrementally installed ExecFunction wrappers.  The table is deliberately
// bounded: it covers the reflected functions loaded by the game while
// avoiding unordered_map/allocator work in the native execution hot path.
constexpr std::size_t kNativeExecSlotCount = 1u << 16;
struct NativeExecSlot final {
    std::atomic<SDK::UFunction*> function{nullptr};
    std::atomic<NativeExecFunction_t> original{nullptr};
};
std::array<NativeExecSlot, kNativeExecSlotCount> gNativeExecSlots{};
script_vm::NativeExecBindings gNativeExecBindings;
std::atomic<std::uint32_t> gNativeExecScanCursor{0};
std::atomic<bool> gNativeExecPumpRequested{false};
std::atomic<bool> gNativeExecRestoreRequested{false};
std::atomic<std::uint64_t> gNativeExecNextPumpMs{0};
std::atomic<std::uint32_t> gNativeExecPatchedCount{0};
// A native Exec thunk can still be entered by a thread which fetched the old
// function pointer immediately before the game-thread restore pass. Keep the
// slot table published until the restore boundary has completed so that such
// a late entry can still resolve and call the original function.
std::atomic<bool> gNativeExecRestoring{false};
std::atomic<std::uint32_t> gNativeExecActiveThunks{0};

thread_local SDK::UFunction* gCurrentProcessEventFunction = nullptr;
thread_local bool gProcessEventRegistryPending = false;
thread_local FFrame* gCurrentLocalScriptFrame = nullptr;


thread_local FFrame* gCurrentInternalRegistryFrame = nullptr;
thread_local bool gInsideLocalRegistry = false, gInsideInternalRegistry = false;
thread_local bool gInsideNativeRegistry = false, gInsideLocalAntiLag = false;
struct HookThreadCheckpoint {
    SDK::UFunction* function;
    bool pending;
    FFrame* local;
    FFrame* internal;
    bool localRegistry, internalRegistry, nativeRegistry, antiLag;
    CrashDetector::SafeState safe;
};
HookThreadCheckpoint SaveHookThreadState() noexcept {
    return {gCurrentProcessEventFunction, gProcessEventRegistryPending,
        gCurrentLocalScriptFrame, gCurrentInternalRegistryFrame,
        gInsideLocalRegistry, gInsideInternalRegistry, gInsideNativeRegistry,
        gInsideLocalAntiLag, CrashDetector::SaveSafeState()};
}
void RestoreHookThreadState(const HookThreadCheckpoint& state) noexcept {
    gCurrentProcessEventFunction = state.function;
    gProcessEventRegistryPending = state.pending;
    gCurrentLocalScriptFrame = state.local;
    gCurrentInternalRegistryFrame = state.internal;
    gInsideLocalRegistry = state.localRegistry;
    gInsideInternalRegistry = state.internalRegistry;
    gInsideNativeRegistry = state.nativeRegistry;
    gInsideLocalAntiLag = state.antiLag;
    CrashDetector::RestoreSafeState(state.safe);
}

void NativeExecFunctionThunkBound(void* context, void* stack, void* result, NativeExecSlot* slot) noexcept;
NativeExecFunction_t NativeExecThunkFor(const NativeExecSlot& slot) noexcept {
    return reinterpret_cast<NativeExecFunction_t>(gNativeExecBindings.At(static_cast<std::size_t>(&slot - gNativeExecSlots.data())));
}
void RestoreNativeExecSlots() noexcept;
void PumpNativeExecHooksOnGameThread(std::uint32_t budget) noexcept;

HANDLE gRuntimeWakeThread = nullptr;

DWORD WINAPI RuntimeWakeThreadMain(LPVOID) noexcept {
    std::uint64_t lastArmMs = 0;
    while (!gRuntimeWakeStop.load(std::memory_order_acquire)) {
        GameThreadDispatcher& dispatcher = GameThreadDispatcher::Instance();
        const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
        // The dispatcher publishes a value-only next-due timestamp. Rearm
        // deferred script work here, without polling UObjects or busy waking
        // ProcessEvent while an owner's next slot is still in the future.
        if (gHookEnabled.load(std::memory_order_acquire) && dispatcher.HasPendingTasks())
            FunctionHook::RequestDispatchWake();
        // The worker touches atomics only. UObject/UWorld access remains on the
        // validated game-thread ProcessEvent callback. An unbound/travelling
        // world retries at 25 ms; a bound high-frequency controller can wake at
        // 100 Hz without sleeping or waiting inside the render thread.
        const std::uint64_t minimumArmGap =
            dispatcher.HasRuntimeBinding() ? 8u : 25u;
        if (gHookEnabled.load(std::memory_order_acquire) &&
            dispatcher.NeedsRuntimePump() &&
            (lastArmMs == 0 || nowMs < lastArmMs ||
             nowMs - lastArmMs >= minimumArmGap)) {
            bool expected = false;
            if (gRuntimeWakeRequested.compare_exchange_strong(
                    expected, true, std::memory_order_acq_rel)) {
                lastArmMs = nowMs;
            }
        }
        Sleep(2);
    }
    return 0;
}

bool StartRuntimeWakeThread(std::string* error) noexcept {
    if (gRuntimeWakeThread) return true;
    gRuntimeWakeStop.store(false, std::memory_order_release);
    HANDLE thread = CreateThread(
        nullptr, 0, RuntimeWakeThreadMain, nullptr, 0, nullptr);
    if (!thread) {
        if (error) *error = "runtime_wake_thread_create_failed";
        return false;
    }
    gRuntimeWakeThread = thread;
    return true;
}

void StopRuntimeWakeThread() noexcept {
    gRuntimeWakeStop.store(true, std::memory_order_release);
    HANDLE thread = gRuntimeWakeThread;
    gRuntimeWakeThread = nullptr;
    if (thread) {
        WaitForSingleObject(thread, 1000);
        CloseHandle(thread);
    }
    gRuntimeWakeRequested.store(false, std::memory_order_release);
}

struct CachedFunctionInfo final {
    FunctionNameIdentity identity;
    std::string fullName;
    std::string shortName;
    std::uint32_t flags = FunctionEventNone;
};

std::uint32_t ClassifyFunctionName(const char* name) noexcept {
    if (!name || !*name) return FunctionEventNone;

    std::uint32_t flags = FunctionEventNone;
    if (std::strcmp(name, "ReceiveTick") == 0) {
        flags |= FunctionEventReceiveTick | FunctionEventRuntimeCandidate;
        return flags;
    }
    if (std::strcmp(name, "ReceiveBeginPlay") == 0) {
        flags |= FunctionEventRuntimeCandidate | FunctionEventWorldLifecycle | FunctionEventBeginPlay;
        return flags;
    }
    if (std::strcmp(name, "OnPreLoadMap") == 0 ||
        std::strcmp(name, "ResetLevel") == 0 ||
        std::strcmp(name, "HandleSeamlessTravelStart") == 0 ||
        std::strcmp(name, "ClientTravel") == 0 ||
        std::strcmp(name, "ClientTravelInternal") == 0 ||
        std::strcmp(name, "LocalTravel") == 0 ||
        std::strcmp(name, "ServerTravel") == 0 ||
        std::strcmp(name, "ServerTravel_ToGameplayMap") == 0 ||
        std::strcmp(name, "OnPlayerTravel") == 0 ||
        std::strcmp(name, "Create_MapTravel_LoadingScreen") == 0 ||
        std::strcmp(name, "OC_Create_MapTravel_Loadingscreen") == 0) {
        flags |= FunctionEventRuntimeCandidate | FunctionEventWorldLifecycle;
        return flags;
    }
    if (std::strcmp(name, "BlueprintUpdateCamera") == 0 ||
        std::strcmp(name, "ReceiveUpdateCamera") == 0) {
        flags |= FunctionEventRuntimeCandidate | FunctionEventCameraFrame;
        return flags;
    }
    // Owning-client movement corrections / authoritative location updates.
    // These names are cached once per UFunction by ResolveFunctionFlagsFast;
    // the enabled feature therefore performs no string work per call.
    if (std::strcmp(name, "ClientMoveResponsePacked") == 0) {
        flags |= FunctionEventServerMovementUpdate |
                 FunctionEventServerMovementPackedResponse;
    } else if (std::strcmp(name, "ClientAdjustPosition") == 0 ||
               std::strcmp(name, "ClientVeryShortAdjustPosition") == 0 ||
               std::strcmp(name, "ClientAdjustRootMotionPosition") == 0 ||
               std::strcmp(name, "ClientAdjustRootMotionSourcePosition") == 0 ||
               std::strcmp(name, "ClientSetLocation") == 0) {
        flags |= FunctionEventServerMovementUpdate;
    }
    if (std::strcmp(name, "OnRep_ReplicatedMovement") == 0 ||
        std::strcmp(name, "OnRep_ReplicatedBasedMovement") == 0) {
        flags |= FunctionEventServerMovementUpdate |
                 FunctionEventServerMovementRepNotify;
    }
    if (std::strcmp(name, "ServerSendsTransformToEveryone") == 0 ||
        std::strcmp(name, "SmoothSyncTeleportServerToClients") == 0) {
        flags |= FunctionEventServerMovementUpdate |
                 FunctionEventServerMovementSmoothSync;
    }

    if (std::strcmp(name, "SaveInventory") == 0) {
        flags |= FunctionEventLobbyFreezeCandidate |
                 FunctionEventLobbyFreezeSaveInventory;
    } else if (std::strcmp(name, "DropAll") == 0) {
        flags |= FunctionEventLobbyFreezeCandidate |
                 FunctionEventLobbyFreezeDropAll;
    }

    if (std::strcmp(name, "CensorProfanity") == 0) {
        flags |= FunctionEventAntiLagCandidate |
                 FunctionEventAntiLagCensorProfanity;
    } else if (std::strcmp(name, "OnPlayerDestroyed") == 0 ||
               std::strcmp(name, "UpdateAllScoreboards") == 0 ||
               std::strcmp(name, "UpdateScoreboard") == 0) {
        flags |= FunctionEventAntiLagCandidate;
    } else if (std::strcmp(name, "GetKeysFromStringTable") == 0) {
        flags |= FunctionEventAntiLagStringTableKeys;
    }
    // Drive-specific hooks are dormant unless NativeRuntime has at least one
    // managed vehicle. Keep them out of FunctionEventRuntimeCandidate so the
    // ubiquitous Character.ServerMove RPCs cost only this cached flag check
    // when the feature is not in use.
    if (std::strcmp(name, "OnActorUsed") == 0 ||
        std::strcmp(name, "StartCar") == 0 ||
        std::strcmp(name, "OpenDoors") == 0 ||
        std::strcmp(name, "CloseDoors") == 0 ||
        std::strcmp(name, "OnRep_Closed") == 0 ||
        std::strcmp(name, "Move") == 0 ||
        std::strcmp(name, "GetPath") == 0 ||
        std::strcmp(name, "MC_Brake") == 0 ||
        std::strcmp(name, "MoveTruck__UpdateFunc") == 0 ||
        std::strcmp(name, "MoveTruck__FinishedFunc") == 0 ||
        std::strcmp(name, "ServerMove") == 0 ||
        std::strcmp(name, "ServerMoveDual") == 0 ||
        std::strcmp(name, "ServerMoveDualHybridRootMotion") == 0 ||
        std::strcmp(name, "ServerMoveDualNoBase") == 0 ||
        std::strcmp(name, "ServerMoveNoBase") == 0 ||
        std::strcmp(name, "ServerMoveOld") == 0 ||
        std::strcmp(name, "ServerMovePacked") == 0 ||
        std::strcmp(name, "Crouch") == 0 ||
        std::strcmp(name, "InpActEvt_Jump_K2Node_InputActionEvent_6") == 0 ||
        std::strcmp(name, "InpActEvt_Jump_K2Node_InputActionEvent_7") == 0 ||
        std::strcmp(name, "CheckJumpMovementInput") == 0 ||
        std::strcmp(name, "CheckStopJumpMovementInput") == 0 ||
        std::strcmp(name, "CanJumpInternal") == 0 ||
        std::strcmp(name, "Jump") == 0 ||
        std::strcmp(name, "StopJumping") == 0 ||
        std::strcmp(name, "InpAxisEvt_MoveForward_K2Node_InputAxisEvent_181") == 0 ||
        std::strcmp(name, "InpAxisEvt_MoveRight_K2Node_InputAxisEvent_192") == 0 ||
        std::strcmp(name, "PlayFromStart") == 0 ||
        std::strcmp(name, "Play") == 0 ||
        std::strcmp(name, "Reverse") == 0) {
        flags |= FunctionEventDrive;
    }
    // BP_FindSessionFlow is used only for the short game-owned EOS join
    // handoff. Mark its async callbacks as runtime candidates so the global
    // ProcessEvent hot-path filter cannot discard the live FBlueprintSessionResult.
    if (std::strcmp(name, "OnSuccess_C619554E4A736403075EDF9C053CCDC1") == 0 ||
        std::strcmp(name, "OnFailure_C619554E4A736403075EDF9C053CCDC1") == 0) {
        flags |= FunctionEventRuntimeCandidate;
    }

    if (std::strcmp(name, "UserConstructionScript") == 0 ||
        std::strcmp(name, "SR_Update_Chat") == 0 ||
        std::strcmp(name, "OC_Update_Chat") == 0 ||
        std::strcmp(name, "SpawnEquipItem_SERVER") == 0 ||
        std::strcmp(name, "StartClimbingBot_SERVER") == 0 ||
        std::strcmp(name, "StartPushingActor_SERVER") == 0 ||
        std::strcmp(name, "ReceiveUnpossessed") == 0) {
        flags |= FunctionEventRuntimeCandidate;
    }
    return flags;
}

std::uint32_t ResolveFunctionFlagsFast(SDK::UFunction* function) noexcept {
    if (!function) return FunctionEventNone;
    struct Entry final {
        std::int32_t comparisonIndex = -1;
        std::uint32_t number = 0;
        std::uint32_t flags = FunctionEventNone;
        bool valid = false;
    };
    thread_local std::array<Entry, 16384> cache{};
    const SDK::FName name = function->Name;
    const std::uint32_t hash =
        (static_cast<std::uint32_t>(name.ComparisonIndex) * 2654435761u) ^
        (name.Number * 2246822519u);
    Entry& entry = cache[hash & (cache.size() - 1u)];
    if (entry.valid && entry.comparisonIndex == name.ComparisonIndex &&
        entry.number == name.Number) {
        return entry.flags;
    }
    const std::string shortName = function->GetName();
    entry.comparisonIndex = name.ComparisonIndex;
    entry.number = name.Number;
    entry.flags = ClassifyFunctionName(shortName.c_str());
    entry.valid = true;
    return entry.flags;
}

// Keep stable storage for nested ProcessEvent calls, but avoid hashing the map
// for the common hot set. The small direct cache points at unordered_map nodes;
// unordered_map references remain valid when it rehashes.
const CachedFunctionInfo& ResolveFunctionInfo(SDK::UFunction* function) {
    struct HotEntry final {
        SDK::UFunction* function = nullptr;
        const CachedFunctionInfo* info = nullptr;
    };

    thread_local std::unordered_map<SDK::UFunction*, CachedFunctionInfo> cache;
    thread_local std::array<HotEntry, 1024> hot{};
    thread_local bool reserved = false;
    if (!reserved) {
        cache.reserve(2048);
        reserved = true;
    }

    const std::uintptr_t key = reinterpret_cast<std::uintptr_t>(function);
    HotEntry& fast = hot[(key >> 4U) & (hot.size() - 1U)];
    const auto identity=ReadFunctionNameIdentity(function);
    if (fast.function == function && fast.info && fast.info->identity==identity) return *fast.info;

    auto found = cache.find(function);
    if (found == cache.end() || found->second.identity!=identity) {
        CachedFunctionInfo info{};info.identity=identity;
        info.fullName = function ? function->GetFullName() : std::string("Unknown");
        const std::size_t separator = info.fullName.find_last_of('.');
        info.shortName = separator == std::string::npos
            ? info.fullName
            : info.fullName.substr(separator + 1);
        if (info.shortName.empty() && function) info.shortName = function->GetName();
        info.flags = ClassifyFunctionName(info.shortName.c_str());
        found = cache.insert_or_assign(function, std::move(info)).first;
    }

    fast.function = function;
    fast.info = &found->second;
    return found->second;
}

struct ProcessEventHookData final {
    const SDK::UObject* Context = nullptr;
    SDK::UFunction* Function = nullptr;
    void* Parms = nullptr;
    bool Cancel = false;
    bool RunPostHook = false;
    bool OriginalSucceeded = false;
    SDK::UWorld* PostWorld = nullptr;
    const char* FunctionFullName = nullptr;
    const char* FunctionName = nullptr;
    const char* PreviousFunctionName = nullptr;
    std::uint32_t FunctionFlags = FunctionEventNone;
    DWORD HookExceptionCode = 0;
    DWORD OriginalExceptionCode = 0;
    DWORD PostExceptionCode = 0;
};

void CopyError(std::string* error, const char* prefix, MH_STATUS status) {
    if (!error) return;
    *error = std::string(prefix) + MH_StatusToString(status);
}

// Exact SEMOD_EX behavior: log from the SEH filter before stack unwind.
LONG WINAPI SafeCallFilter(EXCEPTION_POINTERS* exceptionInfo) noexcept {
    if (exceptionInfo &&
        CrashDetecter::Get().LogCrashFromSEH(exceptionInfo)) {
        MessageBeep(MB_ICONHAND);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// An inner VM/Exec fault cannot return to an outer interpreter whose argument
// expression is only partly consumed. Let the active enclosing engine boundary
// unwind it. Every hook entry has a SEH finally for TLS/counter restoration.
LONG WINAPI OriginalCallFilter(EXCEPTION_POINTERS* info, CrashDetector::SafeState enclosing) noexcept {
    if (enclosing.inside && enclosing.original && info && info->ExceptionRecord) {
        switch (info->ExceptionRecord->ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: case EXCEPTION_DATATYPE_MISALIGNMENT:
            return EXCEPTION_CONTINUE_SEARCH;
        default: break; // Preserve existing C++ exception containment.
        }
    }
    return SafeCallFilter(info);
}

// Keep the original SEMOD_EX Safe* boundaries thin. No std::string, locks,
// C++ try helper, world scan or scheduler logic is allowed in these functions.
bool SafeCallProcessEvent(
    ProcessEventFunction originalFunc,
    const SDK::UObject* context,
    SDK::UFunction* function,
    void* parms,
    DWORD* exceptionCode) noexcept {
    if (!originalFunc || !exceptionCode) return false;

    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope(
        "SafeCallProcessEvent / original UObject::ProcessEvent", true);

    __try {
        __try {
            originalFunc(context, function, parms);
            *exceptionCode = 0;
            return true;
        } __except (OriginalCallFilter(GetExceptionInformation(), previousSafeState)) {
            *exceptionCode = GetExceptionCode();
            ++gNativeCallFailureSequence;
            return false;
        }
    } __finally {
        CrashDetecter::RestoreSafeState(previousSafeState);
    }
}

bool SafeRunModuleHook(FunctionEvent* event) noexcept {
    if (!event) return false;

    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope(
        "SafeRunModuleHook / Modules::OnFunctionHook", false);

    __try {
        Modules::OnFunctionHook(event);
        event->moduleExceptionCode = 0;
        CrashDetecter::RestoreSafeState(previousSafeState);
        return true;
    } __except (SafeCallFilter(GetExceptionInformation())) {
        event->moduleExceptionCode = GetExceptionCode();
        event->cancel = true;
        CrashDetecter::RestoreSafeState(previousSafeState);
        return false;
    }
}

void UnsafeRunProcessEventHook(ProcessEventHookData* data) {
    if (!data || !data->Context || !data->Function) {
        CrashDetecter::Get().SetCurrentUFunctionName("Unknown");
        if (data) data->Cancel = false;
        return;
    }

    const CachedFunctionInfo& info = ResolveFunctionInfo(data->Function);
    data->FunctionFullName = info.fullName.c_str();
    data->FunctionName = info.shortName.c_str();
    if (data->FunctionFlags == FunctionEventNone) {
        data->FunctionFlags = info.flags;
    }
    data->PreviousFunctionName = CrashDetecter::Get().GetCurrentUFunctionName();
    CrashDetecter::Get().SetCurrentUFunctionNameBorrowed(data->FunctionFullName);

    FunctionEvent event{};
    event.context = data->Context;
    event.function = data->Function;
    event.params = data->Parms;
    event.original = gOriginalProcessEvent.load(std::memory_order_relaxed);
    event.functionFullName = data->FunctionFullName;
    event.functionName = data->FunctionName;
    event.functionFlags = data->FunctionFlags;

    if (!SafeRunModuleHook(&event)) event.cancel = true;

    data->Cancel = event.cancel;
    data->RunPostHook = event.runPostHook;
    data->PostWorld = event.postWorld;
    data->HookExceptionCode = event.moduleExceptionCode;
}

bool SafeRunPostProcessEventHook(ProcessEventHookData* data) noexcept {
    if (!data || !data->RunPostHook) return true;

    FunctionEvent event{};
    event.context = data->Context;
    event.function = data->Function;
    event.params = data->Parms;
    event.original = gOriginalProcessEvent.load(std::memory_order_relaxed);
    event.functionFullName = data->FunctionFullName;
    event.functionName = data->FunctionName;
    event.functionFlags = data->FunctionFlags;
    event.postWorld = data->PostWorld;
    event.runPostHook = true;
    event.originalSucceeded = data->OriginalSucceeded;

    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope("SafeRunPostProcessEventHook", false);

    __try {
        Modules::OnPostFunctionHook(&event);
        data->PostExceptionCode = 0;
        CrashDetecter::RestoreSafeState(previousSafeState);
        return true;
    } __except (SafeCallFilter(GetExceptionInformation())) {
        data->PostExceptionCode = GetExceptionCode();
        CrashDetecter::RestoreSafeState(previousSafeState);
        return false;
    }
}

} // namespace

bool FunctionHook::Initialize(
    void* processEventTarget,
    std::string* error) noexcept {
    if (!processEventTarget) {
        if (error) *error = "process_event_target_missing";
        return false;
    }

    std::lock_guard<std::mutex> lock(gHookMutex);
    void* previousTarget = gProcessEventTarget.load(std::memory_order_acquire);
    if (gHookCreated.load(std::memory_order_acquire) &&
        previousTarget == processEventTarget &&
        gOriginalProcessEvent.load(std::memory_order_acquire)) {
        return true;
    }

    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) {
        CopyError(error, "minhook_initialize_failed: ", initialized);
        return false;
    }

    if (gHookCreated.load(std::memory_order_acquire) && previousTarget) {
        if (gHookEnabled.load(std::memory_order_acquire)) {
            MH_DisableHook(previousTarget);
        }
        MH_RemoveHook(previousTarget);
        gHookCreated.store(false, std::memory_order_release);
        gHookEnabled.store(false, std::memory_order_release);
        gOriginalProcessEvent.store(nullptr, std::memory_order_release);
        gProcessEventTarget.store(nullptr, std::memory_order_release);
    }

    ProcessEventFunction trampoline = nullptr;
    MH_STATUS status = MH_CreateHook(
        processEventTarget,
        reinterpret_cast<LPVOID>(&FunctionHook::hkProcessEvent),
        reinterpret_cast<LPVOID*>(&trampoline));
    if (status == MH_ERROR_ALREADY_CREATED) {
        MH_DisableHook(processEventTarget);
        MH_RemoveHook(processEventTarget);
        status = MH_CreateHook(
            processEventTarget,
            reinterpret_cast<LPVOID>(&FunctionHook::hkProcessEvent),
            reinterpret_cast<LPVOID*>(&trampoline));
    }
    if (status != MH_OK || !trampoline) {
        CopyError(error, "process_event_hook_create_failed: ", status);
        return false;
    }

    gOriginalProcessEvent.store(trampoline, std::memory_order_release);
    gProcessEventTarget.store(processEventTarget, std::memory_order_release);
    gHookCreated.store(true, std::memory_order_release);
    gHookEnabled.store(false, std::memory_order_release);

    LogInfo(
        "SEMOD_EX FunctionHook created: target=%p, detour=%p, original=%p.",
        processEventTarget,
        reinterpret_cast<void*>(&FunctionHook::hkProcessEvent),
        reinterpret_cast<void*>(trampoline));
    return true;
}

bool FunctionHook::Enable(std::string* error) noexcept {
    std::lock_guard<std::mutex> lock(gHookMutex);
    void* target = gProcessEventTarget.load(std::memory_order_acquire);
    if (!gHookCreated.load(std::memory_order_acquire) ||
        !target ||
        !gOriginalProcessEvent.load(std::memory_order_acquire)) {
        if (error) *error = "process_event_hook_not_created";
        return false;
    }
    if (gHookEnabled.load(std::memory_order_acquire)) return true;

    const MH_STATUS status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        CopyError(error, "process_event_hook_enable_failed: ", status);
        return false;
    }

    gHookEnabled.store(true, std::memory_order_release);
    if (!StartRuntimeWakeThread(error)) {
        gHookEnabled.store(false, std::memory_order_release);
        MH_DisableHook(target);
        return false;
    }
    LogInfo(
        "SEMOD_EX FunctionHook ENABLED: target=%p, original=%p, SafeRunModuleHook/SafeCallProcessEvent active for every UFunction.",
        target,
        reinterpret_cast<void*>(
            gOriginalProcessEvent.load(std::memory_order_acquire)));
    return true;
}

void FunctionHook::Shutdown() noexcept {
    StopRuntimeWakeThread();
    std::lock_guard<std::mutex> lock(gHookMutex);

    gNativeExecPumpRequested.store(false, std::memory_order_release);
    gNativeExecRestoreRequested.store(true, std::memory_order_release);
    RestoreNativeExecSlots();

    gAntiLagSharedEnabled.store(false, std::memory_order_release);
    gAntiLagSelfEnabled.store(false, std::memory_order_release);
    void* localTarget = gProcessLocalScriptFunctionTarget.load(
        std::memory_order_acquire);
    if (localTarget && gLocalScriptHookEnabled.load(std::memory_order_acquire)) {
        MH_DisableHook(localTarget);
    }
    if (localTarget && gLocalScriptHookCreated.load(std::memory_order_acquire)) {
        MH_RemoveHook(localTarget);
    }
    gLocalScriptHookEnabled.store(false, std::memory_order_release);
    gLocalScriptHookCreated.store(false, std::memory_order_release);
    gOriginalProcessLocalScriptFunction.store(nullptr, std::memory_order_release);
    gProcessLocalScriptFunctionTarget.store(nullptr, std::memory_order_release);
    gChatUtilitiesClass.store(nullptr, std::memory_order_release);
    gMpGameModeClass.store(nullptr, std::memory_order_release);
    gMpPlayerControllerClass.store(nullptr, std::memory_order_release);
    gStringTableLibraryClass.store(nullptr, std::memory_order_release);
    gProfanityTableComparisonIndex.store(-1, std::memory_order_release);
    gProfanityTableNumber.store(0, std::memory_order_release);
    gProfanityDefaultTableComparisonIndex.store(-1, std::memory_order_release);
    gProfanityDefaultTableNumber.store(0, std::memory_order_release);

    gDebugBlueprintVmEnabled.store(false, std::memory_order_release);
    void* processInternalTarget = gProcessInternalTarget.load(std::memory_order_acquire);
    if (processInternalTarget &&
        gProcessInternalHookEnabled.load(std::memory_order_acquire)) {
        MH_DisableHook(processInternalTarget);
    }
    if (processInternalTarget &&
        gProcessInternalHookCreated.load(std::memory_order_acquire)) {
        MH_RemoveHook(processInternalTarget);
    }
    gProcessInternalHookEnabled.store(false, std::memory_order_release);
    gProcessInternalHookCreated.store(false, std::memory_order_release);
    gOriginalProcessInternal.store(nullptr, std::memory_order_release);
    gProcessInternalTarget.store(nullptr, std::memory_order_release);
    gSkipScriptFunction.store(nullptr, std::memory_order_release);

    void* target = gProcessEventTarget.load(std::memory_order_acquire);
    if (target && gHookEnabled.load(std::memory_order_acquire)) {
        MH_DisableHook(target);
    }
    if (target && gHookCreated.load(std::memory_order_acquire)) {
        MH_RemoveHook(target);
    }
    gHookEnabled.store(false, std::memory_order_release);
    gHookCreated.store(false, std::memory_order_release);
    gDispatchWakeRequested.store(false, std::memory_order_release);
    gRuntimeWakeRequested.store(false, std::memory_order_release);
    gOriginalProcessEvent.store(nullptr, std::memory_order_release);
    gProcessEventTarget.store(nullptr, std::memory_order_release);
    gServerMovementBlockEnabled.store(false, std::memory_order_release);
    gClientAckGoodMoveFunction.store(nullptr, std::memory_order_release);
    gSmoothSyncTeleportFunction.store(nullptr, std::memory_order_release);
    gActorGetComponentByClassFunction.store(nullptr, std::memory_order_release);
    // Publish an empty debug deny-list after the hook is removed. The registry
    // intentionally retains immutable snapshot storage for process lifetime so
    // an already-running detour cannot observe freed memory during shutdown.
    DebugFunctionRegistry::Instance().Shutdown();
}

bool FunctionHook::IsEnabled() noexcept {
    return gHookEnabled.load(std::memory_order_acquire) &&
           gOriginalProcessEvent.load(std::memory_order_acquire) != nullptr;
}

void* FunctionHook::Target() noexcept {
    return gProcessEventTarget.load(std::memory_order_acquire);
}

ProcessEventFunction FunctionHook::Original() noexcept {
    return gOriginalProcessEvent.load(std::memory_order_acquire);
}

void FunctionHook::RequestDispatchWake() noexcept {
    gDispatchWakeRequested.store(true, std::memory_order_release);
}

void FunctionHook::ClearDispatchWake() noexcept {
    gDispatchWakeRequested.store(false, std::memory_order_release);
}

bool FunctionHook::DispatchWakeRequested() noexcept {
    return gDispatchWakeRequested.load(std::memory_order_acquire);
}

void FunctionHook::SetServerMovementBlockEnabled(bool enabled) noexcept {
    if (enabled) {
        // Warm every exact class pointer outside the ProcessEvent detour so the
        // first incoming correction cannot pay StaticClassImpl/GObjects lookup.
        SDK::UClass* actorClass = SDK::AActor::StaticClass();
        (void)SDK::APawn::StaticClass();
        SDK::UClass* characterClass = SDK::ACharacter::StaticClass();
        (void)SDK::AController::StaticClass();
        (void)SDK::APlayerController::StaticClass();
        SDK::UClass* smoothSyncClass = SDK::USmoothSync::StaticClass();

        // Packed move responses contain both ACK and correction messages. For
        // corrections we suppress the position update but still ACK the same
        // timestamp locally so ClientPredictionData->SavedMoves is pruned just
        // like the stock correction path. Resolve this UFunction once here; no
        // name lookup/string work is allowed in the ProcessEvent hot path.
        SDK::UFunction* ackFunction = characterClass
            ? characterClass->GetFunction("Character", "ClientAckGoodMove")
            : nullptr;
        gClientAckGoodMoveFunction.store(ackFunction, std::memory_order_release);

        // SmoothSync is a second movement transport used by this game. Server
        // SetActorLocation can be forwarded by ServerSendsTransformToEveryone
        // instead of CharacterMovement. Cache the owner-side teleport helper
        // and component lookup function now so a blocked update can immediately
        // publish the client's still-current/original transform back to server.
        SDK::UFunction* smoothTeleportFunction = smoothSyncClass
            ? smoothSyncClass->GetFunction("SmoothSync", "teleport")
            : nullptr;
        gSmoothSyncTeleportFunction.store(
            smoothTeleportFunction, std::memory_order_release);
        SDK::UFunction* getComponentFunction = actorClass
            ? actorClass->GetFunction("Actor", "GetComponentByClass")
            : nullptr;
        gActorGetComponentByClassFunction.store(
            getComponentFunction, std::memory_order_release);
    } else {
        gClientAckGoodMoveFunction.store(nullptr, std::memory_order_release);
        gSmoothSyncTeleportFunction.store(nullptr, std::memory_order_release);
        gActorGetComponentByClassFunction.store(nullptr, std::memory_order_release);
    }
    gServerMovementBlockEnabled.store(enabled, std::memory_order_release);
}

bool FunctionHook::ServerMovementBlockEnabled() noexcept {
    return gServerMovementBlockEnabled.load(std::memory_order_acquire);
}

std::uint64_t FunctionHook::ServerMovementBlockedCount() noexcept {
    return gServerMovementBlockedCount.load(std::memory_order_relaxed);
}

std::uint64_t FunctionHook::ServerMovementReassertCount() noexcept {
    return gServerMovementReassertCount.load(std::memory_order_relaxed);
}

std::uint64_t FunctionHook::ServerMovementReassertFailureCount() noexcept {
    return gServerMovementReassertFailures.load(std::memory_order_relaxed);
}

void FunctionHook::SetLobbyFreezeProtectionEnabled(bool enabled) noexcept {
    if (enabled) {
        // Warm exact class singletons before the hot detour sees a matching call.
        (void)SDK::AMP_PS_C::StaticClass();
        (void)SDK::ABPCharacter_Demo_C::StaticClass();
    }
    gLobbyFreezeProtectionEnabled.store(enabled, std::memory_order_release);
}

bool FunctionHook::LobbyFreezeProtectionEnabled() noexcept {
    return gLobbyFreezeProtectionEnabled.load(std::memory_order_acquire);
}

std::uint64_t FunctionHook::LobbyFreezeBlockedCount() noexcept {
    return gLobbyFreezeBlockedCount.load(std::memory_order_relaxed);
}

namespace {
// UE4.27 FCharacterNetworkSerializationPackedBits is exactly 0x98 bytes in
// this game's Dumper-8 SDK. Its first member is
// TBitArray<TInlineAllocator<1024/32>>, followed by SavedPackageMap. The
// allocator layout is supplied by this same SDK's UnrealContainers.hpp:
// 32 inline uint32 words + secondary pointer, then NumBits/MaxBits.
// Keeping this overlay local avoids changing generated SDK files.
struct alignas(0x08) CharacterPackedBitsView final {
    UC::ContainerImpl::TInlineAllocator<32>::ForElementType<std::int32_t> Data;
    std::int32_t NumBits;
    std::int32_t MaxBits;
    SDK::UPackageMap* SavedPackageMap;
};
static_assert(sizeof(CharacterPackedBitsView) == 0x98,
              "UE4.27 packed movement response ABI changed");
static_assert(offsetof(CharacterPackedBitsView, NumBits) == 0x88,
              "UE4.27 TBitArray inline allocator ABI changed");
static_assert(offsetof(CharacterPackedBitsView, MaxBits) == 0x8C,
              "UE4.27 TBitArray inline allocator ABI changed");

struct PackedMoveResponseHeader final {
    bool AckGoodMove = false;
    float TimeStamp = 0.0f;
};

bool TryDecodePackedMoveResponseHeader(
    const void* params,
    PackedMoveResponseHeader* out) noexcept {
    if (!params || !out) return false;

    // Character_ClientMoveResponsePacked contains PackedBits at offset 0.
    const auto* packed = reinterpret_cast<const CharacterPackedBitsView*>(params);
    const std::int32_t numBits = packed->NumBits;
    const std::int32_t maxBits = packed->MaxBits;
    // Base response serialization always starts with one bAckGoodMove bit then
    // the 32-bit float timestamp. Bounds are deliberately conservative: stock
    // response payloads fit the 1024-bit inline storage in UE4.27.
    if (numBits < 33 || numBits > 1024 || maxBits < numBits || maxBits < 32) {
        return false;
    }

    const std::uint32_t* words =
        reinterpret_cast<const std::uint32_t*>(packed->Data.GetAllocation());
    if (!words) return false;

    out->AckGoodMove = (words[0] & 1u) != 0u;
    // FBitWriter is LSB-first. TimeStamp begins at bit 1 and therefore spans
    // word[0] bits 1..31 plus word[1] bit 0.
    const std::uint32_t timeStampBits =
        (words[0] >> 1u) | (words[1] << 31u);
    std::memcpy(&out->TimeStamp, &timeStampBits, sizeof(out->TimeStamp));
    return std::isfinite(out->TimeStamp);
}

bool SyntheticAckPackedCorrection(
    ProcessEventFunction original,
    const SDK::UObject* context,
    float timeStamp) noexcept {
    SDK::UFunction* ackFunction =
        gClientAckGoodMoveFunction.load(std::memory_order_relaxed);
    if (!original || !context || !ackFunction) return false;

    struct ClientAckGoodMoveParams final {
        float TimeStamp;
    } params{timeStamp};
    static_assert(sizeof(ClientAckGoodMoveParams) == 0x4,
                  "ClientAckGoodMove parameter ABI changed");

    DWORD exceptionCode = 0;
    return SafeCallProcessEvent(
        original, context, ackFunction, &params, &exceptionCode);
}

bool IsLocalMovementPawn(const SDK::APawn* pawn) noexcept {
    if (!pawn) return false;
    const SDK::AController* controller = pawn->Controller;
    if (!controller ||
        !controller->IsA(SDK::APlayerController::StaticClass())) {
        return false;
    }
    return static_cast<const SDK::APlayerController*>(controller)
        ->bIsLocalPlayerController;
}

SDK::APawn* LocalPawnForMovementContext(
    const SDK::UObject* context,
    std::uint32_t flags) noexcept {
    if (!context) return nullptr;

    if ((flags & FunctionEventServerMovementSmoothSync) != 0u) {
        if (!context->IsA(SDK::USmoothSync::StaticClass())) return nullptr;
        const auto* smooth = static_cast<const SDK::USmoothSync*>(context);
        const SDK::UObject* outer = smooth->Outer;
        if (outer && outer->IsA(SDK::APawn::StaticClass())) {
            auto* pawn = const_cast<SDK::APawn*>(
                static_cast<const SDK::APawn*>(outer));
            return IsLocalMovementPawn(pawn) ? pawn : nullptr;
        }
        if (smooth->realComponentToSync) {
            const SDK::UObject* componentOuter = smooth->realComponentToSync->Outer;
            if (componentOuter &&
                componentOuter->IsA(SDK::APawn::StaticClass())) {
                auto* pawn = const_cast<SDK::APawn*>(
                    static_cast<const SDK::APawn*>(componentOuter));
                return IsLocalMovementPawn(pawn) ? pawn : nullptr;
            }
        }
        return nullptr;
    }

    if (context->IsA(SDK::APawn::StaticClass())) {
        auto* pawn = const_cast<SDK::APawn*>(
            static_cast<const SDK::APawn*>(context));
        return IsLocalMovementPawn(pawn) ? pawn : nullptr;
    }
    if (context->IsA(SDK::AController::StaticClass())) {
        const auto* controller = static_cast<const SDK::AController*>(context);
        if (!controller->IsA(SDK::APlayerController::StaticClass()) ||
            !static_cast<const SDK::APlayerController*>(controller)
                 ->bIsLocalPlayerController) {
            return nullptr;
        }
        SDK::APawn* pawn = controller->Pawn;
        return pawn ? pawn : nullptr;
    }
    return nullptr;
}

SDK::USmoothSync* FindSmoothSyncForPawn(
    ProcessEventFunction original,
    SDK::APawn* pawn) noexcept {
    if (!original || !pawn) return nullptr;

    SDK::UFunction* getComponentFunction =
        gActorGetComponentByClassFunction.load(std::memory_order_relaxed);
    if (!getComponentFunction) return nullptr;

    struct ActorGetComponentByClassParams final {
        SDK::TSubclassOf<SDK::UActorComponent> ComponentClass;
        SDK::UActorComponent* ReturnValue;
    } params{};
    static_assert(sizeof(ActorGetComponentByClassParams) == 0x10,
                  "Actor.GetComponentByClass parameter ABI changed");
    params.ComponentClass = SDK::USmoothSync::StaticClass();

    DWORD exceptionCode = 0;
    if (!SafeCallProcessEvent(
            original, pawn, getComponentFunction, &params, &exceptionCode)) {
        return nullptr;
    }
    if (!params.ReturnValue ||
        !params.ReturnValue->IsA(SDK::USmoothSync::StaticClass())) {
        return nullptr;
    }
    return static_cast<SDK::USmoothSync*>(params.ReturnValue);
}

bool ReassertOriginalPositionToServer(
    ProcessEventFunction original,
    const SDK::UObject* context,
    std::uint32_t flags) noexcept {
    if (!original || !context) return false;

    SDK::APawn* pawn = LocalPawnForMovementContext(context, flags);
    if (!pawn) return false;

    // Rate-limit BEFORE component discovery. CharacterMovement can emit several
    // correction callbacks for one server adjustment, and SmoothSync can run at
    // 30 Hz; repeatedly calling GetComponentByClass would recreate the very
    // frame-time spikes this feature is supposed to avoid.
    struct ReassertSlot final {
        const SDK::APawn* pawn = nullptr;
        std::uint64_t lastAttemptAtMs = 0;
    };
    thread_local std::array<ReassertSlot, 4> slots{};
    const std::uintptr_t key = reinterpret_cast<std::uintptr_t>(pawn);
    ReassertSlot& slot = slots[(key >> 4u) & (slots.size() - 1u)];
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    constexpr std::uint64_t kMinimumReassertGapMs = 200u;
    if (slot.pawn == pawn && slot.lastAttemptAtMs != 0 &&
        nowMs >= slot.lastAttemptAtMs &&
        nowMs - slot.lastAttemptAtMs < kMinimumReassertGapMs) {
        return true;
    }
    // Record the attempt time even when discovery/RPC fails, otherwise a
    // missing component or transient travel state would cause a 30-Hz retry
    // storm on the global ProcessEvent path.
    slot.pawn = pawn;
    slot.lastAttemptAtMs = nowMs;

    SDK::USmoothSync* smooth = nullptr;
    if ((flags & FunctionEventServerMovementSmoothSync) != 0u &&
        context->IsA(SDK::USmoothSync::StaticClass())) {
        smooth = const_cast<SDK::USmoothSync*>(
            static_cast<const SDK::USmoothSync*>(context));
    } else {
        smooth = FindSmoothSyncForPawn(original, pawn);
    }
    if (!smooth) {
        gServerMovementReassertFailures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    // Smooth Sync teleport() is meant to be invoked on the OWNER. It captures
    // the owner's CURRENT transform and routes it through the client->server
    // teleport RPC. We call it before the blocked server correction executes,
    // so CURRENT is still the client's original position, not the destination
    // requested by the server's SetActorLocation/correction path.
    SDK::UFunction* teleportFunction =
        gSmoothSyncTeleportFunction.load(std::memory_order_relaxed);
    if (!teleportFunction) {
        gServerMovementReassertFailures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    DWORD exceptionCode = 0;
    const bool ok = SafeCallProcessEvent(
        original, smooth, teleportFunction, nullptr, &exceptionCode);
    if (ok) {
        gServerMovementReassertCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    gServerMovementReassertFailures.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool ShouldBlockServerMovementUpdate(
    const SDK::UObject* context,
    SDK::UFunction* function,
    std::uint32_t flags) noexcept {
    if (!context || !function ||
        (flags & FunctionEventServerMovementUpdate) == 0u) {
        return false;
    }

    const SDK::UObject* owner = function->Outer;
    if ((flags & FunctionEventServerMovementSmoothSync) != 0u) {
        if (owner != SDK::USmoothSync::StaticClass() ||
            !context->IsA(SDK::USmoothSync::StaticClass())) {
            return false;
        }
        return LocalPawnForMovementContext(context, flags) != nullptr;
    }
    if ((flags & FunctionEventServerMovementRepNotify) != 0u) {
        // Only the exact engine replication notifies are eligible. The short
        // name cache intentionally classifies by FName, so this owner check
        // prevents a same-named Blueprint function from being swallowed.
        if (owner != SDK::AActor::StaticClass() &&
            owner != SDK::ACharacter::StaticClass()) {
            return false;
        }
        // Rep-notifies are not RPC-targeted and fire for remote actors too.
        // Never suppress remote actor replication: only the locally controlled
        // Pawn/Character is eligible for movement-update immunity.
        if (!context->IsA(SDK::APawn::StaticClass())) return false;
        const auto* pawn = static_cast<const SDK::APawn*>(context);
        const SDK::AController* controller = pawn->Controller;
        if (!controller || !controller->IsA(SDK::APlayerController::StaticClass())) {
            return false;
        }
        // Never call APawn::IsLocallyControlled() from the ProcessEvent detour:
        // the generated SDK wrapper itself calls ProcessEvent and would recurse.
        return static_cast<const SDK::APlayerController*>(controller)
            ->bIsLocalPlayerController;
    }

    // The remaining flagged functions must be the exact Engine.Character
    // correction RPCs or Engine.Controller.ClientSetLocation. Requiring the
    // declaring class makes the blocker precise even if game code defines a
    // same-named function on another class.
    if (owner == SDK::ACharacter::StaticClass()) {
        // These are Engine.Character NetClient RPCs; reaching ProcessEvent on
        // this client already means the network layer targeted the owning
        // connection. Do not require Controller to be non-null, otherwise the
        // first correction during possession/spawn can slip through.
        return context->IsA(SDK::ACharacter::StaticClass());
    }
    if (owner == SDK::AController::StaticClass()) {
        // Engine.Controller.ClientSetLocation is also NetClient.
        return context->IsA(SDK::AController::StaticClass());
    }
    return false;
}

bool IsSaneUserPointer(const void* pointer) noexcept {
    const auto value = reinterpret_cast<std::uintptr_t>(pointer);
    return value >= 0x10000u && value < 0x0000800000000000ULL;
}

bool TryReadOutParm(
    FOutParmRec* outParm,
    SDK::FProperty*& property,
    std::uint8_t*& propAddr,
    FOutParmRec*& nextOutParm) noexcept {
    if (!IsSaneUserPointer(outParm)) return false;
    __try {
        property = outParm->Property;
        propAddr = outParm->PropAddr;
        nextOutParm = outParm->NextOutParm;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        property = nullptr;
        propAddr = nullptr;
        nextOutParm = nullptr;
        return false;
    }
}

bool TryReadOutProperty(
    SDK::FProperty* property,
    std::int32_t& propertyOffset) noexcept {
    if (!IsSaneUserPointer(property)) return false;
    __try {
        propertyOffset = property->Offset;
        const std::uint64_t propertyFlags = property->PropertyFlags;
        const std::int32_t elementSize = property->ElementSize;
        return propertyOffset >= 0 && propertyOffset <= 0x100000 &&
               elementSize > 0 && elementSize <= 0x100000 &&
               (propertyFlags & 0x180ULL) == 0x180ULL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        propertyOffset = 0;
        return false;
    }
}

bool TryReadBoolLayout(
    SDK::FBoolProperty* property,
    std::uint8_t& byteOffset,
    std::uint8_t& byteMask) noexcept {
    if (!IsSaneUserPointer(property)) return false;
    __try {
        if (property->ByteOffset >= 8 || property->ByteMask == 0) return false;
        byteOffset = property->ByteOffset;
        byteMask = property->ByteMask;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        byteOffset = 0;
        byteMask = 0;
        return false;
    }
}

bool TryCopyFStringOwned(void* destinationValue, const void* sourceValue) noexcept {
    if (!IsSaneUserPointer(destinationValue) || !IsSaneUserPointer(sourceValue)) return false;
    __try {
        return CopyEngineString(static_cast<RawOwnedString*>(destinationValue),
            static_cast<const RawOwnedString*>(sourceValue),
            [](std::size_t bytes) {return UC::FMemory::Realloc(nullptr,bytes,16);},
            [](void* pointer) {UC::FMemory::Free(pointer);});
    } __except (EXCEPTION_EXECUTE_HANDLER) {return false;}
}

bool IsExactCensorProfanityFunction(SDK::UFunction* function) noexcept {
    if (!function) return false;
    SDK::UClass* expected = gChatUtilitiesClass.load(std::memory_order_relaxed);
    return expected && function->Outer == expected;
}

bool IsExactAntiLagCandidateFunction(
    SDK::UFunction* function, std::uint32_t flags) noexcept {
    if (!function || (flags & FunctionEventAntiLagCandidate) == 0u) return false;
    if ((flags & FunctionEventAntiLagCensorProfanity) != 0u) {
        return IsExactCensorProfanityFunction(function);
    }
    SDK::UClass* gameMode = gMpGameModeClass.load(std::memory_order_relaxed);
    SDK::UClass* playerController =
        gMpPlayerControllerClass.load(std::memory_order_relaxed);
    // OnPlayerDestroyed / UpdateAllScoreboards are MP_GameMode_C;
    // UpdateScoreboard is MP_PlayerController_C. FName classification makes
    // this branch allocation-free; the exact declaring class prevents a
    // same-named unrelated Blueprint function from being cancelled.
    return (gameMode && function->Outer == gameMode) ||
           (playerController && function->Outer == playerController);
}

bool TryBypassCensorProfanityNormal(
    SDK::UFunction* function,
    void* params) noexcept {
    if (!IsExactCensorProfanityFunction(function) || !IsSaneUserPointer(params)) {
        return false;
    }
    auto* bytes = static_cast<std::uint8_t*>(params);
    if (!TryCopyFStringOwned(bytes + 0x18, bytes + 0x00)) return false;
    __try {
        *reinterpret_cast<bool*>(bytes + 0x28) = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryBypassCensorProfanityLocal(FFrame* stack) noexcept {
    if (!stack || !stack->Node || !stack->Locals ||
        !IsExactCensorProfanityFunction(stack->Node)) {
        return false;
    }
    if (!IsSaneUserPointer(stack->Locals)) return false;

    SDK::FProperty* cleanProperty = nullptr;
    SDK::FProperty* containsProperty = nullptr;
    std::uint8_t* cleanPropAddr = nullptr;
    std::uint8_t* containsPropAddr = nullptr;
    FOutParmRec* outParm = stack->OutParms;
    if (!IsSaneUserPointer(outParm)) return false;

    std::size_t count = 0;
    while (IsSaneUserPointer(outParm) && count++ < 8) {
        SDK::FProperty* property = nullptr;
        std::uint8_t* propAddr = nullptr;
        FOutParmRec* next = nullptr;
        if (!TryReadOutParm(outParm, property, propAddr, next)) break;
        std::int32_t offset = 0;
        if (!TryReadOutProperty(property, offset)) return false;
        if (offset == 0x18) {
            cleanProperty = property;
            cleanPropAddr = propAddr;
        } else if (offset == 0x28) {
            containsProperty = property;
            containsPropAddr = propAddr;
        }
        outParm = next;
    }
    if (!cleanProperty || !containsProperty) return false;

    std::uint8_t* cleanAddress = IsSaneUserPointer(cleanPropAddr)
        ? cleanPropAddr : stack->Locals + 0x18;
    std::uint8_t* containsAddress = IsSaneUserPointer(containsPropAddr)
        ? containsPropAddr : stack->Locals + 0x28;
    if (!IsSaneUserPointer(cleanAddress) ||
        !IsSaneUserPointer(containsAddress)) {
        return false;
    }
    if (!TryCopyFStringOwned(cleanAddress, stack->Locals)) return false;

    auto* boolProperty = reinterpret_cast<SDK::FBoolProperty*>(containsProperty);
    std::uint8_t byteOffset = 0;
    std::uint8_t byteMask = 0;
    if (!TryReadBoolLayout(boolProperty, byteOffset, byteMask)) return false;
    std::uint8_t* boolAddress = containsAddress + byteOffset;
    if (!IsSaneUserPointer(boolAddress)) return false;
    __try {
        *boolAddress &= static_cast<std::uint8_t>(~byteMask);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TrySuppressProfanityStringTableKeys(
    SDK::UFunction* function,
    void* params) noexcept {
    if (!function || !params) return false;
    SDK::UClass* expected =
        gStringTableLibraryClass.load(std::memory_order_relaxed);
    if (!expected || function->Outer != expected) return false;

    const std::int32_t expectedIndex =
        gProfanityTableComparisonIndex.load(std::memory_order_relaxed);
    const std::uint32_t expectedNumber =
        gProfanityTableNumber.load(std::memory_order_relaxed);
    const std::int32_t secondaryIndex =
        gProfanityDefaultTableComparisonIndex.load(std::memory_order_relaxed);
    const std::uint32_t secondaryNumber =
        gProfanityDefaultTableNumber.load(std::memory_order_relaxed);
    if (expectedIndex < 0 && secondaryIndex < 0) return false;

    struct RawArray final {
        void* Data;
        std::int32_t NumElements;
        std::int32_t MaxElements;
    };
    __try {
        auto* bytes = static_cast<std::uint8_t*>(params);
        const auto* tableId = reinterpret_cast<const SDK::FName*>(bytes);
        const bool primaryMatch = expectedIndex >= 0 &&
            tableId->ComparisonIndex == expectedIndex &&
            tableId->Number == expectedNumber;
        const bool secondaryMatch = secondaryIndex >= 0 &&
            tableId->ComparisonIndex == secondaryIndex &&
            tableId->Number == secondaryNumber;
        if (!primaryMatch && !secondaryMatch) return false;
        auto* result = reinterpret_cast<RawArray*>(bytes + 0x08);
        // Params are normally zero-initialized. Preserve any backing allocation
        // but expose zero elements; Unreal's normal parameter cleanup retains
        // ownership of the backing storage after we cancel the function body.
        result->NumElements = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeCallProcessLocalScriptFunction(
    ProcessLocalScriptFunction_t original,
    SDK::UObject* context,
    FFrame* stack,
    void* result,
    DWORD* exceptionCode) noexcept {
    if (!original || !exceptionCode) return false;
    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope(
        "SafeCallProcessLocalScriptFunction / original Blueprint VM", true);
    __try {
        __try {
            original(context, stack, result);
            *exceptionCode = 0;
            return true;
        } __except (OriginalCallFilter(GetExceptionInformation(), previousSafeState)) {
            *exceptionCode = GetExceptionCode();
            ++gNativeCallFailureSequence;
            return false;
        }
    } __finally {
        CrashDetecter::RestoreSafeState(previousSafeState);
    }
}

bool SafeCallProcessInternal(
    ProcessInternalFunction_t original,
    SDK::UObject* context,
    FFrame* stack,
    void* result,
    DWORD* exceptionCode) noexcept {
    if (!original || !exceptionCode) return false;
    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope(
        "SafeCallProcessInternal / UFunction::Invoke Blueprint VM", true);
    __try {
        __try {
            original(context, stack, result);
            *exceptionCode = 0;
            return true;
        } __except (OriginalCallFilter(GetExceptionInformation(), previousSafeState)) {
            *exceptionCode = GetExceptionCode();
            ++gNativeCallFailureSequence;
            return false;
        }
    } __finally {
        CrashDetecter::RestoreSafeState(previousSafeState);
    }
}

struct VmResolveInfo final {
    script_vm::Targets pair{};
    std::uintptr_t module = 0;
    DWORD timestamp = 0;
    DWORD imageSize = 0;
    std::uint32_t runtimeProcessEvent = 0;
    std::uint32_t chainedEntries = 0;
    const char* reason = "module_information_unavailable";
};

bool SafeResolveVmTargets(SDK::UFunction* seed, VmResolveInfo* info) noexcept {
    // Validate reads under SEH. This is registration-only, never a VM hot path.
    __try {
        HMODULE module = GetModuleHandleW(nullptr);
        MODULEINFO mapped{};
        if (!module || !info || !GetModuleInformation(GetCurrentProcess(), module, &mapped, sizeof(mapped))) return false;
        info->module = reinterpret_cast<std::uintptr_t>(module);
        info->imageSize = mapped.SizeOfImage;
        info->reason="invalid_pe_metadata";
        const auto image = script_vm::Parse(mapped.lpBaseOfDll, mapped.SizeOfImage);
        if (!image.bytes) return false;
        const auto nt = image.Read<std::uint32_t>(0x3c);
        info->timestamp = image.Read<std::uint32_t>(nt + 8);
        std::uint32_t seedRva = 0;
        if (seed && !(seed->FunctionFlags & 0x400u) && seed->ExecFunction) {
            const auto address = reinterpret_cast<std::uintptr_t>(seed->ExecFunction);
            if (address >= info->module && address - info->module < mapped.SizeOfImage)
                seedRva = static_cast<std::uint32_t>(address - info->module);
        }
        std::uint32_t ownedLocal = 0;
        const auto local = reinterpret_cast<std::uintptr_t>(gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire));
        if (gLocalScriptHookCreated.load(std::memory_order_acquire) && local >= info->module && local - info->module < mapped.SizeOfImage)
            ownedLocal = static_cast<std::uint32_t>(local - info->module);
        const auto runtimeEvent=reinterpret_cast<std::uintptr_t>(gProcessEventTarget.load(std::memory_order_acquire));
        if (runtimeEvent>=info->module && runtimeEvent-info->module<mapped.SizeOfImage)
            info->runtimeProcessEvent=static_cast<std::uint32_t>(runtimeEvent-info->module);
        wchar_t executable[32768]{};
        const auto length=GetModuleFileNameW(module,executable,32768);
        script_vm::EntryChainProof proof{};
        if (length && length<32768) proof.executable=executable;
        proof.forbidden[0]=reinterpret_cast<void*>(&FunctionHook::hkProcessInternal);
        proof.forbidden[1]=reinterpret_cast<void*>(&FunctionHook::hkProcessLocalScriptFunction);
        // Prefer the target actually obtained from the live UObject vtable;
        // an SDK RVA alone may describe a different executable revision.
        const auto anchor=info->runtimeProcessEvent ? info->runtimeProcessEvent : SDK::Offsets::ProcessEvent;
        info->pair=script_vm::Resolve(image,anchor,seedRva,ownedLocal,script_vm::VerifyExistingEntry,&proof);
        if (!info->pair.internal && anchor!=SDK::Offsets::ProcessEvent)
            info->pair=script_vm::Resolve(image,SDK::Offsets::ProcessEvent,seedRva,ownedLocal,script_vm::VerifyExistingEntry,&proof);
        info->chainedEntries=proof.validated;
        info->reason=info->pair.internal ? "validated" :
            (std::strcmp(proof.reason,"no_existing_detour")==0 ? "validated_vm_pair_not_found" : proof.reason);
        return info->pair.internal && info->pair.local;
    } __except (EXCEPTION_EXECUTE_HANDLER) { if(info) info->reason="vm_entry_read_exception"; return false; }
}

bool ResolveVmTargets(SDK::UFunction* seed, std::string* error = nullptr) noexcept {
    void* internal = gProcessInternalTarget.load(std::memory_order_acquire);
    void* local = gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire);
    if (internal && local) return internal != local;
    VmResolveInfo info{};
    if (!SafeResolveVmTargets(seed, &info)) {
        LogWarning("Blueprint VM target validation failed: reason=%s module=%p timestamp=%08lX image_size=%lu SDK_ProcessEvent_RVA=%08X runtime_ProcessEvent_RVA=%08X chained_entries=%u. No VM hook installed.",
            info.reason,reinterpret_cast<void*>(info.module),info.timestamp,info.imageSize,SDK::Offsets::ProcessEvent,info.runtimeProcessEvent,info.chainedEntries);
        if(error) *error=std::string("vm_pair_validation_failed:")+info.reason;
        return false;
    }
    void* resolvedInternal = reinterpret_cast<void*>(info.module + info.pair.internal);
    void* resolvedLocal = reinterpret_cast<void*>(info.module + info.pair.local);
    if ((internal && internal != resolvedInternal) || (local && local != resolvedLocal) || resolvedInternal == resolvedLocal) return false;
    gProcessInternalTarget.store(resolvedInternal, std::memory_order_release);
    gProcessLocalScriptFunctionTarget.store(resolvedLocal, std::memory_order_release);
    if (info.pair.skip) gSkipScriptFunction.store(reinterpret_cast<SkipScriptFunction_t>(info.module + info.pair.skip), std::memory_order_release);
    LogInfo("Blueprint VM targets validated via .pdata/callspace/bytecode: internal_RVA=%08X local_RVA=%08X skip_RVA=%08X SDK_ProcessEvent_RVA=%08X runtime_ProcessEvent_RVA=%08X chained_entries=%u timestamp=%08lX. Existing detours retained by MinHook trampolines.",
        info.pair.internal,info.pair.local,info.pair.skip,SDK::Offsets::ProcessEvent,info.runtimeProcessEvent,info.chainedEntries,info.timestamp);
    return true;
}

bool SafeSkipNativeArguments(SDK::UObject* context, FFrame* frame, void* result, SDK::UFunction* function) noexcept {
    const auto skip = gSkipScriptFunction.load(std::memory_order_acquire);
    if (!skip || !frame) return false;
    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope("SafeSkipNativeArguments / original UObject::SkipFunction", true);
    __try {
        __try {
            if (!frame->Code) {
                return true; // ProcessEvent/compiled-in argument frame is already consumed
            }
            skip(context, frame, result, function);
            return true;
        } __except (OriginalCallFilter(GetExceptionInformation(), previousSafeState)) {
            return false;
        }
    } __finally {
        CrashDetecter::RestoreSafeState(previousSafeState);
    }
}

std::size_t NativeExecSlotStart(const SDK::UFunction* function) noexcept {
    const auto value = reinterpret_cast<std::uintptr_t>(function) >> 4U;
    return static_cast<std::size_t>(value) & (kNativeExecSlotCount - 1U);
}

NativeExecFunction_t FindNativeExecOriginal(
    SDK::UFunction* function) noexcept {
    if (!function) return nullptr;
    const std::size_t start = NativeExecSlotStart(function);
    for (std::size_t probe = 0; probe < kNativeExecSlotCount; ++probe) {
        NativeExecSlot& slot = gNativeExecSlots[
            (start + probe) & (kNativeExecSlotCount - 1U)];
        SDK::UFunction* key = slot.function.load(std::memory_order_acquire);
        if (!key) return nullptr;
        if (key == function) return slot.original.load(std::memory_order_acquire);
    }
    return nullptr;
}

NativeExecSlot* PublishNativeExecSlot(
    SDK::UFunction* function,
    NativeExecFunction_t original) noexcept {
    if (!function || !original) return nullptr;
    const std::size_t start = NativeExecSlotStart(function);
    for (std::size_t probe = 0; probe < kNativeExecSlotCount; ++probe) {
        NativeExecSlot& slot = gNativeExecSlots[
            (start + probe) & (kNativeExecSlotCount - 1U)];
        SDK::UFunction* expected = nullptr;
        if (slot.function.load(std::memory_order_acquire) == nullptr &&
            slot.original.load(std::memory_order_acquire) == nullptr) {
            // Publish the value before the key.  The thunk can run on another
            // thread immediately after ExecFunction is replaced; publishing
            // the key first would make a valid call observe a null original
            // and silently drop the game's native function.
            slot.original.store(original, std::memory_order_relaxed);
            if (slot.function.compare_exchange_strong(
                    expected, function, std::memory_order_release,
                    std::memory_order_relaxed)) {
                return &slot;
            }
            slot.original.store(nullptr, std::memory_order_relaxed);
            continue;
        }
        if (slot.function.load(std::memory_order_acquire) == function) {
            slot.original.store(original, std::memory_order_release);
            return &slot;
        }
    }
    return nullptr;
}

void RestoreNativeExecSlots() noexcept {
    gNativeExecRestoring.store(true, std::memory_order_release);
    for (NativeExecSlot& slot : gNativeExecSlots) {
        SDK::UFunction* function = slot.function.load(std::memory_order_acquire);
        NativeExecFunction_t original = slot.original.load(
            std::memory_order_acquire);
        if (!function || !original) continue;
        __try {
            if (function->ExecFunction ==
                reinterpret_cast<SDK::UFunction::FNativeFuncPtr>(NativeExecThunkFor(slot))) {
                function->ExecFunction =
                    reinterpret_cast<SDK::UFunction::FNativeFuncPtr>(original);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        // Do not clear an open-addressing slot while a thunk may still be
        // executing.  Clearing would also break probe chains for entries that
        // follow this slot.  The entries are refreshed on the next pump when
        // their UFunction currently points at a new native implementation.
    }
    // Publish the restored function pointers before allowing a new pump. The
    // table remains immutable for readers during this transition; retaining
    // it is what makes a concurrently entered thunk safe.
    gNativeExecRestoring.store(false, std::memory_order_release);
    gNativeExecPatchedCount.store(0, std::memory_order_release);
    gNativeExecScanCursor.store(0, std::memory_order_release);
}

bool SafeCallNativeExec(
    NativeExecFunction_t original,
    void* context,
    void* stack,
    void* result) noexcept {
    if (!original) return false;
    const auto previousSafeState = CrashDetecter::SaveSafeState();
    CrashDetecter::GetInsideSafeCallFlag() = true;
    CrashDetecter::Get().SetSafeCallScope(
        "SafeCallNativeExec / original UFunction::ExecFunction", true);
    __try {
        __try {
            original(context, stack, result);
            return true;
        } __except (OriginalCallFilter(GetExceptionInformation(), previousSafeState)) {
            return false;
        }
    } __finally {
        CrashDetecter::RestoreSafeState(previousSafeState);
    }
}

void RunNativeExecFunctionThunkBound(void* context, void* stack, void* result, NativeExecSlot* slot) noexcept {
    // execCallMath/execFinalFunction may reuse the caller frame. The immutable
    // bound slot, NOT Node/CurrentNativeFunction, identifies the actual callee.
    SDK::UFunction* function = slot ? slot->function.load(std::memory_order_acquire) : nullptr;
    NativeExecFunction_t original = slot ? slot->original.load(std::memory_order_acquire) : nullptr;
    if (!original) {
        return;
    }
    bool ownParameterFrame = false;
    __try { ownParameterFrame = stack && static_cast<FFrame*>(stack)->Node == function; }
    __except (EXCEPTION_EXECUTE_HANDLER) { ownParameterFrame = false; }
    const bool pendingEvent = function && function == gCurrentProcessEventFunction && gProcessEventRegistryPending;
    const bool observedByProcessEvent = pendingEvent || (ownParameterFrame &&
        script_vm::FrameAlreadyObserved(stack, gCurrentLocalScriptFrame, gCurrentInternalRegistryFrame, false, false));
    if (pendingEvent) gProcessEventRegistryPending = false;
    bool notifyPost = false;
    if (!observedByProcessEvent &&
        gDebugBlueprintVmEnabled.load(std::memory_order_relaxed) &&
        function && !gInsideNativeRegistry) {
        gInsideNativeRegistry = true;
        bool block = false;
        __try {
            auto* frame = static_cast<FFrame*>(stack);
            block = DebugFunctionRegistry::Instance().ObserveAndShouldBlock(
                static_cast<const SDK::UObject*>(context), function,
                frame && frame->Node == function ? frame->Locals : nullptr,false,result);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            block = false;
        }
        notifyPost = true;
        gInsideNativeRegistry = false;
        if (block) {
            // A bytecode-native call has not consumed its inline arguments.
            // Let UE evaluate/discard them and destroy temporary values before
            // returning, otherwise the VM would execute the parameter bytes.
            (void)SafeSkipNativeArguments(static_cast<SDK::UObject*>(context), static_cast<FFrame*>(stack), result, function);
                return;
        }
    }
    const bool succeeded=SafeCallNativeExec(original, context, stack, result);
    if(succeeded && notifyPost && function && !gInsideNativeRegistry){
        auto* frame=static_cast<FFrame*>(stack);gInsideNativeRegistry=true;
        DebugFunctionRegistry::Instance().ObserveAndShouldBlock(static_cast<const SDK::UObject*>(context),function,
            frame && frame->Node==function?frame->Locals:nullptr,true,result);gInsideNativeRegistry=false;
    }
}

void NativeExecFunctionThunkBound(void* context, void* stack, void* result, NativeExecSlot* slot) noexcept {
    const auto saved = SaveHookThreadState();
    gNativeExecActiveThunks.fetch_add(1, std::memory_order_acq_rel);
    __try { RunNativeExecFunctionThunkBound(context, stack, result, slot); }
    __finally {
        if (AbnormalTermination()) RestoreHookThreadState(saved);
        gNativeExecActiveThunks.fetch_sub(1, std::memory_order_acq_rel);
    }
}

void PumpNativeExecHooksOnGameThread(std::uint32_t budget) noexcept {
    if (!gNativeExecPumpRequested.load(std::memory_order_acquire)) {
        if (gNativeExecRestoreRequested.exchange(
                false, std::memory_order_acq_rel)) RestoreNativeExecSlots();
        return;
    }
    if (gNativeExecRestoreRequested.exchange(
            false, std::memory_order_acq_rel)) RestoreNativeExecSlots();
    if (!gDebugBlueprintVmEnabled.load(std::memory_order_relaxed) ||
        !SDK::UObject::GObjects || budget == 0) return;
    const int objectCount = SDK::UObject::GObjects->Num();
    if (objectCount <= 0) return;
    std::uint32_t cursor = gNativeExecScanCursor.load(std::memory_order_relaxed);
    for (std::uint32_t visited = 0; visited < budget; ++visited) {
        const int index = static_cast<int>(cursor % static_cast<std::uint32_t>(objectCount));
        cursor = (cursor + 1u) % static_cast<std::uint32_t>(objectCount);
        SDK::UFunction* function = nullptr;
        __try {
            SDK::UObject* object = SDK::UObject::GObjects->GetByIndex(index);
            if (object && object->Class &&
                (object->Class->CastFlags & SDK::EClassCastFlags::Function)) {
                function = static_cast<SDK::UFunction*>(object);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        if (!function) continue;
        NativeExecFunction_t knownOriginal = FindNativeExecOriginal(function);
        NativeExecSlot* knownSlot = nullptr;
        const auto start = NativeExecSlotStart(function);
        for (std::size_t probe = 0; probe < kNativeExecSlotCount; ++probe) {
            auto& slot = gNativeExecSlots[(start + probe) & (kNativeExecSlotCount - 1)];
            auto* key = slot.function.load(std::memory_order_acquire);
            if (!key) break;
            if (key == function) { knownSlot = &slot; break; }
        }
        const auto knownThunk = knownSlot ? NativeExecThunkFor(*knownSlot) : nullptr;
        bool alreadyThunk = false;
        __try {
            alreadyThunk = function->ExecFunction ==
                reinterpret_cast<SDK::UFunction::FNativeFuncPtr>(knownThunk);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        // RestoreNativeExecSlots intentionally retains entries so a late thunk
        // cannot lose the original call. If the reflected function was restored
        // or reloaded, the current pointer below replaces the retained value.
        if (knownOriginal && alreadyThunk) continue;
        NativeExecFunction_t original = nullptr;
        bool eligible = false;
        __try {
            original = reinterpret_cast<NativeExecFunction_t>(function->ExecFunction);
            eligible = (function->FunctionFlags & 0x00000400u) != 0u &&
                original && original != knownThunk;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        if (!eligible) continue;
        NativeExecSlot* slot = PublishNativeExecSlot(function, original);
        if (!slot) continue;
        const auto boundThunk = NativeExecThunkFor(*slot);
        if (!boundThunk) continue;
        bool patched = false;
        __try {
            if (function->ExecFunction ==
                reinterpret_cast<SDK::UFunction::FNativeFuncPtr>(original)) {
                function->ExecFunction =
                    reinterpret_cast<SDK::UFunction::FNativeFuncPtr>(boundThunk);
                patched = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (patched) {
            gNativeExecPatchedCount.fetch_add(1, std::memory_order_relaxed);
        } else {
            // Keep the published slot.  Clearing an occupied open-addressing
            // slot would break the probe chain for later functions.  The
            // scanner will find the original again and skip it; the slot is
            // reclaimed together with the complete table on restore.
        }
    }
    gNativeExecScanCursor.store(cursor, std::memory_order_release);
}

} // namespace

bool FunctionHook::SetDebugBlueprintVmEnabled(
    bool enabled, SDK::UFunction* seedFunction, std::string* error) noexcept {
    std::lock_guard<std::mutex> lock(gHookMutex);
    if (error) error->clear();
    const bool debugBefore = gDebugBlueprintVmEnabled.load(std::memory_order_acquire);
    const bool internalBefore = gProcessInternalHookEnabled.load(std::memory_order_acquire);
    const bool localBefore = gLocalScriptHookEnabled.load(std::memory_order_acquire);
    if (enabled) {
        const auto initialized = MH_Initialize();
        if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) {
            CopyError(error, "minhook_initialize_for_debug_vm_failed: ", initialized);
            return false;
        }
        // Resolve and validate BOTH targets before creating/enabling either.
        // An unresolved interpreter must never leave a half-enabled VM stack.
        if (!ResolveVmTargets(seedFunction,error)) {
            if (error) *error = "debug_process_local_script_target_not_found:"+*error;
            return false;
        }
        if (!gSkipScriptFunction.load(std::memory_order_acquire)) {
            if (error) *error = "debug_native_skip_target_not_found";
            return false;
        }
        auto create = [&](bool internal) {
            auto& created = internal ? gProcessInternalHookCreated : gLocalScriptHookCreated;
            if (created.load(std::memory_order_acquire)) return true;
            void* target = internal ? gProcessInternalTarget.load(std::memory_order_acquire) :
                gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire);
            LPVOID trampoline = nullptr;
            const auto status = MH_CreateHook(target, internal ?
                reinterpret_cast<LPVOID>(&FunctionHook::hkProcessInternal) :
                reinterpret_cast<LPVOID>(&FunctionHook::hkProcessLocalScriptFunction), &trampoline);
            if (status != MH_OK || !trampoline) {
                // Never adopt a hook owned elsewhere without its trampoline.
                CopyError(error, internal ? "debug_process_internal_hook_create_failed: " :
                    "debug_process_local_script_create_failed: ", status);
                return false;
            }
            if (internal) gOriginalProcessInternal.store(reinterpret_cast<ProcessInternalFunction_t>(trampoline), std::memory_order_release);
            else gOriginalProcessLocalScriptFunction.store(reinterpret_cast<ProcessLocalScriptFunction_t>(trampoline), std::memory_order_release);
            created.store(true, std::memory_order_release);
            return true;
        };
        if (!gNativeExecBindings.Initialize(gNativeExecSlots.data(), sizeof(NativeExecSlot), kNativeExecSlotCount,
                reinterpret_cast<void*>(&NativeExecFunctionThunkBound))) {
            if (error) *error = "debug_native_exec_bindings_unavailable";
            return false;
        }
        if (!create(true) || !create(false)) return false;
    } else {
        // In-flight detours pass through during disable. Restore this flag on
        // any failure; pump/restore requests are committed only after success.
        gDebugBlueprintVmEnabled.store(false, std::memory_order_release);
    }
    auto change = [&](bool internal, bool on, bool rollback) noexcept {
        void* target = internal ? gProcessInternalTarget.load(std::memory_order_acquire) :
            gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire);
        const auto status = on ? MH_EnableHook(target) : MH_DisableHook(target);
        if (status != MH_OK && status != (on ? MH_ERROR_ENABLED : MH_ERROR_DISABLED)) {
            if (rollback) {
                if (error) *error += internal ? ";internal_rollback_failed:" : ";local_rollback_failed:";
                if (error) *error += MH_StatusToString(status);
            } else CopyError(error, internal ? "debug_process_internal_hook_switch_failed: " :
                "debug_process_local_script_hook_switch_failed: ", status);
            return false;
        }
        (internal ? gProcessInternalHookEnabled : gLocalScriptHookEnabled).store(on, std::memory_order_release);
        return true;
    };
    if (!script_vm::Transition(enabled, gAntiLagSharedEnabled.load(std::memory_order_acquire),
                               internalBefore, localBefore, change)) {
        gDebugBlueprintVmEnabled.store(debugBefore, std::memory_order_release);
        return false;
    }
    gDebugBlueprintVmEnabled.store(enabled, std::memory_order_release);
    gNativeExecPumpRequested.store(enabled, std::memory_order_release);
    gNativeExecRestoreRequested.store(!enabled, std::memory_order_release);
    if (enabled && !debugBefore) {
        gNativeExecScanCursor.store(0, std::memory_order_release);
        gNativeExecNextPumpMs.store(0, std::memory_order_release);
        LogInfo("Debug Blueprint VM hooks enabled: internal=%p local=%p.",
            gProcessInternalTarget.load(std::memory_order_acquire),
            gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire));
    }
    return true;
}

bool FunctionHook::DebugBlueprintVmEnabled() noexcept {
    return gDebugBlueprintVmEnabled.load(std::memory_order_acquire);
}

bool FunctionHook::ProcessInternalHookEnabled() noexcept {
    return gProcessInternalHookEnabled.load(std::memory_order_acquire) &&
           gOriginalProcessInternal.load(std::memory_order_acquire) != nullptr;
}

void FunctionHook::PumpNativeExecHooks(std::uint32_t budget) noexcept {
    if (!gNativeExecPumpRequested.load(std::memory_order_acquire) &&
        !gNativeExecRestoreRequested.load(std::memory_order_acquire)) {
        return;
    }
    const std::uint64_t now = static_cast<std::uint64_t>(GetTickCount64());
    const std::uint64_t next = gNativeExecNextPumpMs.load(
        std::memory_order_relaxed);
    if (now < next) return;
    gNativeExecNextPumpMs.store(now + 25u, std::memory_order_relaxed);
    PumpNativeExecHooksOnGameThread(std::min<std::uint32_t>(budget, 64u));
}

bool FunctionHook::SetAntiLagSharedEnabled(
    bool enabled,
    std::string* error) noexcept {
    std::lock_guard<std::mutex> lock(gHookMutex);

    if (!enabled) {
        // Publish false before unpatching so an in-flight detour always falls
        // through to the original VM function during the disable transition.
        gAntiLagSharedEnabled.store(false, std::memory_order_release);
        void* target = gProcessLocalScriptFunctionTarget.load(
            std::memory_order_acquire);
        if (target && gLocalScriptHookEnabled.load(std::memory_order_acquire) &&
            !gDebugBlueprintVmEnabled.load(std::memory_order_acquire)) {
            const MH_STATUS status = MH_DisableHook(target);
            if (status != MH_OK && status != MH_ERROR_DISABLED) {
                // The detour is still live. Restore the public toggle so the
                // enabled hook cannot run while observers believe anti-lag is
                // disabled. This also lets NativeRuntime roll its persistent
                // toggle back atomically.
                gAntiLagSharedEnabled.store(true, std::memory_order_release);
                CopyError(error, "process_local_script_hook_disable_failed: ", status);
                return false;
            }
        }
        if (!gDebugBlueprintVmEnabled.load(std::memory_order_acquire)) {
            gLocalScriptHookEnabled.store(false, std::memory_order_release);
        }
        return true;
    }

    // This feature can be restored from persistent settings before the global
    // ProcessEvent hook finishes its own MinHook initialization. Make the
    // LocalScript hook self-contained instead of depending on startup order.
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) {
        CopyError(error, "minhook_initialize_for_local_script_failed: ", initialized);
        return false;
    }

    // Warm class pointers outside both detours. StaticClassImpl may touch the
    // object registry; it must never be paid by a Blueprint VM hot call.
    gChatUtilitiesClass.store(
        SDK::UBPFL_ChatUtilities_C::StaticClass(), std::memory_order_release);
    if (!gChatUtilitiesClass.load(std::memory_order_acquire)) {
        if (error) *error = "anti_lag_chat_utilities_class_missing";
        return false;
    }
    gMpGameModeClass.store(
        SDK::AMP_GameMode_C::StaticClass(), std::memory_order_release);
    gMpPlayerControllerClass.store(
        SDK::AMP_PlayerController_C::StaticClass(), std::memory_order_release);
    if (!gMpGameModeClass.load(std::memory_order_acquire) ||
        !gMpPlayerControllerClass.load(std::memory_order_acquire)) {
        if (error) *error = "anti_lag_scoreboard_classes_missing";
        return false;
    }

    void* target = gProcessLocalScriptFunctionTarget.load(
        std::memory_order_acquire);
    if (!target) {
        if (!ResolveVmTargets(nullptr,error)) {
            if (error) *error = "process_local_script_function_pattern_not_found:"+*error;
            return false;
        }
        target = gProcessLocalScriptFunctionTarget.load(std::memory_order_acquire);
    }

    if (!gLocalScriptHookCreated.load(std::memory_order_acquire)) {
        LPVOID trampoline = nullptr;
        const MH_STATUS createStatus = MH_CreateHook(
            target,
            reinterpret_cast<LPVOID>(&FunctionHook::hkProcessLocalScriptFunction),
            &trampoline);
        if (createStatus != MH_OK && createStatus != MH_ERROR_ALREADY_CREATED) {
            CopyError(error, "process_local_script_hook_create_failed: ", createStatus);
            return false;
        }
        if (!trampoline) {
            // A target created by another owner is unsafe to adopt because its
            // original trampoline is unknown. Refuse instead of chaining into
            // an untrusted detour.
            if (error) *error = "process_local_script_hook_trampoline_missing";
            return false;
        }
        gOriginalProcessLocalScriptFunction.store(
            reinterpret_cast<ProcessLocalScriptFunction_t>(trampoline),
            std::memory_order_release);
        gLocalScriptHookCreated.store(true, std::memory_order_release);
    }

    if (!gLocalScriptHookEnabled.load(std::memory_order_acquire)) {
        const MH_STATUS enableStatus = MH_EnableHook(target);
        if (enableStatus != MH_OK && enableStatus != MH_ERROR_ENABLED) {
            CopyError(error, "process_local_script_hook_enable_failed: ", enableStatus);
            return false;
        }
        gLocalScriptHookEnabled.store(true, std::memory_order_release);
    }

    gAntiLagSharedEnabled.store(true, std::memory_order_release);
    LogInfo("AntiLag ProcessLocalScriptFunction hook enabled: target=%p original=%p.",
        target,
        reinterpret_cast<void*>(gOriginalProcessLocalScriptFunction.load(
            std::memory_order_acquire)));
    return true;
}

bool FunctionHook::AntiLagSharedEnabled() noexcept {
    return gAntiLagSharedEnabled.load(std::memory_order_acquire);
}

bool FunctionHook::ProcessLocalScriptHookEnabled() noexcept {
    return gLocalScriptHookEnabled.load(std::memory_order_acquire) &&
           gOriginalProcessLocalScriptFunction.load(std::memory_order_acquire) != nullptr;
}

std::uint64_t FunctionHook::AntiLagNormalBlockedCount() noexcept {
    return gAntiLagNormalBlockedCount.load(std::memory_order_relaxed);
}

std::uint64_t FunctionHook::AntiLagLocalBlockedCount() noexcept {
    return gAntiLagLocalBlockedCount.load(std::memory_order_relaxed);
}

std::uint64_t FunctionHook::AntiLagCensorBypassCount() noexcept {
    return gAntiLagCensorBypassCount.load(std::memory_order_relaxed);
}

void FunctionHook::SetAntiLagSelfEnabled(bool enabled) noexcept {
    if (enabled) {
        gStringTableLibraryClass.store(
            SDK::UKismetStringTableLibrary::StaticClass(),
            std::memory_order_release);
    }
    gAntiLagSelfEnabled.store(enabled, std::memory_order_release);
}

bool FunctionHook::AntiLagSelfEnabled() noexcept {
    return gAntiLagSelfEnabled.load(std::memory_order_acquire);
}

void FunctionHook::SetAntiLagProfanityTableNames(
    std::int32_t primaryComparisonIndex,
    std::uint32_t primaryNumber,
    std::int32_t secondaryComparisonIndex,
    std::uint32_t secondaryNumber) noexcept {
    gProfanityTableNumber.store(primaryNumber, std::memory_order_relaxed);
    gProfanityDefaultTableNumber.store(secondaryNumber, std::memory_order_relaxed);
    gProfanityDefaultTableComparisonIndex.store(
        secondaryComparisonIndex, std::memory_order_relaxed);
    gProfanityTableComparisonIndex.store(
        primaryComparisonIndex, std::memory_order_release);
}

static void __fastcall Run_hkProcessLocalScriptFunction(
    SDK::UObject* Context,
    FFrame* Stack,
    void* Result) noexcept {
    ProcessLocalScriptFunction_t original =
        gOriginalProcessLocalScriptFunction.load(std::memory_order_relaxed);
    if (!original) return;

    if (vest_light_guard::Enabled() && Context && Stack && Stack->Node &&
        (ResolveFunctionFlagsFast(Stack->Node) & FunctionEventBeginPlay) != 0u &&
        vest_light_guard::BlockBeginPlay(Context)) return;

    bool notifyPost=false;
    SDK::UFunction* observedFunction=Stack?Stack->Node:nullptr;
    if (gDebugBlueprintVmEnabled.load(std::memory_order_relaxed) && Context && Stack && Stack->Node) {
            bool block = false;
        const bool duplicate = script_vm::FrameAlreadyObserved(Stack, gCurrentLocalScriptFrame,
            gCurrentInternalRegistryFrame, gProcessEventRegistryPending, Stack->Node == gCurrentProcessEventFunction);
        if (gProcessEventRegistryPending && Stack->Node == gCurrentProcessEventFunction) gProcessEventRegistryPending = false;
        if (!gInsideLocalRegistry && !duplicate) {
            gInsideLocalRegistry = true;
            block = DebugFunctionRegistry::Instance().ObserveAndShouldBlock(Context, Stack->Node, Stack->Locals,false,Result);
            notifyPost=true;
            gInsideLocalRegistry = false;
        }
        if (block) return;
    }

    struct LocalFrameScope final {
        FFrame* previous;
        explicit LocalFrameScope(FFrame* frame) : previous(gCurrentLocalScriptFrame) {
            gCurrentLocalScriptFrame = frame;
        }
        ~LocalFrameScope() { gCurrentLocalScriptFrame = previous; }
    } localFrameScope(Stack);

    const auto callOriginal=[&](DWORD* exceptionCode){
        const bool succeeded=SafeCallProcessLocalScriptFunction(original,Context,Stack,Result,exceptionCode);
        if(succeeded && notifyPost)DebugFunctionRegistry::Instance().ObserveAndShouldBlock(Context,observedFunction,Stack?Stack->Locals:nullptr,true,Result);
        return succeeded;
    };
    if (gInsideLocalAntiLag || !gAntiLagSharedEnabled.load(std::memory_order_relaxed) ||
        !Stack || !Stack->Node) {
        DWORD exceptionCode = 0;
        (void)callOriginal(&exceptionCode);
        return;
    }

    const std::uint32_t flags = ResolveFunctionFlagsFast(Stack->Node);
    if (!IsExactAntiLagCandidateFunction(Stack->Node, flags)) {
        DWORD exceptionCode = 0;
        (void)callOriginal(&exceptionCode);
        return;
    }

    gInsideLocalAntiLag = true;
    bool cancel = false;
    if ((flags & FunctionEventAntiLagCensorProfanity) != 0u) {
        cancel = TryBypassCensorProfanityLocal(Stack);
        if (cancel) {
            gAntiLagCensorBypassCount.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        // OnPlayerDestroyed / UpdateAllScoreboards / UpdateScoreboard.
        cancel = true;
    }

    if (cancel) {
        gAntiLagLocalBlockedCount.fetch_add(1, std::memory_order_relaxed);
        gInsideLocalAntiLag = false;
        return;
    }

    DWORD exceptionCode = 0;
    (void)callOriginal(&exceptionCode);
    gInsideLocalAntiLag = false;
}

void __fastcall FunctionHook::hkProcessLocalScriptFunction(SDK::UObject* context, FFrame* stack, void* result) noexcept {
    const auto saved = SaveHookThreadState();
    __try { Run_hkProcessLocalScriptFunction(context, stack, result); }
    __finally { if (AbnormalTermination()) RestoreHookThreadState(saved); }
}

static void __fastcall Run_hkProcessInternal(
    SDK::UObject* Context,
    FFrame* Stack,
    void* Result) noexcept {
    ProcessInternalFunction_t original =
        gOriginalProcessInternal.load(std::memory_order_relaxed);
    if (!original) return;

    if (vest_light_guard::Enabled() && Context && Stack) {
        SDK::UFunction* candidate = Stack->Node ? Stack->Node : Stack->CurrentNativeFunction;
        if (candidate && (ResolveFunctionFlagsFast(candidate) & FunctionEventBeginPlay) != 0u &&
            vest_light_guard::BlockBeginPlay(Context)) return;
    }

    if (!gDebugBlueprintVmEnabled.load(std::memory_order_relaxed) ||
        !Context || !Stack) {
        DWORD exceptionCode = 0;
        (void)SafeCallProcessInternal(
            original, Context, Stack, Result, &exceptionCode);
        return;
    }

    SDK::UFunction* function = Stack->Node
        ? Stack->Node
        : Stack->CurrentNativeFunction;
    if (!function) {
        DWORD exceptionCode = 0;
        (void)SafeCallProcessInternal(
            original, Context, Stack, Result, &exceptionCode);
        return;
    }

    // Guard only the registry callback itself.  The guard MUST be released
    // before entering the original Blueprint VM: ProcessInternal can invoke a
    // second UFunction from bytecode on the same thread, and those nested
    // UFunction::Invoke calls are exactly what this hook is meant to observe.
    // Keeping a reentrancy flag set around the original interpreter would make
    // every nested Blueprint call invisible and reduce this back to a
    // ProcessEvent-equivalent top-level hook.
    bool block = false;
    const bool duplicate = script_vm::FrameAlreadyObserved(Stack, gCurrentLocalScriptFrame,
        gCurrentInternalRegistryFrame, gProcessEventRegistryPending, function == gCurrentProcessEventFunction);
    bool notifyPost = false;
    if (function == gCurrentProcessEventFunction && gProcessEventRegistryPending) gProcessEventRegistryPending = false;
    if (!gInsideInternalRegistry && !duplicate) {
        gInsideInternalRegistry = true;
        // ProcessInternal observes nested Blueprint-to-Blueprint calls that may
        // never re-enter ProcessEvent.  Stack->Locals is the current UFunction
        // parameter/local frame, so pass it to the shared registry just like
        // ProcessEvent passes its Params pointer.  This makes SECOMMAND
        // callback ``params->Name`` work for Blueprint VM calls without doing
        // any extra reflective scan on the hot path.
        block = DebugFunctionRegistry::Instance().ObserveAndShouldBlock(
            Context, function, Stack ? Stack->Locals : nullptr,false,Result);
        notifyPost = true;
        gInsideInternalRegistry = false;
    }
    if (block) return;

    DWORD exceptionCode = 0;
    struct InternalRegistryFrameScope {
        FFrame* previous=gCurrentInternalRegistryFrame;
        explicit InternalRegistryFrameScope(FFrame* frame){gCurrentInternalRegistryFrame=frame;}
        ~InternalRegistryFrameScope(){gCurrentInternalRegistryFrame=previous;}
    } internalRegistryFrameScope(Stack);
    const bool succeeded=SafeCallProcessInternal(original, Context, Stack, Result, &exceptionCode);
    if(succeeded && notifyPost)DebugFunctionRegistry::Instance().ObserveAndShouldBlock(Context,function,Stack?Stack->Locals:nullptr,true,Result);
}

void __fastcall FunctionHook::hkProcessInternal(SDK::UObject* context, FFrame* stack, void* result) noexcept {
    const auto saved = SaveHookThreadState();
    __try { Run_hkProcessInternal(context, stack, result); }
    __finally { if (AbnormalTermination()) RestoreHookThreadState(saved); }
}

namespace {

bool ShouldBlockLobbyFreezeEvent(
    const SDK::UObject* context,
    void* params,
    std::uint32_t flags) noexcept {
    if (!context) return false;

    if ((flags & FunctionEventLobbyFreezeSaveInventory) != 0u) {
        // Exact generated ABI: MP_PS.MP_PS_C.SaveInventory(TArray<FName>&).
        if (!context->IsA(SDK::AMP_PS_C::StaticClass()) || !params) return false;
        const auto* save = static_cast<const SDK::Params::MP_PS_C_SaveInventory*>(params);
        return save->Inventory.Num() > 12;
    }

    if ((flags & FunctionEventLobbyFreezeDropAll) != 0u) {
        // Preserve the supplied AMP_PS_C check for compatibility with builds
        // where DropAll is routed through MP_PS, and also handle this SDK's
        // actual BPCharacter_Demo.DropAll owner by resolving Pawn.PlayerState.
        const SDK::AMP_PS_C* playerState = nullptr;
        if (context->IsA(SDK::AMP_PS_C::StaticClass())) {
            playerState = static_cast<const SDK::AMP_PS_C*>(context);
        } else if (context->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            const auto* character = static_cast<const SDK::ABPCharacter_Demo_C*>(context);
            SDK::APlayerState* state = character->PlayerState;
            if (state && state->IsA(SDK::AMP_PS_C::StaticClass())) {
                playerState = static_cast<const SDK::AMP_PS_C*>(state);
            }
        }
        return playerState && playerState->Items_Rep.Num() > 12;
    }
    return false;
}

} // namespace

static void __fastcall Run_hkProcessEvent(
    const SDK::UObject* context,
    SDK::UFunction* function,
    void* params) noexcept {
    ProcessEventFunction original =
        gOriginalProcessEvent.load(std::memory_order_relaxed);
    if (!original) return;

    // Dedicated BeginPlay protection precedes dispatcher recursion/quarantine
    // and debug hooks; the original Blueprint must never run for blocked actors.
    const std::uint32_t initialFlags = ResolveFunctionFlagsFast(function);
    if ((initialFlags & FunctionEventBeginPlay) != 0u &&
        vest_light_guard::BlockBeginPlay(context)) return;

    // Debug hot path. With recording stopped and no deny rules this remains one
    // relaxed atomic snapshot load. Live recording aggregates into a fixed
    // lock-free table using only pointer/FName integers and atomics; it never
    // formats names, allocates, locks or sends IPC from ProcessEvent. Deny-list
    // hits are counted atomically and still return before all original dispatch.
    if (DebugFunctionRegistry::Instance().ObserveAndShouldBlock(context, function, params)) {
        return;
    }

    // Preserve SEMOD_EX anti-crash semantics: every ProcessEvent enters the
    // same SafeRunModuleHook -> SafeCallProcessEvent chain unless an explicit
    // movement-update block is enabled. Function classification is already
    // cached per FName, so the disabled feature costs only one relaxed atomic
    // branch beyond work FunctionHook already performs.
    std::uint32_t fastFlags = initialFlags;

    if ((fastFlags & FunctionEventLobbyFreezeCandidate) != 0u &&
        gLobbyFreezeProtectionEnabled.load(std::memory_order_relaxed) &&
        ShouldBlockLobbyFreezeEvent(context, params, fastFlags)) {
        gLobbyFreezeBlockedCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // Anti-lag branches are completely dormant for unrelated UFunctions: only
    // preclassified candidates touch the feature atomics. No GetName/strcmp,
    // allocation, lock, object scan or IPC is introduced on ordinary events.
    if ((fastFlags & FunctionEventAntiLagStringTableKeys) != 0u &&
        gAntiLagSelfEnabled.load(std::memory_order_relaxed) &&
        TrySuppressProfanityStringTableKeys(function, params)) {
        gAntiLagNormalBlockedCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if ((fastFlags & FunctionEventAntiLagCandidate) != 0u &&
        gAntiLagSharedEnabled.load(std::memory_order_relaxed) &&
        IsExactAntiLagCandidateFunction(function, fastFlags)) {
        if ((fastFlags & FunctionEventAntiLagCensorProfanity) != 0u) {
            if (TryBypassCensorProfanityNormal(function, params)) {
                gAntiLagCensorBypassCount.fetch_add(1, std::memory_order_relaxed);
                gAntiLagNormalBlockedCount.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            // Never cancel CensorProfanity with uninitialized out parameters.
            // If ABI validation/copy fails, run the original implementation.
        } else {
            gAntiLagNormalBlockedCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    if ((fastFlags & FunctionEventServerMovementUpdate) != 0u &&
        gServerMovementBlockEnabled.load(std::memory_order_relaxed) &&
        ShouldBlockServerMovementUpdate(context, function, fastFlags)) {
        if ((fastFlags & FunctionEventServerMovementPackedResponse) != 0u) {
            PackedMoveResponseHeader header{};
            if (TryDecodePackedMoveResponseHeader(params, &header)) {
                if (header.AckGoodMove) {
                    // Normal server ACK: preserve stock processing so Unreal
                    // prunes SavedMoves exactly as designed.
                } else {
                    // Correction: the local pawn still has its pre-correction
                    // transform at this point. Publish that exact owner pose
                    // back to the server before suppressing the authoritative
                    // correction, then ACK only the timestamp so SavedMoves is
                    // still pruned without applying NewLoc/NewVel/replay.
                    ReassertOriginalPositionToServer(
                        original, context, fastFlags);
                    if (!SyntheticAckPackedCorrection(
                            original, context, header.TimeStamp)) {
                        gPackedMoveResponseSyntheticAckFailures.fetch_add(
                            1, std::memory_order_relaxed);
                    }
                    gServerMovementBlockedCount.fetch_add(
                        1, std::memory_order_relaxed);
                    return;
                }
            } else {
                // This build's ABI is statically pinned to the game's UE4.27
                // 0x98 packed struct. If a malformed/custom response violates
                // that contract, fail closed for position immunity rather than
                // executing an unknown authoritative correction. The failure
                // counter is diagnostic only and is not touched on normal ACKs.
                gPackedMoveResponseDecodeFailures.fetch_add(
                    1, std::memory_order_relaxed);
                ReassertOriginalPositionToServer(
                    original, context, fastFlags);
                gServerMovementBlockedCount.fetch_add(
                    1, std::memory_order_relaxed);
                return;
            }
        } else {
            ReassertOriginalPositionToServer(original, context, fastFlags);
            gServerMovementBlockedCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    if (!gDispatchWakeRequested.load(std::memory_order_relaxed) &&
        gRuntimeWakeRequested.exchange(false, std::memory_order_acq_rel)) {
        fastFlags |= FunctionEventRuntimeWake;
    }

    ProcessEventHookData data{};
    data.Context = context;
    data.Function = function;
    data.Parms = params;
    data.FunctionFlags = fastFlags;

    // Match SEMOD_EX: GetFullName/current-function setup is outside the module
    // hook SEH; the actual mod hook is protected only by SafeRunModuleHook.
    const auto enclosingSafeState = CrashDetecter::SaveSafeState();
    UnsafeRunProcessEventHook(&data);

    SDK::UFunction* previousProcessEventFunction =
        gCurrentProcessEventFunction;
    gCurrentProcessEventFunction = function;
    const bool previousPending = gProcessEventRegistryPending;
    gProcessEventRegistryPending = true;
    if (!data.Cancel) {
        data.OriginalSucceeded = SafeCallProcessEvent(
            original, context, function, params, &data.OriginalExceptionCode);
    }
    gCurrentProcessEventFunction = previousProcessEventFunction;
    gProcessEventRegistryPending = previousPending;

    if(data.OriginalSucceeded)DebugFunctionRegistry::Instance().ObserveAndShouldBlock(context,function,params,true);
    if (data.OriginalSucceeded && data.RunPostHook) {
        (void)SafeRunPostProcessEventHook(&data);
    }

    CrashDetecter::Get().SetCurrentUFunctionNameBorrowed(
        data.PreviousFunctionName);
    CrashDetecter::RestoreSafeState(enclosingSafeState);
}

void __fastcall FunctionHook::hkProcessEvent(const SDK::UObject* context, SDK::UFunction* function, void* params) noexcept {
    const auto saved = SaveHookThreadState();
    __try { Run_hkProcessEvent(context, function, params); }
    __finally { if (AbnormalTermination()) RestoreHookThreadState(saved); }
}

} // namespace semod
