#pragma once
#include <memory>

#include "GameThreadDispatcher.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace SDK {
class UObject;
class UFunction;
}

namespace semod {
class ScriptHookProgram;

// Runtime-only debug catalog and ProcessEvent deny-list.
//
// Design constraints:
// - UObject/UClass/UFunction enumeration is performed only by explicit UI
//   requests dispatched to the game thread.
// - Class scanning is chunked by GObjects index so one refresh cannot create a
//   long render-thread stall.
// - ProcessEvent uses one atomic immutable snapshot pointer. With recording
//   stopped and no deny rules, the cost is one relaxed atomic load. Active
//   recording writes only compact integer/pointer metadata into a fixed-size
//   lock-free aggregation table; no string creation, lock, allocation, IPC or
//   UObject scan is permitted on the hook hot path.
// - Published snapshots are retained for the process lifetime. This intentionally
//   trades a tiny amount of memory per user edit for lock-free readers and no
//   use-after-free race inside nested/concurrent ProcessEvent calls.
class DebugFunctionRegistry final {
public:
    static DebugFunctionRegistry& Instance() noexcept;

    bool HasRuntimeTasks() const noexcept;
    GameTaskResult StopScriptRuntime() noexcept;
    GameTaskResult RuntimeResource(const std::string& command,const std::string& requestJson) noexcept;
    GameTaskResult PhysicsTask(const std::string& command,const std::string& requestJson,std::shared_ptr<ScriptHookProgram> prepared={},std::shared_ptr<ScriptHookProgram> cleanup={}) noexcept;
    GameTaskResult Foundation(const std::string& command, const std::string& requestJson) noexcept;
    GameTaskResult ScanClasses(const std::string& requestJson) noexcept;
    GameTaskResult QueryFunctions(const std::string& requestJson) noexcept;
    GameTaskResult QueryFunctionParameters(const std::string& requestJson) noexcept;
    // Reads a bounded slice of function metadata in one game-thread task.  The
    // slice is still time bounded; this reduces IPC/task wakeups without moving
    // UObject reflection off the game thread.
    GameTaskResult QueryFunctionParametersBatch(const std::string& requestJson) noexcept;
    GameTaskResult DumpBlueprint(const std::string& requestJson) noexcept;
    GameTaskResult InvokeFunction(const std::string& requestJson) noexcept;
    GameTaskResult ScanDeveloperSymbols(const std::string& requestJson) noexcept;
    GameTaskResult QueryProperties(const std::string& requestJson) noexcept;
    GameTaskResult QueryPropertiesBatch(const std::string& requestJson) noexcept;
    GameTaskResult ScanInstances(const std::string& requestJson) noexcept;
    GameTaskResult ReadProperty(const std::string& requestJson) noexcept;
    GameTaskResult WriteProperty(const std::string& requestJson) noexcept;
    // AMSE restoration uses engine setters for the saved property records.
    // The normal debug and script dispatchers cannot opt into this path.
    GameTaskResult WriteAMSEProperty(const std::string& requestJson) noexcept;
    GameTaskResult QueryBlockList() noexcept;
    GameTaskResult AddBlockRule(const std::string& requestJson) noexcept;
    GameTaskResult RemoveBlockRule(const std::string& requestJson) noexcept;
    GameTaskResult ClearBlockRules() noexcept;

    GameTaskResult QueryRecords(const std::string& requestJson) noexcept;
    GameTaskResult StartRecording() noexcept;
    GameTaskResult StopRecording() noexcept;
    GameTaskResult ClearRecords() noexcept;

    GameTaskResult RegisterScriptHook(const std::string& requestJson,
        std::shared_ptr<ScriptHookProgram> prepared = {}) noexcept;
    bool IsScriptOwnerCancelled(const std::string& owner) const noexcept;
    GameTaskResult CheckScriptRuntime(const std::string& owner) const noexcept;
    GameTaskResult DestroyScriptHook(const std::string& requestJson) noexcept;
    GameTaskResult ClearScriptHooks(const std::string& requestJson) noexcept;
    GameTaskResult QueryScriptHookEvents(const std::string& requestJson) noexcept;
    GameTaskResult SetScriptHookBlock(const std::string& requestJson) noexcept;
    // Cold-path world-lifecycle repair. Re-resolves active .secmd hooks by
    // FullName/name after travel/reinstancing, then republishes the immutable
    // hot-path snapshot. No UObject scan is performed by ObserveAndShouldBlock.
    void RefreshScriptHooks() noexcept;

    bool ObserveAndShouldBlock(
        const SDK::UObject* context,
        SDK::UFunction* function,
        void* params = nullptr,bool post=false,void* result=nullptr) const noexcept;

    std::size_t RuleCount() const noexcept;
    void Shutdown() noexcept;

private:
    GameTaskResult WritePropertyInternal(const std::string&, bool editor) noexcept;
    DebugFunctionRegistry() = default;
    ~DebugFunctionRegistry() = default;
    DebugFunctionRegistry(const DebugFunctionRegistry&) = delete;
    DebugFunctionRegistry& operator=(const DebugFunctionRegistry&) = delete;
};

} // namespace semod
