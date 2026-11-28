#pragma once

namespace SDK {
class AActor;
class UClass;
class UWorld;
}

namespace semod::world {

// Returns the UWorld currently owned by the game's viewport. This is a direct
// pointer read and never invokes Blueprint/ProcessEvent.
SDK::UWorld* CurrentGameWorld() noexcept;
// Actual GameInstance PreLoadMap notification, before UE teardown/GC.
// Reject the outgoing identity until a stable replacement viewport world exists.
void NotifyMapLoadBegin() noexcept;

// Returns the world that owns an actor through Actor.Outer -> ULevel.OwningWorld.
SDK::UWorld* ActorWorld(const SDK::AActor* actor) noexcept;

// Verifies that actor is a live, non-CDO instance of actorClass in world.
bool IsLiveActorInWorld(
    const SDK::AActor* actor,
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept;

// Searches only the active world's ULevel::Actors arrays. It does not scan the
// global UObject array and does not call UGameplayStatics/ProcessEvent.
SDK::AActor* FindActorInWorld(
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept;

} // namespace semod::world
