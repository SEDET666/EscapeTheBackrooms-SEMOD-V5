#include "Hooks.h"
#include "AdmissionHook.h"

#include "Console.h"
#include "CrashDetector.h"
#include "FunctionHook.h"
#include "GameThreadDispatcher.h"
#include "MinHook.h"

#include <string>

namespace semod {

bool Hooks::Initialize(HANDLE stopEvent, std::string* error) noexcept {
    std::string lastError;
    std::string currentError;

    for (;;) {
        if (stopEvent &&
            WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            if (error) *error = "hook_initialization_cancelled";
            return false;
        }

        currentError.clear();
        if (GameThreadDispatcher::Instance().EnsureHookInstalled(
                &currentError)) {
            // FunctionHook::Enable already called MH_EnableHook(target).  Verify
            // the exact target one more time at the SEMOD_EX Hooks layer so the
            // startup log cannot claim success while the detour is disabled.
            void* target = FunctionHook::Target();
            const MH_STATUS enableStatus = target
                ? MH_EnableHook(target)
                : MH_ERROR_NOT_CREATED;
            if (enableStatus != MH_OK &&
                enableStatus != MH_ERROR_ENABLED) {
                currentError = std::string(
                    "hooks_explicit_enable_failed: ") +
                    MH_StatusToString(enableStatus);
            } else if (!FunctionHook::IsEnabled() ||
                       !FunctionHook::Original() || !target) {
                currentError = "function_hook_enable_verification_failed";
            } else {
                if (!admission::Install(&currentError)) {
                    LogError("Native admission hooks unavailable: %s",currentError.c_str());
                    if (error) *error=currentError;
                    return false; // Never claim protection or fall back to kicks.
                }
                (void)CrashDetector::Instance().InstallActorTickGuard();
                (void)CrashDetector::Instance().InstallRepNotifyGuard();
                LogInfo(
                    "SEMOD_EX main flow active: CrashDetecter -> Hooks::Initialize -> FunctionHook::Initialize -> MH_CreateHook -> FunctionHook::Enable -> MH_EnableHook.");
                LogInfo(
                    "Safe chain active: hkProcessEvent -> SafeRunModuleHook -> Modules::OnFunctionHook -> SafeCallProcessEvent (all UFunctions)." );
                if (error) error->clear();
                return true;
            }
        }

        if (currentError != lastError) {
            LogWarning(
                "Waiting for SEMOD_EX global ProcessEvent hook: %s",
                currentError.empty()
                    ? "world_or_owning_game_instance_not_ready"
                    : currentError.c_str());
            lastError = currentError;
        }
        Sleep(100);
    }
}

void Hooks::Shutdown() noexcept {
    FunctionHook::Shutdown();
}

} // namespace semod
