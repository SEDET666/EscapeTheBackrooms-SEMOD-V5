#include "GameThreadDispatcher.h"
#include "FunctionHook.h"

#include "Console.h"
#include "CrashGuard.h"
#include "CrashDetector.h"
#include "NativeRuntime.h"
#include "WorldResolver.h"
#include "RuntimeResourceCatalog.h"

#include "CoreUObject_classes.hpp"
#include "Engine_classes.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <utility>

namespace semod {
namespace {

constexpr std::size_t kProcessEventIndex = SDK::Offsets::ProcessEventIdx;
constexpr auto kTaskDrainBudget = std::chrono::microseconds(350);

std::int64_t DispatchClockNs() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

thread_local bool gInsideDispatcher = false;
thread_local bool gInsideRuntimeEventHook = false;
thread_local bool gInsideFastCameraUpdate = false;
thread_local SDK::AActor* gExecutionAnchor = nullptr;
thread_local SDK::UWorld* gExecutionWorld = nullptr;

double SteadySeconds() noexcept {
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

SDK::AActor* ResolvePawnAnchor(SDK::AActor* anchor) noexcept {
    if (!anchor) return nullptr;
    if (anchor->IsA(SDK::APlayerController::StaticClass())) {
        auto* controller = static_cast<SDK::APlayerController*>(anchor);
        return controller->AcknowledgedPawn;
    }
    return anchor->IsA(SDK::APawn::StaticClass()) ? anchor : nullptr;
}

SDK::APlayerCameraManager* ResolveCameraManager(SDK::AActor* anchor) noexcept {
    if (!anchor || !anchor->IsA(SDK::APlayerController::StaticClass())) {
        return nullptr;
    }
    return static_cast<SDK::APlayerController*>(anchor)->PlayerCameraManager;
}

bool IsTravelBoundaryFunction(const char* shortName) noexcept {
    if (!shortName || !*shortName) return false;
    return std::strcmp(shortName, "ResetLevel") == 0 ||
        std::strcmp(shortName, "HandleSeamlessTravelStart") == 0 ||
        std::strcmp(shortName, "ClientTravel") == 0 ||
        std::strcmp(shortName, "ClientTravelInternal") == 0 ||
        std::strcmp(shortName, "LocalTravel") == 0 ||
        std::strcmp(shortName, "ServerTravel") == 0 ||
        std::strcmp(shortName, "ServerTravel_ToGameplayMap") == 0 ||
        std::strcmp(shortName, "OnPlayerTravel") == 0 ||
        std::strcmp(shortName, "Create_MapTravel_LoadingScreen") == 0 ||
        std::strcmp(shortName, "OC_Create_MapTravel_Loadingscreen") == 0;
}

} // namespace

GameThreadDispatcher& GameThreadDispatcher::Instance() noexcept {
    static GameThreadDispatcher dispatcher;
    return dispatcher;
}

bool GameThreadDispatcher::IsBindingLive(
    SDK::AActor* anchor,
    SDK::UWorld* world) const noexcept {
    return anchor && world && semod::world::IsLiveActorInWorld(
        anchor, world, SDK::AActor::StaticClass());
}

void GameThreadDispatcher::ResetBindingForWorld(SDK::UWorld* world) noexcept {
    worldGeneration_.fetch_add(1, std::memory_order_acq_rel);
    activeAnchor_.store(nullptr, std::memory_order_release);
    activePawnAnchor_.store(nullptr, std::memory_order_release);
    activeCameraManager_.store(nullptr, std::memory_order_release);
    activeWorld_.store(world, std::memory_order_release);
    gameThreadId_.store(0, std::memory_order_release);
    lastRuntimeTickMs_.store(0, std::memory_order_release);
    runtimePumpIntervalMs_.store(100, std::memory_order_release);
    lastBindingProbeMs_.store(0, std::memory_order_release);
    lastBindingValidationMs_.store(0, std::memory_order_release);
    lastPrimaryAnchorTickMs_.store(0, std::memory_order_release);
    runtimeBootstrapPending_.store(true, std::memory_order_release);
    runtimeResumeCandidateWorld_.store(nullptr, std::memory_order_release);
    runtimeResumeCandidateAnchor_.store(nullptr, std::memory_order_release);
    runtimeResumeCandidateSinceMs_.store(0, std::memory_order_release);
    runtimeResumeCandidateSamples_.store(0, std::memory_order_release);
}

void GameThreadDispatcher::EnterRuntimeQuarantine(
    SDK::UWorld* observedWorld,
    std::uint64_t nowMs,
    std::uint32_t delayMs) noexcept {
    (void)observedWorld;
    const std::uint64_t requestedUntil =
        nowMs + std::max<std::uint32_t>(delayMs, 50u);
    const std::uint64_t existingUntil =
        runtimeQuarantineUntilMs_.load(std::memory_order_acquire);
    // Travel functions can be nested (and some builds emit the same boundary
    // more than once).  Do not keep extending an already active quarantine or
    // clear/reseed the candidate window on every duplicate callback.
    if (runtimeWorldResetPending_.load(std::memory_order_acquire) &&
        existingUntil > nowMs) {
        // Keep the original deadline for duplicate travel callbacks.  Extending
        // it on every ClientTravel/ServerTravel event can starve the recovery
        // sampler indefinitely while the game is still emitting teardown
        // notifications.
        return;
    }
    // Never retain the outgoing viewport world while it is being torn down.
    // Keeping it here lets a transient callback pass the old pointer back into
    // NativeRuntime and causes all world-owned helpers to be rebuilt repeatedly.
    ResetBindingForWorld(nullptr);
    runtimeWorldResetPending_.store(true, std::memory_order_release);
    runtimeQuarantineUntilMs_.store(requestedUntil, std::memory_order_release);
    runtimeBootstrapPending_.store(true, std::memory_order_release);
}

bool GameThreadDispatcher::IsInstalled() const noexcept {
    // This method is called by the named-pipe thread. Never dereference UE
    // objects here: world travel and GC may be running concurrently on the game
    // thread. The game-thread hook owns validation and clears these atomics as
    // soon as a binding becomes stale.
    return FunctionHook::IsEnabled() &&
           activeAnchor_.load(std::memory_order_acquire) != nullptr &&
           activeWorld_.load(std::memory_order_acquire) != nullptr;
}

bool GameThreadDispatcher::HasPendingTasks() const noexcept {
    return pendingTaskCount_.load(std::memory_order_acquire) != 0 &&
        DispatchClockNs() >= nextDispatchReadyNs_.load(std::memory_order_acquire);
}

void GameThreadDispatcher::PublishDispatchReadyLocked() noexcept {
    std::int64_t next = INT64_MAX;
    for (const auto& task : queue_) {
        next = std::min(next, scriptDispatch_.ReadyAt(task->scriptOwner));
        if (next == 0) break;
    }
    nextDispatchReadyNs_.store(next, std::memory_order_release);
    if (!queue_.empty() && DispatchClockNs() >= next) FunctionHook::RequestDispatchWake();
    else FunctionHook::ClearDispatchWake();
}

GameTaskResult GameThreadDispatcher::ConfigureScriptRate(
    const std::string& owner, std::int32_t rate) noexcept {
    try {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_.load(std::memory_order_acquire)) return {false, {}, "game_dispatcher_stopping"};
        if (rate < 0 || !scriptDispatch_.Configure(owner, static_cast<std::uint32_t>(rate)))
            return {false, {}, "script_dispatch_rate_invalid_or_owner_closed"};
        PublishDispatchReadyLocked();
        return {true, "{\"configured\":true,\"calls_per_second\":" + std::to_string(rate) +
            ",\"scheduler\":\"game_thread_dispatcher\"}", {}};
    } catch (...) { return {false, {}, "script_dispatch_configuration_failed"}; }
}

bool GameThreadDispatcher::TryAcquireScriptExecution(const std::string& owner, std::uint32_t units,bool transaction) noexcept {
    std::unique_lock<std::mutex> lock(queueMutex_,std::try_to_lock);
    if(!lock.owns_lock() || stopping_.load(std::memory_order_acquire) || !scriptDispatch_.Registered(owner))return false;
    const auto now=DispatchClockNs();
    if(transaction){const bool acquired=scriptDispatch_.Reserve(owner,now,units);if(acquired)PublishDispatchReadyLocked();return acquired;}
    if(scriptDispatch_.ReadyAt(owner)>now)return false;
    if(units<1 || units>512)return false;
    scriptDispatch_.Acquire(owner,now,units);PublishDispatchReadyLocked();return true;
}

void GameThreadDispatcher::CancelScriptDispatch(const std::string& owner) noexcept {
    try {
        std::lock_guard<std::mutex> lock(queueMutex_);
        scriptDispatch_.Cancel(owner);
        // Cancel queued work immediately. An operation already executing cannot
        // safely be interrupted midway through UObject/ProcessEvent execution.
        for (auto it = queue_.begin(); it != queue_.end();) {
            if ((*it)->scriptOwner != owner) { ++it; continue; }
            auto task = *it;
            it = queue_.erase(it);
            pendingTaskCount_.fetch_sub(1, std::memory_order_acq_rel);
            CompleteTask(task, {false, {}, "script_owner_cancelled"}, 0);
        }
        PublishDispatchReadyLocked();
    } catch (...) {}
}

bool GameThreadDispatcher::IsBoundPumpObject(
    const SDK::UObject* object) const noexcept {
    if (!object) return false;
    return object == activeAnchor_.load(std::memory_order_relaxed) ||
        object == activePawnAnchor_.load(std::memory_order_relaxed) ||
        object == activeCameraManager_.load(std::memory_order_relaxed);
}

bool GameThreadDispatcher::NeedsRuntimePump() const noexcept {
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    const std::uint64_t quarantineUntil =
        runtimeQuarantineUntilMs_.load(std::memory_order_relaxed);
    if (quarantineUntil != 0 && nowMs < quarantineUntil) return false;

    // After injection/travel/reset, request sparse arbitrary-event wake claims
    // until a fresh local controller/pawn is rebound. No UObject is touched by
    // the worker thread; the actual probe remains in ProcessEvent on the game
    // thread.
    if (runtimeBootstrapPending_.load(std::memory_order_relaxed)) return true;
    if (!activeWorld_.load(std::memory_order_relaxed)) return false;

    const std::uint64_t previous =
        lastRuntimeTickMs_.load(std::memory_order_relaxed);
    const std::uint32_t interval = std::max<std::uint32_t>(
        10u, runtimePumpIntervalMs_.load(std::memory_order_relaxed));
    return previous == 0 || nowMs < previous || nowMs - previous >= interval;
}

bool GameThreadDispatcher::HasRuntimeBinding() const noexcept {
    return activeAnchor_.load(std::memory_order_relaxed) != nullptr &&
        activeWorld_.load(std::memory_order_relaxed) != nullptr;
}

SDK::AActor* GameThreadDispatcher::ActiveAnchor() const noexcept {
    std::lock_guard<std::mutex> lock(installMutex_);
    return activeAnchor_.load(std::memory_order_acquire);
}

SDK::UWorld* GameThreadDispatcher::ActiveWorld() const noexcept {
    std::lock_guard<std::mutex> lock(installMutex_);
    return activeWorld_.load(std::memory_order_acquire);
}

SDK::AActor* GameThreadDispatcher::ExecutionAnchor() const noexcept {
    return gInsideDispatcher ? gExecutionAnchor : nullptr;
}

SDK::UWorld* GameThreadDispatcher::ExecutionWorld() const noexcept {
    return gInsideDispatcher ? gExecutionWorld : nullptr;
}

SDK::AActor* GameThreadDispatcher::FindCurrentWorldAnchor(
    SDK::UWorld** world) noexcept {
    SDK::UWorld* currentWorld = semod::world::CurrentGameWorld();
    if (world) *world = currentWorld;
    if (!currentWorld || !currentWorld->OwningGameInstance ||
        currentWorld->OwningGameInstance->LocalPlayers.Num() <= 0 ||
        !currentWorld->OwningGameInstance->LocalPlayers.IsValidIndex(0)) {
        return nullptr;
    }

    SDK::ULocalPlayer* local = currentWorld->OwningGameInstance->LocalPlayers[0];
    SDK::APlayerController* controller = local ? local->PlayerController : nullptr;
    // APlayerController keeps receiving ProcessEvent calls across Possess /
    // UnPossess.  A pawn can stop ticking immediately when Free OCM or track
    // playback switches possession, so using the pawn as the dispatcher
    // anchor deadlocks the very command that is supposed to restore it.
    if (controller && semod::world::IsLiveActorInWorld(
                          controller, currentWorld, SDK::AActor::StaticClass())) {
        return controller;
    }
    SDK::APawn* pawn = controller ? controller->AcknowledgedPawn : nullptr;
    if (pawn && semod::world::IsLiveActorInWorld(
                    pawn, currentWorld, SDK::AActor::StaticClass())) {
        return pawn;
    }
    return nullptr;
}

bool GameThreadDispatcher::FindCurrentWorldAnchorProtected(
    GameThreadDispatcher* dispatcher,
    SDK::AActor** anchor,
    SDK::UWorld** world,
    DWORD* sehCode) noexcept {
    __try {
        *anchor = dispatcher->FindCurrentWorldAnchor(world);
        *sehCode = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *anchor = nullptr;
        *world = nullptr;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::FindCurrentHookObjectProtected(
    SDK::UObject** hookObject,
    SDK::UWorld** world,
    DWORD* sehCode) noexcept {
    __try {
        SDK::UWorld* currentWorld = semod::world::CurrentGameWorld();
        *world = currentWorld;
        *hookObject = currentWorld
            ? static_cast<SDK::UObject*>(currentWorld->OwningGameInstance)
            : nullptr;
        *sehCode = 0;
        return *hookObject != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *hookObject = nullptr;
        *world = nullptr;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::ReadProcessEventTargetProtected(
    SDK::UObject* hookObject,
    void** target,
    DWORD* sehCode) noexcept {
    __try {
        void** vtable = hookObject
            ? reinterpret_cast<void**>(hookObject->VTable)
            : nullptr;
        *target = vtable ? vtable[kProcessEventIndex] : nullptr;
        *sehCode = 0;
        return *target != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *target = nullptr;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::IsCurrentWorldDispatchEventProtected(
    const SDK::UObject* object,
    SDK::UWorld* world,
    bool* eligible,
    DWORD* sehCode) noexcept {
    if (!eligible || !sehCode) return false;
    __try {
        *eligible = false;
        if (!object || !world) {
            *sehCode = 0;
            return true;
        }

        // A live Actor event is a reliable game-thread dispatch point. The
        // OwningGameInstance/World cases cover menus before any Actor has begun
        // Blueprint ticking. This check is used only while an IPC request is
        // waiting for the first binding, never on the steady-state hot path.
        const SDK::UObject* gameInstance =
            static_cast<const SDK::UObject*>(world->OwningGameInstance);
        if (object == world || object == gameInstance) {
            *eligible = true;
        } else if (object->IsA(SDK::AActor::StaticClass())) {
            *eligible = semod::world::IsLiveActorInWorld(
                static_cast<const SDK::AActor*>(object),
                world,
                SDK::AActor::StaticClass());
        } else {
            // Main-menu traffic is often a widget/component ProcessEvent rather
            // than an Actor callback. Follow only a short Outer chain, and only
            // in this throttled pending-request bootstrap path.
            const SDK::UObject* outer = object->Outer;
            for (int depth = 0; outer && depth < 12; ++depth) {
                if (outer == world || outer == gameInstance) {
                    *eligible = true;
                    break;
                }
                if (outer->IsA(SDK::AActor::StaticClass())) {
                    *eligible = semod::world::IsLiveActorInWorld(
                        static_cast<const SDK::AActor*>(outer),
                        world,
                        SDK::AActor::StaticClass());
                    break;
                }
                if (outer->IsA(SDK::ULevel::StaticClass())) {
                    *eligible =
                        static_cast<const SDK::ULevel*>(outer)->OwningWorld == world;
                    break;
                }
                outer = outer->Outer;
            }
        }
        *sehCode = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *eligible = false;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::ResolveCurrentWorldProtected(
    SDK::UWorld** world,
    DWORD* sehCode) noexcept {
    if (!world || !sehCode) return false;
    __try {
        *world = semod::world::CurrentGameWorld();
        *sehCode = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *world = nullptr;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::InstallGlobalHook(
    SDK::UObject* hookObject,
    std::string* error) noexcept {
    void* target = nullptr;
    DWORD sehCode = 0;
    if (!ReadProcessEventTargetProtected(hookObject, &target, &sehCode)) {
        if (error) {
            char buffer[96]{};
            std::snprintf(buffer, sizeof(buffer),
                "process_event_target_seh_0x%08lX",
                static_cast<unsigned long>(sehCode));
            *error = sehCode ? buffer : "process_event_target_missing";
        }
        return false;
    }

    // FunctionHook.cpp owns MinHook creation, enablement, the trampoline and
    // every Safe* boundary. GameThreadDispatcher only supplies the V4
    // equivalent of SEMOD_EX Modules::OnFunctionHook.
    if (!FunctionHook::Initialize(target, error)) {
        return false;
    }
    // SEMOD_EX main/Hooks flow enables the detour after FunctionHook created
    // it.  Keep that as an explicit call instead of relying on a lazy IPC path.
    if (!FunctionHook::Enable(error)) {
        return false;
    }

    LogInfo(
        "Global UObject::ProcessEvent hook is active from OwningGameInstance: target=%p index=%zu.",
        target,
        kProcessEventIndex);
    return true;
}

bool GameThreadDispatcher::EnsureHookInstalled(std::string* error) noexcept {
    std::lock_guard<std::mutex> lock(installMutex_);

    SDK::UObject* hookObject = nullptr;
    SDK::UWorld* currentWorld = nullptr;
    DWORD sehCode = 0;
    if (!FindCurrentHookObjectProtected(
            &hookObject, &currentWorld, &sehCode)) {
        if (error) {
            if (sehCode) {
                char buffer[96]{};
                std::snprintf(buffer, sizeof(buffer),
                    "process_event_hook_anchor_seh_0x%08lX",
                    static_cast<unsigned long>(sehCode));
                *error = buffer;
            } else {
                *error = currentWorld
                    ? "owning_game_instance_not_ready"
                    : "active_game_world_not_ready";
            }
        }
        return false;
    }

    if (!InstallGlobalHook(hookObject, error)) return false;
    if (currentWorld) {
        activeWorld_.store(currentWorld, std::memory_order_release);
    }
    return true;
}

bool GameThreadDispatcher::EnsureInstalled(std::string* error) noexcept {
    std::lock_guard<std::mutex> lock(installMutex_);

    SDK::UObject* hookObject = nullptr;
    SDK::UWorld* hookWorld = nullptr;
    DWORD hookSehCode = 0;
    if (!FindCurrentHookObjectProtected(
            &hookObject, &hookWorld, &hookSehCode)) {
        if (error) {
            if (hookSehCode) {
                char buffer[96]{};
                std::snprintf(buffer, sizeof(buffer),
                    "process_event_hook_anchor_seh_0x%08lX",
                    static_cast<unsigned long>(hookSehCode));
                *error = buffer;
            } else {
                *error = hookWorld
                    ? "owning_game_instance_not_ready"
                    : "active_game_world_not_ready";
            }
        }
        return false;
    }
    if (!InstallGlobalHook(hookObject, error)) return false;

    SDK::AActor* currentAnchor = nullptr;
    SDK::UWorld* currentWorld = nullptr;
    DWORD sehCode = 0;
    if (!FindCurrentWorldAnchorProtected(
            this, &currentAnchor, &currentWorld, &sehCode)) {
        activeAnchor_.store(nullptr, std::memory_order_release);
        activePawnAnchor_.store(nullptr, std::memory_order_release);
        activeCameraManager_.store(nullptr, std::memory_order_release);
        activeWorld_.store(hookWorld, std::memory_order_release);
        gameThreadId_.store(0, std::memory_order_release);
        if (error) {
            char buffer[80]{};
            std::snprintf(buffer, sizeof(buffer),
                "native_anchor_scan_seh_0x%08lX",
                static_cast<unsigned long>(sehCode));
            *error = buffer;
        }
        return false;
    }
    if (!currentWorld) currentWorld = hookWorld;
    if (!currentAnchor) {
        activeWorld_.store(currentWorld, std::memory_order_release);
        activeAnchor_.store(nullptr, std::memory_order_release);
        activePawnAnchor_.store(nullptr, std::memory_order_release);
        activeCameraManager_.store(nullptr, std::memory_order_release);
        if (error) *error = "local_pawn_or_controller_not_ready";
        return false;
    }

    SDK::AActor* previousAnchor =
        activeAnchor_.exchange(currentAnchor, std::memory_order_acq_rel);
    activePawnAnchor_.store(
        ResolvePawnAnchor(currentAnchor), std::memory_order_release);
    activeCameraManager_.store(
        ResolveCameraManager(currentAnchor), std::memory_order_release);
    runtimeBootstrapPending_.store(false, std::memory_order_release);
    runtimeQuarantineUntilMs_.store(0, std::memory_order_release);
    SDK::UWorld* previousWorld =
        activeWorld_.exchange(currentWorld, std::memory_order_acq_rel);
    if (previousAnchor != currentAnchor || previousWorld != currentWorld) {
        gameThreadId_.store(0, std::memory_order_release);
        lastRuntimeTickMs_.store(0, std::memory_order_release);
        runtimePumpIntervalMs_.store(100, std::memory_order_release);
        lastBindingProbeMs_.store(0, std::memory_order_release);
        lastBindingValidationMs_.store(0, std::memory_order_release);
        lastPrimaryAnchorTickMs_.store(0, std::memory_order_release);
        LogInfo(
            "Native dispatcher binding: anchor=%s index=%d world=%p (previous=%p/%p).",
            currentAnchor->GetName().c_str(),
            currentAnchor->Index,
            static_cast<void*>(currentWorld),
            static_cast<void*>(previousAnchor),
            static_cast<void*>(previousWorld));
    }
    return true;
}

void GameThreadDispatcher::Shutdown() noexcept {
    stopping_.store(true, std::memory_order_release);
    std::deque<std::shared_ptr<PendingTask>> cancelled;
    { std::lock_guard<std::mutex> lock(queueMutex_); cancelled.swap(queue_); scriptDispatch_.Clear(); nextDispatchReadyNs_.store(0, std::memory_order_release); pendingTaskCount_.store(0, std::memory_order_release); }
    for (const auto& task : cancelled) CompleteTask(task, {false, {}, "game_dispatcher_shutdown"}, 0);
    std::lock_guard<std::mutex> lock(installMutex_);
    activeAnchor_.store(nullptr, std::memory_order_release);
    activePawnAnchor_.store(nullptr, std::memory_order_release);
    activeCameraManager_.store(nullptr, std::memory_order_release);
    activeWorld_.store(nullptr, std::memory_order_release);
    gameThreadId_.store(0, std::memory_order_release);
    pendingTaskCount_.store(0, std::memory_order_release);
    lastRuntimeTickMs_.store(0, std::memory_order_release);
    runtimePumpIntervalMs_.store(100, std::memory_order_release);
    lastBindingProbeMs_.store(0, std::memory_order_release);
    lastBindingValidationMs_.store(0, std::memory_order_release);
    lastPrimaryAnchorTickMs_.store(0, std::memory_order_release);
    runtimeQuarantineUntilMs_.store(0, std::memory_order_release);
    runtimeResumeCandidateWorld_.store(nullptr, std::memory_order_release);
    runtimeResumeCandidateAnchor_.store(nullptr, std::memory_order_release);
    runtimeResumeCandidateSinceMs_.store(0, std::memory_order_release);
    runtimeResumeCandidateSamples_.store(0, std::memory_order_release);
    runtimeWorldResetPending_.store(false, std::memory_order_release);
    lastRuntimeFaultReportMs_.store(0, std::memory_order_release);
    lastDispatcherFaultWarningMs_.store(0, std::memory_order_release);
    runtimeBootstrapPending_.store(true, std::memory_order_release);
    dispatchInProgress_.store(false, std::memory_order_release);
    FunctionHook::ClearDispatchWake();
}

bool GameThreadDispatcher::Invoke(
    std::function<GameTaskResult()> work,
    GameTaskResult* result,
    DWORD timeoutMs,
    std::string* error,
    const char* taskName,
    const std::string& scriptOwner) noexcept {
    if (IsGameThread()) { if(error)*error="game_thread_cannot_wait_for_dispatch"; return false; }
    if (stopping_.load(std::memory_order_acquire)) { if(error)*error="game_dispatcher_stopping"; return false; }
    if (!work) {
        if (error) *error = "empty_game_task";
        return false;
    }

    // Invoke runs on the pipe worker thread. The previous implementation called
    // EnsureInstalled() here, which walked UWorld, LocalPlayers and Actors while
    // the game thread could be tearing them down during travel. That is exactly
    // the use-after-destroy window behind the MainMenuMap -> Lobby crash. Only
    // the ProcessEvent hook may discover/rebind UE objects; this thread merely
    // snapshots atomics and queues work for a validated game-thread execution.
    if (!FunctionHook::IsEnabled()) {
        if (error) *error = "process_event_hook_not_ready";
        return false;
    }

    const auto expectedGeneration = worldGeneration_.load(std::memory_order_acquire);
    SDK::AActor* expectedAnchor = activeAnchor_.load(std::memory_order_acquire);
    SDK::UWorld* expectedWorld = activeWorld_.load(std::memory_order_acquire);

    // A pipe request is also the wake-up signal for initial game-thread
    // binding. Do not reject it merely because the local controller has not
    // emitted a Blueprint ReceiveTick/BeginPlay event. The global ProcessEvent
    // hook will acquire a live anchor from a qualified current-world event and
    // then drain this queued task. The pipe thread still never dereferences UE
    // objects, preserving the world-travel crash fix.
    auto task = std::make_shared<PendingTask>(
        std::move(work), taskName && *taskName ? taskName : "unnamed",
        expectedAnchor, expectedWorld);
    task->expectedGeneration = expectedGeneration;
    task->scriptOwner = scriptOwner;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (!scriptOwner.empty() && !scriptDispatch_.Registered(scriptOwner)) {
            if (error) *error = "script_dispatch_rate_not_configured_or_owner_closed";
            return false;
        }
        task->ownerCancelled = scriptDispatch_.CancellationSignal(scriptOwner);
        if (stopping_.load(std::memory_order_acquire) || queue_.size() >= 128) {
            if(error)*error="game_dispatch_queue_full_or_stopping"; return false;
        }
        queue_.push_back(task);
        pendingTaskCount_.fetch_add(1, std::memory_order_release);
        PublishDispatchReadyLocked();
    }

    std::unique_lock<std::mutex> lock(task->mutex);
    const bool completed = task->completed.wait_for(
        lock, std::chrono::milliseconds(timeoutMs), [&task] { return task->done; });
    if (!completed) {
        task->cancelled = true;
        if (error) {
            *error = gameThreadId_.load(std::memory_order_acquire) == 0
                ? "game_thread_dispatch_timeout_anchor_not_ticking"
                : "game_thread_dispatch_timeout";
        }
        return false;
    }
    if (task->sehCode != 0) {
        if (error) {
            char buffer[96]{};
            std::snprintf(buffer, sizeof(buffer), "game_task_seh_0x%08lX_task_%s",
                static_cast<unsigned long>(task->sehCode), task->name.c_str());
            *error = buffer;
        }
        return false;
    }
    if (result) *result = std::move(task->result);
    return true;
}

bool GameThreadDispatcher::RunRuntimeTickProtected(
    SDK::UWorld* world,
    double nowSeconds,
    DWORD* sehCode) noexcept {
    __try {
        if (!world) {
            *sehCode = 0;
            return true;
        }
        // Binding/world identity is validated by the lifecycle/500 ms lane.
        // Resolving GEngine->World on every 10/100 Hz pump reintroduced a
        // synchronous main-thread walk and periodic visual hitching.
        NativeRuntime::Instance().Tick(world, nowSeconds);
        *sehCode = 0;
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::ValidateRuntimeBindingProtected(
    SDK::AActor* anchor,
    SDK::UWorld* world,
    bool* valid,
    DWORD* sehCode) noexcept {
    if (!valid || !sehCode) return false;
    __try {
        *valid = false;
        SDK::UWorld* currentWorld = semod::world::CurrentGameWorld();
        if (!anchor || !world || currentWorld != world ||
            !semod::world::IsLiveActorInWorld(
                anchor, world, SDK::AActor::StaticClass()) ||
            !world->OwningGameInstance ||
            world->OwningGameInstance->LocalPlayers.Num() <= 0 ||
            !world->OwningGameInstance->LocalPlayers.IsValidIndex(0)) {
            *sehCode = 0;
            return true;
        }

        SDK::ULocalPlayer* local =
            world->OwningGameInstance->LocalPlayers[0];
        SDK::APlayerController* controller =
            local ? local->PlayerController : nullptr;
        if (!controller ||
            !semod::world::IsLiveActorInWorld(
                controller, world, SDK::AActor::StaticClass()) ||
            controller->SeamlessTravelCount !=
                controller->LastCompletedSeamlessTravelCount) {
            *sehCode = 0;
            return true;
        }

        SDK::AActor* pawn = controller->AcknowledgedPawn;
        *valid = anchor == controller || (pawn && anchor == pawn);
        *sehCode = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *valid = false;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool GameThreadDispatcher::RunRuntimeEventHookProtected(
    SDK::UObject* object,
    SDK::UFunction* function,
    void* params,
    const char* functionName,
    bool* cancel,
    DWORD* sehCode) noexcept {
    __try {
        *cancel = NativeRuntime::Instance().OnProcessEvent(
            object, function, params, functionName);
        *sehCode = 0;
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        // SEMOD_EX FunctionHook cancels the intercepted call when the mod hook
        // itself faults. Letting the original call continue after corrupted
        // parameters defeats the anti-crash guard.
        *cancel = true;
        *sehCode = GetExceptionCode();
        return false;
    }
}

bool RunFastCameraUpdateProtected(
    SDK::UObject* object,
    SDK::UFunction* function,
    SDK::UWorld* world,
    DWORD* sehCode) noexcept {
    __try {
        NativeRuntime::Instance().UpdateThirdPersonCameraAfterEvent(
            object, function, world);
        *sehCode = 0;
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        *sehCode = GetExceptionCode();
        return false;
    }
}


bool GameThreadDispatcher::RunDispatcherPreHookProtected(
    FunctionHookEvent* event,
    DWORD* sehCode) noexcept {
    if (!event || !sehCode) return false;
    __try {
        UnsafeRunProcessEventHook(event);
        *sehCode = 0;
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        *sehCode = GetExceptionCode();
        // A dispatcher/scheduler fault must never cancel the game's innocent
        // ProcessEvent. Specific NativeRuntime calls have their own guarded
        // boundaries and reports; this outer envelope exists only to quarantine
        // stale travel-time pointers before they reach SEMOD_EX SafeRunModuleHook.
        event->cancel = false;
        return false;
    }
}

bool GameThreadDispatcher::RunDispatcherPostHookProtected(
    FunctionHookEvent* event,
    DWORD* sehCode) noexcept {
    if (!event || !sehCode) return false;
    __try {
        UnsafeRunPostProcessEventHook(event);
        *sehCode = 0;
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        *sehCode = GetExceptionCode();
        return false;
    }
}

void GameThreadDispatcher::OnFunctionHook(FunctionEvent* event) {
    DWORD sehCode = 0;
    if (RunDispatcherPreHookProtected(event, &sehCode)) return;

    GameThreadDispatcher& dispatcher = Instance();
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    // The exception may have occurred after the dispatcher claimed its guard or
    // installed thread-local execution pointers. Always unwind those manually;
    // otherwise one travel-time fault permanently leaves dispatchInProgress set
    // and the pipe remains connected while every later command times out.
    gExecutionWorld = nullptr;
    gExecutionAnchor = nullptr;
    gInsideDispatcher = false;
    gInsideRuntimeEventHook = false;
    gInsideFastCameraUpdate = false;
    dispatcher.dispatchInProgress_.store(false, std::memory_order_release);
    dispatcher.EnterRuntimeQuarantine(nullptr, nowMs, 1000);
    (void)CrashGuard::ConsumeThreadSnapshot();

    const std::uint64_t previous =
        dispatcher.lastDispatcherFaultWarningMs_.load(std::memory_order_relaxed);
    if (previous == 0 || nowMs < previous || nowMs - previous >= 5000) {
        dispatcher.lastDispatcherFaultWarningMs_.store(
            nowMs, std::memory_order_relaxed);
        LogWarning(
            "SEMOD dispatcher isolated SEH 0x%08lX during world transition; original ProcessEvent continues and runtime will rebind.",
            static_cast<unsigned long>(sehCode));
    }
}

void GameThreadDispatcher::OnPostFunctionHook(FunctionEvent* event) {
    DWORD sehCode = 0;
    if (RunDispatcherPostHookProtected(event, &sehCode)) return;

    GameThreadDispatcher& dispatcher = Instance();
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    // The exception may have occurred after the dispatcher claimed its guard or
    // installed thread-local execution pointers. Always unwind those manually;
    // otherwise one travel-time fault permanently leaves dispatchInProgress set
    // and the pipe remains connected while every later command times out.
    gExecutionWorld = nullptr;
    gExecutionAnchor = nullptr;
    gInsideDispatcher = false;
    gInsideRuntimeEventHook = false;
    gInsideFastCameraUpdate = false;
    dispatcher.dispatchInProgress_.store(false, std::memory_order_release);
    dispatcher.EnterRuntimeQuarantine(nullptr, nowMs, 1000);
    (void)CrashGuard::ConsumeThreadSnapshot();

    const std::uint64_t previous =
        dispatcher.lastDispatcherFaultWarningMs_.load(std::memory_order_relaxed);
    if (previous == 0 || nowMs < previous || nowMs - previous >= 5000) {
        dispatcher.lastDispatcherFaultWarningMs_.store(
            nowMs, std::memory_order_relaxed);
        LogWarning(
            "SEMOD post-dispatch isolated SEH 0x%08lX; runtime will rebind.",
            static_cast<unsigned long>(sehCode));
    }
}

void GameThreadDispatcher::UnsafeRunProcessEventHook(
    FunctionHookEvent* event) {
    if (!event || !event->context || !event->function) {
        CrashDetector::Instance().SetCurrentUFunctionName("Unknown");
        if (event) event->cancel = true;
        return;
    }

    const std::uint32_t flags = event->functionFlags;
    const bool receiveTick =
        (flags & FunctionEventReceiveTick) != 0;
    const bool driveCandidate =
        (flags & FunctionEventDrive) != 0 &&
        NativeRuntime::IsDriveHookEnabled() &&
        NativeRuntime::ShouldDispatchDriveHook(
            const_cast<SDK::UObject*>(event->context),
            event->function,
            event->functionName);
    const bool runtimeCandidate =
        (flags & FunctionEventRuntimeCandidate) != 0 || driveCandidate;
    const bool worldLifecycle =
        (flags & FunctionEventWorldLifecycle) != 0;
    const bool cameraFrame =
        (flags & FunctionEventCameraFrame) != 0;
    const bool runtimeWakeEvent =
        (flags & FunctionEventRuntimeWake) != 0;

    GameThreadDispatcher& dispatcher = Instance();
    const bool hasPendingTasks = dispatcher.HasPendingTasks();
    const SDK::UObject* object = event->context;
    const bool thirdPersonBoundFrame =
        NativeRuntime::IsThirdPersonFrameHookEnabled() &&
        dispatcher.IsBoundPumpObject(object);
    bool runtimePumpDue = dispatcher.NeedsRuntimePump();
    if (!receiveTick && !runtimeCandidate && !worldLifecycle && !cameraFrame &&
        !runtimeWakeEvent && !hasPendingTasks && !thirdPersonBoundFrame) {
        return;
    }

    SDK::UFunction* function = event->function;
    void* params = event->params;
    const char* functionName = event->functionName
        ? event->functionName
        : "Unknown";
    const char* functionFullName = event->functionFullName
        ? event->functionFullName
        : functionName;
    const std::uint64_t eventNowMs =
        static_cast<std::uint64_t>(GetTickCount64());

    // Explicit travel/reset calls are lifecycle barriers, never runtime pump
    // clocks. Clear only transient UE bindings, keep the user's persisted
    // feature switches, and rebind/replay after the new world has stabilized.
    const bool preLoadMap=std::strcmp(functionName,"OnPreLoadMap")==0 &&
        object->IsA(SDK::UGameInstance::StaticClass());
    if (preLoadMap || IsTravelBoundaryFunction(functionName)) {
        // Release reflection references while old objects are still valid, BEFORE
        // LoadMap GC. Do not wait for OnWorldTransitionBegin on the new world.
        runtime_catalog::OnTravelBoundary();
        if(preLoadMap)world::NotifyMapLoadBegin();
        dispatcher.EnterRuntimeQuarantine(nullptr, eventNowMs, 75);
        return;
    }

    // Quarantine is a hard barrier.  Lifecycle ProcessEvent traffic can arrive
    // while the outgoing world is still being destroyed; allowing it to
    // immediately rebind would run NativeRuntime against that half-torn-down
    // world and repeatedly retrigger map-owned initialization.
    const std::uint64_t quarantineUntil =
        dispatcher.runtimeQuarantineUntilMs_.load(std::memory_order_acquire);
    if (quarantineUntil != 0 && eventNowMs < quarantineUntil) {
        return;
    }

    SDK::AActor* activeAnchor =
        dispatcher.activeAnchor_.load(std::memory_order_relaxed);
    SDK::AActor* activePawn =
        dispatcher.activePawnAnchor_.load(std::memory_order_relaxed);
    SDK::APlayerCameraManager* activeCamera =
        dispatcher.activeCameraManager_.load(std::memory_order_relaxed);
    SDK::UWorld* activeWorld =
        dispatcher.activeWorld_.load(std::memory_order_relaxed);

    // Do not resolve/validate UWorld for every Blueprint ReceiveTick. A level can
    // issue thousands of those per frame; doing VirtualQuery + Outer walking on
    // each event was the regression that reduced 144 FPS to roughly 60 FPS.
    // Only the local anchor, lifecycle rebinding, a queued command, or a due
    // runtime pump enters the bounded world-validation lane.
    const bool primaryTickCandidate = receiveTick && object == activeAnchor;
    const bool pawnTickCandidate = receiveTick && object == activePawn;

    bool lifecycleAnchorCandidate = false;
    if (worldLifecycle && (!activeAnchor ||
        object == activeAnchor || object == activePawn)) {
        lifecycleAnchorCandidate =
            object->IsA(SDK::APlayerController::StaticClass()) ||
            object->IsA(SDK::APawn::StaticClass());
    }

    bool missingAnchorTickCandidate = false;
    if (!activeAnchor && receiveTick) {
        missingAnchorTickCandidate =
            object->IsA(SDK::APlayerController::StaticClass()) ||
            object->IsA(SDK::APawn::StaticClass());
    }

    const bool cameraFrameCandidate = cameraFrame && object == activeCamera;
    // Most Backrooms builds expose the real render-frame clock as
    // APlayerCameraManager.ReceiveTick rather than BlueprintUpdateCamera.
    // Treat it as a camera-only frame event; otherwise third person falls back
    // to the 10/100 Hz maintenance lane and visibly judders.
    const bool cameraManagerTickCandidate = receiveTick && object == activeCamera;
    const bool boundPumpEvent = primaryTickCandidate || pawnTickCandidate ||
        cameraFrameCandidate || cameraManagerTickCandidate;
    const std::uint64_t previousValidation =
        dispatcher.lastBindingValidationMs_.load(std::memory_order_relaxed);
    const bool periodicValidationDue = boundPumpEvent &&
        (previousValidation == 0 || eventNowMs < previousValidation ||
         eventNowMs - previousValidation >= 1500);
    // A steady-state runtime wake is only a scheduler signal. Resolving the
    // viewport world for every wake amplified transient viewport pointers into
    // repeated world rebinding. Bootstrap wakes still qualify the first
    // binding; lifecycle callbacks and sparse bound validation handle travel.
    const bool runtimeBootstrapNeedsValidation = runtimeWakeEvent &&
        (!activeAnchor || !activeWorld ||
         dispatcher.gameThreadId_.load(std::memory_order_relaxed) == 0);
    // A queued IPC task is not, by itself, evidence that the viewport/world
    // changed.  Once a binding is live, every getter/setter would otherwise
    // walk GEngine->GameViewport and compare transient menu worlds.  That was
    // the direct cause of the repeated MainMenuMap rebinds after UI connect.
    // Only a task waiting for the first binding (or a binding that has already
    // disappeared) needs the expensive world-validation lane.
    const bool pendingNeedsValidation = hasPendingTasks &&
        (!activeAnchor || !activeWorld);
    const bool needsWorldValidation = lifecycleAnchorCandidate ||
        missingAnchorTickCandidate || pendingNeedsValidation ||
        runtimeBootstrapNeedsValidation || periodicValidationDue;

    SDK::UWorld* currentWorld = activeWorld;

    if (needsWorldValidation) {
        DWORD worldResolveSeh = 0;
        SDK::UWorld* resolvedWorld = nullptr;
        if (!ResolveCurrentWorldProtected(&resolvedWorld, &worldResolveSeh)) {
            dispatcher.EnterRuntimeQuarantine(nullptr, eventNowMs, 1000);
            return;
        }
        currentWorld = resolvedWorld;
        const bool worldPointerChanged = currentWorld != activeWorld;
        // A bound object currently delivering ProcessEvent is already a live
        // game-thread witness. Periodic validation only compares the current
        // viewport-world pointer; the expensive VirtualQuery/Outer liveness
        // walk is reserved for lifecycle changes or an actual queued action.
        const bool bindingNeedsValidation = !worldPointerChanged &&
            activeAnchor && activeWorld &&
            (hasPendingTasks || lifecycleAnchorCandidate);
        const bool cachedBindingInvalid = bindingNeedsValidation &&
            !dispatcher.IsBindingLive(activeAnchor, activeWorld);

        dispatcher.lastBindingValidationMs_.store(
            eventNowMs, std::memory_order_relaxed);
        if (worldPointerChanged || cachedBindingInvalid) {
            dispatcher.ResetBindingForWorld(currentWorld);
            activeAnchor = nullptr;
            activePawn = nullptr;
            activeWorld = currentWorld;
        }
    }

    bool primaryTick = receiveTick && object == activeAnchor;
    if (primaryTick) {
        dispatcher.lastPrimaryAnchorTickMs_.store(
            eventNowMs, std::memory_order_relaxed);
    }
    const std::uint64_t lastPrimaryTick =
        dispatcher.lastPrimaryAnchorTickMs_.load(std::memory_order_relaxed);
    bool pawnFallbackTick = receiveTick && object == activePawn &&
        (lastPrimaryTick == 0 || eventNowMs < lastPrimaryTick ||
         eventNowMs - lastPrimaryTick >= 100);
    bool localTick = primaryTick || pawnFallbackTick;

    // Any waiting IPC request may use one qualified current-world
    // ProcessEvent as a wake point. This is intentionally broader than the
    // controller/pawn Tick lane: several maps never deliver a classified
    // Blueprint event on those objects. The broad path is active only while a
    // request is queued and disappears immediately after one command drains.
    bool pendingDispatchEvent = false;
    if (hasPendingTasks && currentWorld && !gInsideDispatcher) {
        const DWORD knownThread =
            dispatcher.gameThreadId_.load(std::memory_order_acquire);
        if (knownThread != 0 && knownThread == GetCurrentThreadId() &&
            activeAnchor && activeWorld == currentWorld) {
            // We already learned the UE game thread from a validated callback;
            // no UObject walk is needed for subsequent command wake-ups.
            pendingDispatchEvent = true;
        } else {
            const std::uint64_t previousProbe =
                dispatcher.lastBindingProbeMs_.load(std::memory_order_relaxed);
            const bool qualificationDue = previousProbe == 0 ||
                eventNowMs < previousProbe || eventNowMs - previousProbe >= 10;
            if (qualificationDue) {
                DWORD eligibilitySeh = 0;
                if (!IsCurrentWorldDispatchEventProtected(
                        object, currentWorld, &pendingDispatchEvent,
                        &eligibilitySeh) || !pendingDispatchEvent) {
                    dispatcher.lastBindingProbeMs_.store(
                        eventNowMs, std::memory_order_relaxed);
                }
            }
        }
    }

    bool runtimeDispatchEvent = false;
    if (runtimeWakeEvent && currentWorld && !gInsideDispatcher) {
        const DWORD knownThread =
            dispatcher.gameThreadId_.load(std::memory_order_acquire);
        if (knownThread != 0 && knownThread == GetCurrentThreadId() &&
            activeAnchor && activeWorld == currentWorld) {
            // Steady-state lifecycle maintenance already runs on the validated
            // UE game thread. Avoid a live-Actor/Outer walk at 10/100 Hz; only
            // bootstrap or post-travel callbacks need the protected qualifier.
            runtimeDispatchEvent = true;
        } else {
            DWORD eligibilitySeh = 0;
            (void)IsCurrentWorldDispatchEventProtected(
                object, currentWorld, &runtimeDispatchEvent, &eligibilitySeh);
        }
    }

    const bool pendingBootstrapEvent = !activeAnchor && pendingDispatchEvent;
    const bool runtimeBootstrapEvent = !activeAnchor && runtimeDispatchEvent;

    // Normal rebinding remains restricted to the local controller/pawn. The
    // pendingBootstrapEvent exception is active only until the first waiting
    // command establishes a valid game-thread anchor.
    const bool shouldProbeBinding = lifecycleAnchorCandidate || localTick ||
        missingAnchorTickCandidate || pendingBootstrapEvent ||
        runtimeBootstrapEvent;
    if (shouldProbeBinding && currentWorld && !gInsideDispatcher) {
        const std::uint64_t previousProbe =
            dispatcher.lastBindingProbeMs_.load(std::memory_order_relaxed);
        const bool regularProbeDue = previousProbe == 0 ||
            eventNowMs < previousProbe ||
            eventNowMs - previousProbe >=
                (dispatcher.runtimeBootstrapPending_.load(std::memory_order_relaxed) ? 16u : 250u);
        const bool probeDue = pendingBootstrapEvent || runtimeBootstrapEvent ||
            regularProbeDue;
        if (probeDue) {
            bool expected = false;
            if (dispatcher.dispatchInProgress_.compare_exchange_strong(
                    expected, true, std::memory_order_acq_rel)) {
                dispatcher.lastBindingProbeMs_.store(
                    eventNowMs, std::memory_order_relaxed);
                SDK::AActor* refreshedAnchor = nullptr;
                SDK::UWorld* refreshedWorld = nullptr;
                DWORD probeSeh = 0;
                bool refreshedReady = false;
                DWORD refreshedReadySeh = 0;
                const bool foundRefreshed =
                    FindCurrentWorldAnchorProtected(
                        &dispatcher,
                        &refreshedAnchor,
                        &refreshedWorld,
                        &probeSeh) &&
                    refreshedAnchor && refreshedWorld == currentWorld &&
                    ValidateRuntimeBindingProtected(
                        refreshedAnchor, refreshedWorld,
                        &refreshedReady, &refreshedReadySeh) &&
                    refreshedReady;
                if (foundRefreshed) {
                    // Require the exact same world+anchor to remain valid for
                    // at least three samples over 50 ms after a quarantine.
                    // This rejects outgoing worlds that briefly expose a live
                    // controller during seamless travel/GC teardown.
                    const bool bootstrapRecovery =
                        dispatcher.runtimeBootstrapPending_.load(
                            std::memory_order_acquire);
                    bool stableEnough = true;
                    if (bootstrapRecovery) {
                        SDK::UWorld* candidateWorld =
                            dispatcher.runtimeResumeCandidateWorld_.load(
                                std::memory_order_relaxed);
                        SDK::AActor* candidateAnchor =
                            dispatcher.runtimeResumeCandidateAnchor_.load(
                                std::memory_order_relaxed);
                        if (candidateWorld != refreshedWorld ||
                            candidateAnchor != refreshedAnchor) {
                            dispatcher.runtimeResumeCandidateWorld_.store(
                                refreshedWorld, std::memory_order_relaxed);
                            dispatcher.runtimeResumeCandidateAnchor_.store(
                                refreshedAnchor, std::memory_order_relaxed);
                            dispatcher.runtimeResumeCandidateSinceMs_.store(
                                eventNowMs, std::memory_order_relaxed);
                            dispatcher.runtimeResumeCandidateSamples_.store(
                                1, std::memory_order_relaxed);
                            stableEnough = false;
                        } else {
                            const std::uint64_t since =
                                dispatcher.runtimeResumeCandidateSinceMs_.load(
                                    std::memory_order_relaxed);
                            const std::uint32_t samples =
                                dispatcher.runtimeResumeCandidateSamples_.fetch_add(
                                    1, std::memory_order_relaxed) + 1;
                            stableEnough = samples >= 3 && since != 0 &&
                                eventNowMs >= since &&
                                eventNowMs - since >= 50;
                        }
                    }
                    if (!stableEnough) {
                        dispatcher.dispatchInProgress_.store(
                            false, std::memory_order_release);
                        return;
                    }
                    if (dispatcher.runtimeWorldResetPending_.exchange(
                            false, std::memory_order_acq_rel)) {
                        // This is a validated current-world game-thread
                        // callback, so it is the only safe place to clear
                        // NativeRuntime's world-owned pointers.
                        NativeRuntime::Instance().OnWorldTransitionBegin();
                    }
                    if (activeAnchor != refreshedAnchor ||
                        activeWorld != refreshedWorld) {
                        dispatcher.ResetBindingForWorld(refreshedWorld);
                    }
                    dispatcher.lastBindingProbeMs_.store(
                        eventNowMs, std::memory_order_relaxed);
                    activeAnchor = refreshedAnchor;
                    activePawn = ResolvePawnAnchor(refreshedAnchor);
                    activeCamera = ResolveCameraManager(refreshedAnchor);
                    activeWorld = refreshedWorld;
                    dispatcher.activeAnchor_.store(
                        refreshedAnchor, std::memory_order_release);
                    dispatcher.activePawnAnchor_.store(
                        activePawn, std::memory_order_release);
                    dispatcher.activeCameraManager_.store(
                        activeCamera, std::memory_order_release);
                    dispatcher.activeWorld_.store(
                        refreshedWorld, std::memory_order_release);
                    dispatcher.runtimeBootstrapPending_.store(
                        false, std::memory_order_release);
                    dispatcher.runtimeQuarantineUntilMs_.store(
                        0, std::memory_order_release);
                    // Lifecycle/Tick probes and pending-bootstrap probes are
                    // both qualified current-world ProcessEvent callbacks, so
                    // the current thread is a valid game-thread pump.
                    dispatcher.gameThreadId_.store(
                        GetCurrentThreadId(), std::memory_order_release);
                    if (pendingBootstrapEvent || runtimeBootstrapEvent) {
                        LogInfo(
                            "%s game-thread bootstrap binding acquired: anchor=%p world=%p.",
                            pendingBootstrapEvent ? "IPC" : "Runtime",
                            static_cast<void*>(refreshedAnchor),
                            static_cast<void*>(refreshedWorld));
                    }

                    primaryTick = receiveTick && object == activeAnchor;
                    if (primaryTick) {
                        dispatcher.lastPrimaryAnchorTickMs_.store(
                            eventNowMs, std::memory_order_relaxed);
                    }
                    const std::uint64_t refreshedLastPrimary =
                        dispatcher.lastPrimaryAnchorTickMs_.load(
                            std::memory_order_relaxed);
                    pawnFallbackTick = receiveTick && object == activePawn &&
                        (refreshedLastPrimary == 0 ||
                         eventNowMs < refreshedLastPrimary ||
                         eventNowMs - refreshedLastPrimary >= 100);
                    localTick = primaryTick || pawnFallbackTick;
                }
                dispatcher.dispatchInProgress_.store(
                    false, std::memory_order_release);
            }
        }
    }

    runtimePumpDue = dispatcher.NeedsRuntimePump();
    const bool bindingReady = activeAnchor && activeWorld &&
        currentWorld == activeWorld;

    bool scheduledDispatchPoint = false;
    if ((hasPendingTasks || runtimePumpDue) && !gInsideDispatcher &&
        bindingReady) {
        const DWORD currentThread = GetCurrentThreadId();
        const DWORD knownGameThread =
            dispatcher.gameThreadId_.load(std::memory_order_acquire);
        if (knownGameThread != 0) {
            // A validated callback on the known game thread may drain a queued
            // command even when the local controller/pawn emits no Blueprint
            // Tick in this map. Periodic runtime maintenance remains restricted
            // to the bound frame clocks, so this does not reintroduce the global
            // ProcessEvent frame-rate tax.
            scheduledDispatchPoint = currentThread == knownGameThread &&
                (boundPumpEvent || (hasPendingTasks && pendingDispatchEvent) ||
                 (runtimeWakeEvent && runtimeDispatchEvent));
        } else {
            // Before the first local lifecycle/Tick identifies the game thread,
            // prefer the bound controller/pawn. For a waiting IPC command only,
            // permit one live-Actor qualification so MainMenu/Lobby commands do
            // not stall; this path is never paid during steady-state rendering.
            bool activeWorldActorEvent =
                object == activeAnchor || object == activePawn;
            if (!activeWorldActorEvent && hasPendingTasks && object &&
                object->IsA(SDK::AActor::StaticClass())) {
                activeWorldActorEvent = semod::world::IsLiveActorInWorld(
                    static_cast<const SDK::AActor*>(object),
                    activeWorld,
                    SDK::AActor::StaticClass());
            }
            scheduledDispatchPoint = activeWorldActorEvent ||
                (hasPendingTasks && pendingDispatchEvent) ||
                (runtimeWakeEvent && runtimeDispatchEvent);
        }
    }

    const bool shouldDispatch = bindingReady &&
        (localTick || cameraFrameCandidate || scheduledDispatchPoint);
    if (!gInsideDispatcher && shouldDispatch) {
        bool expected = false;
        if (dispatcher.dispatchInProgress_.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel)) {
            // Revalidate only at the actual 20/100 Hz pump boundary, not on
            // every ProcessEvent. This is where stale world pointers matter.
            // World/binding validation is performed at lifecycle events and at
            // most once every 500 ms. Never resolve UWorld or walk Actor outers
            // on the 10/100 Hz maintenance boundary.
            const bool stillCurrent = activeAnchor && activeWorld &&
                (!needsWorldValidation || currentWorld == activeWorld);
            if (stillCurrent) {
                gInsideDispatcher = true;
                gExecutionAnchor = activeAnchor;
                gExecutionWorld = activeWorld;
                dispatcher.gameThreadId_.store(
                    GetCurrentThreadId(), std::memory_order_relaxed);

                // Never combine a queued command and periodic maintenance in
                // the same render frame. Cached Getter traffic does not reach
                // this lane; a real action gets the frame to itself, while the
                // next ProcessEvent performs the deferred maintenance slice.
                if (hasPendingTasks) {
                    dispatcher.DrainPending();
                    dispatcher.runtimePumpIntervalMs_.store(
                        NativeRuntime::Instance().RecommendedPumpIntervalMs(),
                        std::memory_order_relaxed);
                } else if (runtimePumpDue) {
                    bool runtimeBindingValid = false;
                    DWORD validationSeh = 0;
                    const bool validationCompleted =
                        ValidateRuntimeBindingProtected(
                            activeAnchor, activeWorld,
                            &runtimeBindingValid, &validationSeh);
                    if (!validationCompleted || !runtimeBindingValid) {
                        // Expected during ReadyToEndMatch/seamless travel. Do
                        // not mislabel the innocent triggering UFunction as a
                        // crash and do not retry NativeRuntime::Tick on every
                        // subsequent ProcessEvent. Persisted state is retained
                        // and replayed after a fresh binding is acquired.
                        dispatcher.EnterRuntimeQuarantine(
                            nullptr,
                            static_cast<std::uint64_t>(GetTickCount64()),
                            validationCompleted ? 75 : 1000);
                        activeAnchor = nullptr;
                        activePawn = nullptr;
                        activeCamera = nullptr;
                        activeWorld = nullptr;
                        localTick = false;
                    } else {
                        DWORD tickSeh = 0;
                        if (!RunRuntimeTickProtected(
                                activeWorld, SteadySeconds(), &tickSeh)) {
                            const auto snapshot =
                                CrashGuard::ConsumeThreadSnapshot();
                            const std::uint64_t faultNow =
                                static_cast<std::uint64_t>(GetTickCount64());
                            const std::uint64_t previousReport =
                                dispatcher.lastRuntimeFaultReportMs_.load(
                                    std::memory_order_relaxed);
                            if (NativeRuntime::Instance().IsAntiCrashEnabled() &&
                                (previousReport == 0 || faultNow < previousReport ||
                                 faultNow - previousReport >= 2000)) {
                                dispatcher.lastRuntimeFaultReportMs_.store(
                                    faultNow, std::memory_order_relaxed);
                                CrashGuard::Instance().WriteReportNamed(
                                    "NativeRuntime::Tick",
                                    false,
                                    snapshot,
                                    functionFullName);
                            }
                            dispatcher.EnterRuntimeQuarantine(
                                nullptr, faultNow, 1000);
                            activeAnchor = nullptr;
                            activePawn = nullptr;
                            activeCamera = nullptr;
                            activeWorld = nullptr;
                            localTick = false;
                        } else {
                            dispatcher.lastRuntimeTickMs_.store(
                                static_cast<std::uint64_t>(GetTickCount64()),
                                std::memory_order_relaxed);
                            dispatcher.runtimePumpIntervalMs_.store(
                                NativeRuntime::Instance().RecommendedPumpIntervalMs(),
                                std::memory_order_relaxed);
                        }
                    }
                }

                gExecutionWorld = nullptr;
                gExecutionAnchor = nullptr;
                gInsideDispatcher = false;
            } else {
                dispatcher.ResetBindingForWorld(currentWorld);
                activeAnchor = nullptr;
                activePawn = nullptr;
                activeWorld = nullptr;
                localTick = false;
            }
            dispatcher.dispatchInProgress_.store(
                false, std::memory_order_release);
        }
    }

    // Camera-manager updates are the preferred render-frame clock. Some game
    // builds expose only the bound controller/pawn ReceiveTick, so use that as
    // a frame-rate fallback. This lane reads cached transforms only and never
    // runs the heavy NativeRuntime maintenance path.
    const bool fastCameraFrame = thirdPersonBoundFrame ||
        cameraFrameCandidate || (receiveTick && object == activeCamera) ||
        localTick;
    if (fastCameraFrame && activeWorld && !gInsideFastCameraUpdate) {
        gInsideFastCameraUpdate = true;
        DWORD cameraSeh = 0;
        if (!RunFastCameraUpdateProtected(
                const_cast<SDK::UObject*>(object), function,
                activeWorld, &cameraSeh)) {
            (void)CrashGuard::ConsumeThreadSnapshot();
            dispatcher.EnterRuntimeQuarantine(nullptr, eventNowMs, 1000);
            activeAnchor = nullptr;
            activePawn = nullptr;
            activeCamera = nullptr;
            activeWorld = nullptr;
        }
        gInsideFastCameraUpdate = false;
    }

    bool cancel = false;
    if (runtimeCandidate && !cameraFrame && !gInsideRuntimeEventHook) {
        NativeRuntime& runtime = NativeRuntime::Instance();
        if (runtime.ShouldInspectProcessEvent(
                const_cast<SDK::UObject*>(object), function, functionName)) {
            gInsideRuntimeEventHook = true;
            DWORD hookSeh = 0;
            if (!RunRuntimeEventHookProtected(
                    const_cast<SDK::UObject*>(object),
                    function,
                    params,
                    functionName,
                    &cancel,
                    &hookSeh)) {
                runtime.RecordProcessEventFault(function, hookSeh, false);
            }
            gInsideRuntimeEventHook = false;
        }
    }

    event->cancel = cancel;
    const bool packedDrivePost = !cancel && driveCandidate &&
        std::strcmp(functionName, "ServerMovePacked") == 0 && activeWorld;
    event->postWorld = packedDrivePost ? activeWorld : nullptr;
    event->runPostHook = packedDrivePost;
}

void GameThreadDispatcher::UnsafeRunPostProcessEventHook(
    FunctionHookEvent* event) {
    if (!event || !event->postWorld || !event->context || !event->function) {
        return;
    }

    // The original ProcessEvent may travel/destroy the world selected by the
    // pre-hook. Never run any post-processing against that stale pointer.
    SDK::UWorld* currentWorld = nullptr;
    DWORD worldSeh = 0;
    if (!ResolveCurrentWorldProtected(&currentWorld, &worldSeh) ||
        currentWorld != event->postWorld) {
        return;
    }

    const char* functionName = event->functionName
        ? event->functionName : "Unknown";
    if ((event->functionFlags & FunctionEventDrive) != 0 &&
        NativeRuntime::IsDriveHookEnabled() &&
        std::strcmp(functionName, "ServerMovePacked") == 0) {
        NativeRuntime::OnPostDriveProcessEvent(
            const_cast<SDK::UObject*>(event->context),
            event->function,
            functionName);
        return;
    }

    // Preserve the original camera post-hook lane for any caller that requests
    // it. Drive's packed-move post hook is additive, never a replacement for
    // the existing render-frame behaviour.
    if (gInsideFastCameraUpdate) return;
    gInsideFastCameraUpdate = true;
    DWORD cameraSeh = 0;
    if (!RunFastCameraUpdateProtected(
            const_cast<SDK::UObject*>(event->context),
            event->function,
            event->postWorld,
            &cameraSeh)) {
        (void)CrashGuard::ConsumeThreadSnapshot();
        Instance().EnterRuntimeQuarantine(
            nullptr, static_cast<std::uint64_t>(GetTickCount64()), 1000);
    }
    gInsideFastCameraUpdate = false;
}


void GameThreadDispatcher::DrainPending() noexcept {
    const auto deadline = std::chrono::steady_clock::now() + kTaskDrainBudget;
    // Replace the original hard-coded one-task cap for SECOMMAND. Eligible
    // script tasks share the existing short drain budget; ordinary UI actions
    // retain one task per drain. A due-time check never waits on the game thread.
    for (std::size_t handled = 0; handled < 128; ++handled) {
        if(runtimeWorldResetPending_.load(std::memory_order_acquire))return;
        if (handled > 0 && std::chrono::steady_clock::now() >= deadline) return;
        std::shared_ptr<PendingTask> task;
        {
            std::unique_lock<std::mutex> lock(queueMutex_, std::try_to_lock);
            if (!lock.owns_lock() || queue_.empty() || stopping_.load(std::memory_order_acquire)) return;
            const auto nowNs = DispatchClockNs();
            // Skip deferred owners so they cannot block other scripts/actions.
            auto ready = scriptDispatch_.FindReady(queue_, nowNs);
            if (ready == queue_.end()) { PublishDispatchReadyLocked(); return; }
            task = std::move(*ready);
            queue_.erase(ready);
            // Reserve the execution slot while the existing try-lock is held.
            // Never introduce a blocking policy mutex acquisition on the UE
            // thread. Cancellation remains a lifetime-safe atomic snapshot.
            scriptDispatch_.Acquire(task->scriptOwner, nowNs);
            pendingTaskCount_.fetch_sub(1, std::memory_order_acq_rel);
            PublishDispatchReadyLocked();
        }
        {
            std::lock_guard<std::mutex> lock(task->mutex);
            if (task->cancelled) {
                task->done = true;
                task->result = {false, {}, "game_task_cancelled_after_timeout"};
                task->completed.notify_all();
                continue;
            }
        }

        SDK::UWorld* currentWorld = nullptr;
        DWORD worldSeh = 0;
        const bool worldResolved =
            ResolveCurrentWorldProtected(&currentWorld, &worldSeh);
        const bool liveExecutionBinding = worldResolved &&
            currentWorld == gExecutionWorld &&
            IsBindingLive(gExecutionAnchor, gExecutionWorld);
        const bool exactQueuedBinding =
            task->expectedGeneration == worldGeneration_.load(std::memory_order_acquire) &&
            task->expectedAnchor == gExecutionAnchor &&
            task->expectedWorld == gExecutionWorld;
        const bool acquiredInitialBinding = task->expectedAnchor == nullptr &&
            (task->expectedWorld == nullptr ||
             task->expectedWorld == gExecutionWorld);
        const bool sameBinding = liveExecutionBinding &&
            (exactQueuedBinding || acquiredInitialBinding);
        if (!sameBinding) {
            CompleteTask(task, {false, {}, "game_world_changed_before_execution"}, 0);
            continue;
        }
        if (!task->scriptOwner.empty()) {
            if (task->ownerCancelled && task->ownerCancelled->load(std::memory_order_acquire)) {
                CompleteTask(task, {false, {}, "script_owner_cancelled"}, 0);
                continue;
            }
        }
        const auto executionStarted = std::chrono::steady_clock::now();
        const bool noSeh = ExecuteTaskProtected(task.get());
        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - executionStarted).count();
        if (elapsedMs >= 16.0) {
            LogWarning("[Performance] game task '%s' took %.3f ms.",
                task->name.c_str(), elapsedMs);
        }
        if (!noSeh) {
            const auto snapshot = CrashGuard::ConsumeThreadSnapshot();
            if (NativeRuntime::Instance().IsAntiCrashEnabled()) {
                CrashGuard::Instance().WriteReport(nullptr, false, snapshot);
            }
        }
        CompleteTask(task, noSeh ? std::move(task->result) : GameTaskResult{},
            noSeh ? 0 : task->sehCode);
        if (task->scriptOwner.empty()) return;
    }
}

void GameThreadDispatcher::ExecuteTaskUnprotected(PendingTask* task) {
    try {
        task->result = task->work();
    } catch (const std::exception& exception) {
        task->result = {false, {}, std::string("game_task_exception: ") + exception.what()};
    } catch (...) {
        task->result = {false, {}, "game_task_unknown_exception"};
    }
}

bool GameThreadDispatcher::ExecuteTaskProtected(PendingTask* task) noexcept {
    __try {
        ExecuteTaskUnprotected(task);
        return true;
    } __except (CrashGuard::CaptureFilter(GetExceptionInformation())) {
        task->sehCode = GetExceptionCode();
        return false;
    }
}

void GameThreadDispatcher::CompleteTask(
    const std::shared_ptr<PendingTask>& task,
    GameTaskResult result,
    DWORD sehCode) noexcept {
    {
        std::lock_guard<std::mutex> lock(task->mutex);
        task->result = std::move(result);
        task->sehCode = sehCode;
        task->done = true;
    }
    task->completed.notify_all();
}

} // namespace semod
