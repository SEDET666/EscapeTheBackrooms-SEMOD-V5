#pragma once

#include "GameThreadDispatcher.h"

#include <cstdint>
#include <string>

namespace SDK {
class AActor;
class APawn;
class APlayerController;
class UWorld;
class UObject;
class UFunction;
}

namespace semod {

class NativeRuntime final {
public:
    static NativeRuntime& Instance() noexcept;

    GameTaskResult Execute(
        const std::string& command,
        const std::string& requestJson) noexcept;

    // Initialize persistent runtime state once on the game thread.
    void InitializeRuntime() noexcept;

    GameTaskResult QueryStatus() noexcept;
    GameTaskResult QueryPlayerList() noexcept;
    GameTaskResult QuerySelectedPlayerState(const std::string& requestJson) noexcept;
    GameTaskResult QueryRuntimeState() noexcept;
    GameTaskResult QueryRuntimeOptions() noexcept;
    GameTaskResult QueryCostumeCatalog() noexcept;
    GameTaskResult QueryMapRuntimeState() noexcept;
    GameTaskResult QueryActorRuntimeState(const std::string& requestJson) noexcept;
    GameTaskResult QueryDynamicContext() noexcept;
    GameTaskResult QueryPlayerTransform(const std::string& requestJson) noexcept;
    GameTaskResult QueryCrosshairTrace(const std::string& requestJson) noexcept;
    GameTaskResult QuerySpawnedEntities() noexcept;
    GameTaskResult QuerySpawnedObjects() noexcept;
    GameTaskResult QueryCollectedClasses() noexcept;
    GameTaskResult QueryAMSESelection() noexcept;
    GameTaskResult QueryAMSEAutoLoad() noexcept;

    // Read-only UI polling is served from immutable snapshots on the pipe
    // worker whenever possible. This method never dereferences a UObject.
    bool TryGetCachedReadResult(
        const std::string& command,
        const std::string& requestJson,
        GameTaskResult* result) noexcept;

    // Called on the game thread by GameThreadDispatcher before forwarding the
    // hooked ProcessEvent. Persistent toggles, tracks and timed actions live
    // here; no SEMOD Blueprint Tick/Actor is required.
    void Tick(SDK::UWorld* world, double nowSeconds) noexcept;
    // Hard lifecycle barrier used by GameThreadDispatcher during travel/reset.
    // Clears only world-owned runtime pointers/state; persisted feature toggles
    // remain intact and are replayed after a stable world binding is acquired.
    void OnWorldTransitionBegin() noexcept;
    std::uint32_t RecommendedPumpIntervalMs() const noexcept;

    // Called after the local pawn/controller ReceiveTick has completed so the
    // third-person camera consumes the current frame's transform rather than
    // the previous frame sampled by the periodic runtime pass.
    void UpdateThirdPersonCameraAfterEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        SDK::UWorld* world) noexcept;

    // Global UObject::ProcessEvent interception. Returns true when the original
    // event must be cancelled. This is the native replacement for the old
    // SEMOD_EX module callback and never relies on a Blueprint callback actor.
    bool ShouldInspectProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        const char* functionName) noexcept;
    bool OnProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        void* params) noexcept;
    bool OnProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        void* params,
        const char* functionName) noexcept;
    bool IsAntiCrashEnabled() const noexcept;
    static bool IsThirdPersonFrameHookEnabled() noexcept;
    static bool IsDriveHookEnabled() noexcept;
    static bool ShouldDispatchDriveHook(
        SDK::UObject* object,
        SDK::UFunction* function,
        const char* functionName) noexcept;
    static void OnPostDriveProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        const char* functionName) noexcept;
    void RecordProcessEventFault(
        SDK::UFunction* function,
        unsigned long sehCode,
        bool originalCall) noexcept;

    bool Handles(const std::string& command) const noexcept;
    std::size_t RegisteredCommandCount() const noexcept;

    // Flush DLL-owned feature state before the IPC/bootstrap thread exits.
    // This does not touch UWorld and is safe after the pipe server stops.
    void FlushPersistentState() noexcept;

private:
    NativeRuntime() = default;
    ~NativeRuntime() = default;
    NativeRuntime(const NativeRuntime&) = delete;
    NativeRuntime& operator=(const NativeRuntime&) = delete;
};

} // namespace semod
