#pragma once

#include <Windows.h>

#include "FunctionHook.h"
#include "ScriptDispatchPolicy.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace SDK {
class AActor;
class APlayerCameraManager;
class UObject;
class UFunction;
class UWorld;
}

namespace semod {

struct GameTaskResult final {
    bool ok = false;
    std::string dataJson;
    std::string error;
};

// Executes IPC work on the UE game thread without any SEMOD Blueprint actor.
// A single MinHook detour is installed on UObject::ProcessEvent. The current
// local Pawn/PlayerController is used only as a high-frequency game-thread
// anchor for ticking and draining IPC work. Because the hook is global, native
// anti-cheat and anti-crash logic can inspect events from every UObject.
class GameThreadDispatcher final {
public:
    static GameThreadDispatcher& Instance() noexcept;

    // Installs and enables the global ProcessEvent hook as soon as
    // UWorld::OwningGameInstance exists.  This is called from DLL bootstrap,
    // independently of Python IPC commands, matching SEMOD_EX main flow.
    bool EnsureHookInstalled(std::string* error = nullptr) noexcept;
    bool EnsureInstalled(std::string* error = nullptr) noexcept;
    void Shutdown() noexcept;
    bool IsGameThread() const noexcept { const auto id=gameThreadId_.load(std::memory_order_acquire); return id!=0 && id==GetCurrentThreadId(); }
    bool Invoke(
        std::function<GameTaskResult()> work,
        GameTaskResult* result,
        DWORD timeoutMs,
        std::string* error = nullptr,
        const char* taskName = nullptr,
        const std::string& scriptOwner = {}) noexcept;

    // Called on the authenticated pipe worker; changes the existing dispatcher.
    GameTaskResult ConfigureScriptRate(const std::string& owner, std::int32_t rate) noexcept;
    void CancelScriptDispatch(const std::string& owner) noexcept;
    bool TryAcquireScriptExecution(const std::string& owner, std::uint32_t units=1,bool transaction=false) noexcept;

    std::uint64_t WorldGeneration() const noexcept { return worldGeneration_.load(std::memory_order_acquire); }
    bool IsInstalled() const noexcept;
    bool HasPendingTasks() const noexcept;
    bool NeedsRuntimePump() const noexcept;
    bool HasRuntimeBinding() const noexcept;
    // Keep this declaration and the camera/pawn binding atomics below together.
    // The 20260724 camera hot-path implementation calls this from the .cpp; a
    // patch that replaces only GameThreadDispatcher.cpp will not compile.
    bool IsBoundPumpObject(const SDK::UObject* object) const noexcept;

    // Explicit SEMOD_EX Modules.cpp entry points. FunctionHook.cpp reaches the
    // V4 runtime only through these methods.
    static void OnFunctionHook(FunctionEvent* event);
    static void OnPostFunctionHook(FunctionEvent* event);

    SDK::AActor* ActiveAnchor() const noexcept;
    SDK::UWorld* ActiveWorld() const noexcept;
    SDK::AActor* ExecutionAnchor() const noexcept;
    SDK::UWorld* ExecutionWorld() const noexcept;

private:
    struct PendingTask final {
        PendingTask(
            std::function<GameTaskResult()> fn,
            std::string taskLabel,
            SDK::AActor* anchor,
            SDK::UWorld* world)
            : work(std::move(fn)),
              name(std::move(taskLabel)),
              expectedAnchor(anchor),
              expectedWorld(world) {}

        std::function<GameTaskResult()> work;
        std::string name;
        std::string scriptOwner;
        std::shared_ptr<std::atomic<bool>> ownerCancelled;
        SDK::AActor* expectedAnchor = nullptr;
        SDK::UWorld* expectedWorld = nullptr;
        std::uint64_t expectedGeneration = 0;
        std::mutex mutex;
        std::condition_variable completed;
        bool done = false;
        bool cancelled = false;
        GameTaskResult result;
        DWORD sehCode = 0;
    };

    GameThreadDispatcher() = default;
    ~GameThreadDispatcher() = default;
    GameThreadDispatcher(const GameThreadDispatcher&) = delete;
    GameThreadDispatcher& operator=(const GameThreadDispatcher&) = delete;

