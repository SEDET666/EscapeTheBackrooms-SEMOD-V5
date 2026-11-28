#pragma once

#include <cstdint>
#include <string>

#include "Engine_structs.hpp"
#include "CoreUObject_structs.hpp"

namespace SDK {
class UWorld;
class ULevel;
}

namespace semod::map_change_transform {

// Native bridge for UE4.27 UWorld::AddToWorld.  AddToWorld is not a UFUNCTION,
// so an injected Shipping DLL cannot call/intercept it through ProcessEvent.
// The hook is installed lazily when the user first applies a Persistent Map
// transform.  If the runtime build cannot be resolved safely, the feature
// fails closed instead of committing an identity FakePersistent map.
bool EnsureAddToWorldHook(std::string* error = nullptr) noexcept;

void Arm(
    SDK::UWorld* world,
    const SDK::FName& targetPackage,
    const SDK::FTransform& desiredTransform,
    std::uint64_t revision) noexcept;

void Disarm() noexcept;

bool IsHookInstalled() noexcept;
bool IsArmed() noexcept;
bool WasIntercepted(std::uint64_t revision) noexcept;
std::uint64_t LastInterceptedRevision() noexcept;
std::string LastError();

} // namespace semod::map_change_transform
