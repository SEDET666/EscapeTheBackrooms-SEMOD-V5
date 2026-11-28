#include "Modules.h"

#include "FunctionHook.h"
#include "GameThreadDispatcher.h"
#include "NativeRuntime.h"

namespace semod {

void Modules::OnFunctionHook(FunctionEvent* event) {
    if (!event) return;

    // FunctionHook preserves SEMOD_EX protection for every ProcessEvent. This
    // switchboard still returns immediately for unrelated functions; flags only
    // control module work and never bypass SafeCallProcessEvent.
    const bool driveCandidate =
        (event->functionFlags & FunctionEventDrive) != 0 &&
        NativeRuntime::IsDriveHookEnabled() &&
        NativeRuntime::ShouldDispatchDriveHook(
            const_cast<SDK::UObject*>(event->context),
            event->function,
            event->functionName);
    const bool runtimeCandidate =
        (event->functionFlags &
         (FunctionEventReceiveTick | FunctionEventRuntimeCandidate |
          FunctionEventRuntimeWake)) != 0 || driveCandidate;
    // Queued pipe commands must be visible to the hook even when the game has
    // no Blueprint ReceiveTick on the local controller/pawn. This is a single
    // atomic read on the normal hot path and only enters the dispatcher while
    // a request is actually waiting.
    GameThreadDispatcher& dispatcher = GameThreadDispatcher::Instance();
    if (!runtimeCandidate && !dispatcher.HasPendingTasks()) {
        return;
    }
    GameThreadDispatcher::OnFunctionHook(event);
}

void Modules::OnPostFunctionHook(FunctionEvent* event) {
    if (!event || !event->runPostHook) return;
    GameThreadDispatcher::OnPostFunctionHook(event);
}

} // namespace semod