    SDK::AActor* FindCurrentWorldAnchor(SDK::UWorld** world) noexcept;
    static bool FindCurrentWorldAnchorProtected(
        GameThreadDispatcher* dispatcher,
        SDK::AActor** anchor,
        SDK::UWorld** world,
        DWORD* sehCode) noexcept;
    static bool FindCurrentHookObjectProtected(
        SDK::UObject** hookObject,
        SDK::UWorld** world,
        DWORD* sehCode) noexcept;
    static bool ReadProcessEventTargetProtected(
        SDK::UObject* hookObject,
        void** target,
        DWORD* sehCode) noexcept;
    static bool IsCurrentWorldDispatchEventProtected(
        const SDK::UObject* object,
        SDK::UWorld* world,
        bool* eligible,
        DWORD* sehCode) noexcept;
    static bool ResolveCurrentWorldProtected(
        SDK::UWorld** world,
        DWORD* sehCode) noexcept;
    bool InstallGlobalHook(SDK::UObject* hookObject, std::string* error) noexcept;
    bool IsBindingLive(SDK::AActor* anchor, SDK::UWorld* world) const noexcept;
    void ResetBindingForWorld(SDK::UWorld* world) noexcept;
    void EnterRuntimeQuarantine(
        SDK::UWorld* observedWorld,
        std::uint64_t nowMs,
        std::uint32_t delayMs) noexcept;
    void DrainPending() noexcept;
    void PublishDispatchReadyLocked() noexcept;
    void CompleteTask(
        const std::shared_ptr<PendingTask>& task,
        GameTaskResult result,
        DWORD sehCode) noexcept;

    static bool ExecuteTaskProtected(PendingTask* task) noexcept;
    static void ExecuteTaskUnprotected(PendingTask* task);
    static bool RunRuntimeTickProtected(
        SDK::UWorld* world,
        double nowSeconds,
        DWORD* sehCode) noexcept;
    static bool ValidateRuntimeBindingProtected(
        SDK::AActor* anchor,
        SDK::UWorld* world,
        bool* valid,
        DWORD* sehCode) noexcept;
    static bool RunRuntimeEventHookProtected(
        SDK::UObject* object,
        SDK::UFunction* function,
        void* params,
        const char* functionName,
        bool* cancel,
        DWORD* sehCode) noexcept;
    static bool RunDispatcherPreHookProtected(
        FunctionHookEvent* event,
        DWORD* sehCode) noexcept;
    static bool RunDispatcherPostHookProtected(
        FunctionHookEvent* event,
        DWORD* sehCode) noexcept;
    // Called only through FunctionHook's POD-only SEH boundaries.  These
    // functions intentionally contain the real C++ hook logic and may use
    // strings, locks and SDK helpers without triggering MSVC C2712.
    static void UnsafeRunProcessEventHook(FunctionHookEvent* event);
    static void UnsafeRunPostProcessEventHook(FunctionHookEvent* event);

    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> worldGeneration_{0};
    mutable std::mutex installMutex_;
    mutable std::mutex queueMutex_;
    std::deque<std::shared_ptr<PendingTask>> queue_;

    // Binding state revision 20260724. These members are required by the
    // frame-level third-person camera pump and periodic binding validation.
    std::atomic<SDK::AActor*> activeAnchor_{nullptr};
    std::atomic<SDK::AActor*> activePawnAnchor_{nullptr};
    std::atomic<SDK::APlayerCameraManager*> activeCameraManager_{nullptr};
    std::atomic<SDK::UWorld*> activeWorld_{nullptr};
    std::atomic<DWORD> gameThreadId_{0};
    std::atomic<std::uint32_t> pendingTaskCount_{0};
    std::atomic<std::uint64_t> lastRuntimeTickMs_{0};
    std::atomic<std::uint32_t> runtimePumpIntervalMs_{50};
    std::atomic<std::uint64_t> lastBindingProbeMs_{0};
    std::atomic<std::uint64_t> lastBindingValidationMs_{0};
    std::atomic<std::uint64_t> lastPrimaryAnchorTickMs_{0};
    // Travel/reset quarantine. The runtime wake worker may request a sparse
    // bootstrap after this deadline, but NativeRuntime::Tick is forbidden until
    // a fresh local controller/pawn binding has been validated in the viewport
    // world. This prevents stale-world maintenance during ReadyToEndMatch and
    // seamless travel without deleting persisted feature state.
    std::atomic<std::uint64_t> runtimeQuarantineUntilMs_{0};
    // A travel callback can expose an apparently valid controller/world for a
    // single ProcessEvent while the viewport is still switching maps. Keep the
    // candidate separate from the active binding and require a short stable
    // sample window before resuming NativeRuntime.
    std::atomic<SDK::UWorld*> runtimeResumeCandidateWorld_{nullptr};
    std::atomic<SDK::AActor*> runtimeResumeCandidateAnchor_{nullptr};
    std::atomic<std::uint64_t> runtimeResumeCandidateSinceMs_{0};
    std::atomic<std::uint32_t> runtimeResumeCandidateSamples_{0};
    // Set from any ProcessEvent boundary; consumed on the validated game
    // thread immediately before a new binding is published.
    std::atomic<bool> runtimeWorldResetPending_{false};
    std::atomic<std::uint64_t> lastRuntimeFaultReportMs_{0};
    std::atomic<std::uint64_t> lastDispatcherFaultWarningMs_{0};
    std::atomic<bool> runtimeBootstrapPending_{true};
    std::atomic<bool> dispatchInProgress_{false};
    ScriptDispatchPolicy scriptDispatch_;
    std::atomic<std::int64_t> nextDispatchReadyNs_{0};
};

} // namespace semod
