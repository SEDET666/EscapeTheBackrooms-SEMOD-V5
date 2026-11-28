#pragma once

#include "GameThreadDispatcher.h"

#include <cstddef>
#include <string>

namespace SDK {
class UObject;
class UFunction;
class UWorld;
}

namespace semod {

// Host-authoritative Almond Truck driver.  It intentionally defines no new UE
// UFunction/RPC: vanilla clients continue to send the game's Character
// ServerMove* RPCs and use the stock InteractableActor/BP_button interaction
// path. SEMOD only observes those existing calls on the listen server.
class DriveVehicleSystem final {
public:
    static DriveVehicleSystem& Instance() noexcept;

    bool Handles(const std::string& command) const noexcept;
    GameTaskResult Execute(
        const std::string& command,
        const std::string& requestJson,
        SDK::UWorld* world) noexcept;

    void Tick(SDK::UWorld* world, double nowSeconds) noexcept;
    bool ShouldInspect(
        SDK::UObject* object,
        SDK::UFunction* function,
        const char* functionName) noexcept;
    bool OnProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        void* params,
        const char* functionName) noexcept;
    void OnPostProcessEvent(
        SDK::UObject* object,
        SDK::UFunction* function,
        const char* functionName) noexcept;

    bool HookEnabled() const noexcept;
    bool NeedsHighFrequencyTick() const noexcept;
    std::size_t VehicleCount() const noexcept;
    void ResetForWorld(SDK::UWorld* world) noexcept;

private:
    DriveVehicleSystem() = default;
    ~DriveVehicleSystem() = default;
    DriveVehicleSystem(const DriveVehicleSystem&) = delete;
    DriveVehicleSystem& operator=(const DriveVehicleSystem&) = delete;
};

} // namespace semod
