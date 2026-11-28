#include "NativeBridge.h"

#include "Console.h"
#include "DebugFunctionRegistry.h"
#include "ScriptHookProgram.h"
#include "GameThreadDispatcher.h"
#include "NativeRuntime.h"
#include "Protocol.h"

#include <string>

namespace semod {


namespace {

constexpr DWORD kNativeTaskTimeoutMs = 3500;

} // namespace

std::string NativeBridge::Handle(
    const std::string& requestJson,
    std::uint32_t clientProcessId) noexcept {
    IpcFrameFields frame;
    if (!ParseIpcFrame(requestJson, &frame)) {
        return MakeResponse({}, false, {}, "invalid_ipc_frame");
    }
    const std::string& requestId = frame.requestId;
    const std::string& command = frame.command;
    if (command.empty()) {
        return MakeResponse(requestId, false, {}, "missing_command");
    }
    if (command == "system.ping") {
        return MakeResponse(requestId, true,
            "{\"pong\":true,\"ipc_ready\":true,\"protocol\":3,\"edition\":\"free\"}");
    }
    const auto scriptOwner = ExtractJsonString(requestJson, "_secmd_owner");
    if (command == "secommand.dispatch.configure") {
        const auto owner = ExtractJsonString(frame.params, "owner_token");
        std::int32_t rate = -1;
        if (owner.empty() || owner != scriptOwner || owner.size() > 128 ||
            !TryExtractJsonInt32(frame.params, "calls_per_second", &rate) ||
            ExtractJsonRawValue(frame.params, "calls_per_second") != std::to_string(rate))
            return MakeResponse(requestId, false, {}, "script_dispatch_configuration_invalid");
        if (DebugFunctionRegistry::Instance().IsScriptOwnerCancelled(owner))
            return MakeResponse(requestId, false, {}, "script_owner_cancelled");
        const auto result = GameThreadDispatcher::Instance().ConfigureScriptRate(owner, rate);
        return MakeResponse(requestId, result.ok, result.dataJson, result.error);
    }
    if (command == "secommand.hook.clear") {
        GameThreadDispatcher::Instance().CancelScriptDispatch(
            ExtractJsonString(frame.params, "owner_token"));
    } else if (DebugFunctionRegistry::Instance().IsScriptOwnerCancelled(scriptOwner)) {
        return MakeResponse(requestId, false, {}, "script_owner_cancelled");
    }

    // Hook events already contain bounded value snapshots. Dequeue and JSON
    // encoding are pure work; perform them on the pipe worker without a UE tick.
    if(command=="secommand.hook.poll") {
        const auto result=DebugFunctionRegistry::Instance().QueryScriptHookEvents(requestJson);
        return MakeResponse(requestId,result.ok,result.dataJson,result.error);
    }

    // Periodic UI Getter traffic is served from immutable snapshots on this
    // pipe worker. The cache lookup performs no UObject access and therefore
    // cannot block rendering or race world travel. Cache misses and mutating
    // commands still use the validated game-thread dispatcher.
    GameTaskResult cached;
    if (NativeRuntime::Instance().TryGetCachedReadResult(
            command, requestJson, &cached)) {
        return MakeResponse(
            requestId, cached.ok, cached.dataJson, cached.error);
    }

    // Execute() is the single canonical game-command dispatcher. Do not
    // reject public native.control/native.hotkey identifiers here: Execute()
    // first normalizes them to the migrated internal handlers and returns a
    // precise unsupported-native error only when no implementation exists.

    std::shared_ptr<ScriptHookProgram> preparedHook;
    std::shared_ptr<ScriptHookProgram> preparedCleanup;
    std::string registrationRequest;
    if (command == "secommand.hook.register" || command=="secommand.hook.controlled") {
        const auto owner=ExtractJsonString(requestJson,"owner_token"),type=ExtractJsonString(requestJson,"class_name"),function=ExtractJsonString(requestJson,"function_name");
        if(owner.size()>128 || type.size()>4096 || function.size()>1024)return MakeResponse(requestId,false,{},"hook_identity_size_limit");
        bool block=false,observe=false;TryExtractJsonBool(requestJson,"block",&block);TryExtractJsonBool(requestJson,"observe",&observe);
        registrationRequest="{\"params\":{\"owner_token\":\""+JsonEscape(owner)+"\",\"class_name\":\""+JsonEscape(type)+"\",\"function_name\":\""+JsonEscape(function)+"\",\"block\":"+(block?"true":"false")+",\"observe\":"+(observe?"true":"false")+"}}";
        if(command=="secommand.hook.controlled"){
            const auto lease=ExtractJsonString(requestJson,"object_lease"),phase=ExtractJsonString(requestJson,"phase");
            std::int32_t operations=16,budgetUs=1000;TryExtractJsonInt32(requestJson,"operations",&operations);TryExtractJsonInt32(requestJson,"budget_us",&budgetUs);
            if(owner!=scriptOwner || (phase!="pre" && phase!="post") || operations<1 || operations>64 || budgetUs<50 || budgetUs>4000)return MakeResponse(requestId,false,{},"controlled_hook_owner_or_budget_invalid");
            registrationRequest="{\"params\":{\"owner_token\":\""+JsonEscape(owner)+"\",\"class_name\":\""+JsonEscape(type)+"\",\"function_name\":\""+JsonEscape(function)+"\",\"controlled\":true,\"object_lease\":\""+JsonEscape(lease)+"\",\"phase\":\""+phase+"\",\"operations\":"+std::to_string(operations)+",\"budget_us\":"+std::to_string(budgetUs)+"}}";
        }
        const auto source = ExtractJsonString(requestJson, "callback_program");
        if (!source.empty()) {
            std::string error;
            preparedHook = ScriptHookProgram::Compile(source, &error);
            if (!preparedHook) return MakeResponse(requestId, false, {}, error);
        }
    }

    if(command=="secommand.physics.register"){
        const auto source=ExtractJsonString(requestJson,"callback_program");
        if(source.empty() || scriptOwner.empty() || scriptOwner.size()>128)return MakeResponse(requestId,false,{},"physics_callback_owner_required");
        std::string error;preparedHook=ScriptHookProgram::Compile(source,&error);
        if(!preparedHook)return MakeResponse(requestId,false,{},error);
        const auto cleanupSource=ExtractJsonString(requestJson,"cleanup_program");
        if(!cleanupSource.empty()){
            preparedCleanup=ScriptHookProgram::Compile(cleanupSource,&error);
            if(!preparedCleanup)return MakeResponse(requestId,false,{},error);
        }
    }
    GameTaskResult result;
    std::string dispatchError;
    const bool dispatched = GameThreadDispatcher::Instance().Invoke(
        [command, requestJson, scriptOwner, preparedHook, preparedCleanup, registrationRequest]() {
            if (command != "secommand.hook.clear" && DebugFunctionRegistry::Instance().IsScriptOwnerCancelled(scriptOwner))
                return GameTaskResult{false, {}, "script_owner_cancelled"};
            if(!scriptOwner.empty() && command!="secommand.hook.clear" && command!="secommand.runtime.status" && command!="secommand.physics.read" && command!="secommand.runtime.world_reset" && command!="secommand.hook.destroy"){
                const auto usable=DebugFunctionRegistry::Instance().CheckScriptRuntime(scriptOwner);
                if(!usable.ok)return usable;
            }
            if (command == "secommand.hook.register" || command=="secommand.hook.controlled")
                return DebugFunctionRegistry::Instance().RegisterScriptHook(registrationRequest, preparedHook);
            if(command=="secommand.physics.register")
                return DebugFunctionRegistry::Instance().PhysicsTask(command,requestJson,preparedHook,preparedCleanup);
            return NativeRuntime::Instance().Execute(command, requestJson);
        },
        &result,
        kNativeTaskTimeoutMs,
        &dispatchError,
        command.c_str(),
        !scriptOwner.empty() && command.compare(0, 15, "secommand.hook.") != 0 &&
            command != "secommand.dev.get_function_parameters" &&
            command != "secommand.dev.get_function_parameters_batch" &&
            command != "secommand.batch.poll" ? scriptOwner : std::string{});
    if (!dispatched) {
        LogWarning("Native command dispatch failed: command='%s', error='%s'.",
            command.c_str(), dispatchError.c_str());
        return MakeResponse(requestId, false, {}, dispatchError);
    }
    return MakeResponse(requestId, result.ok, result.dataJson, result.error);
}

bool NativeBridge::IsReady() const noexcept {
    return GameThreadDispatcher::Instance().IsInstalled();
}

} // namespace semod
