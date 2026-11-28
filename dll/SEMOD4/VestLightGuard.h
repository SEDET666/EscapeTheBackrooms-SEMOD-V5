#pragma once

#include <cstdint>

namespace SDK { class UObject; class UWorld; }

namespace semod::vest_light_guard {
inline constexpr char kToggleCommand[] = "legacy.WBP_PlayerAntiCheat.Button_BlockVestLight";
inline constexpr char kHandClassPath[] = "/Game/Level_WinterPlaypark/Blueprints/VestLight/BP_item_VestLight.BP_item_VestLight_C";

// The desired state is persisted by NativeRuntime, independently of the other
// anti-cheat switches. UObject changes and scan cursors belong to the game thread.
void SetEnabled(bool enabled) noexcept;
bool Enabled() noexcept;
void RequestSweep() noexcept;
void Pump(SDK::UWorld* world) noexcept;
// True means cancel ReceiveBeginPlay. This runs before the general dispatcher,
// including nested ProcessEvent and travel-time quarantine callbacks.
bool BlockBeginPlay(const SDK::UObject* object) noexcept;
std::uint64_t BlockedCount() noexcept;
std::uint64_t DestroyedCount() noexcept;
bool CleanupPending() noexcept;
}
