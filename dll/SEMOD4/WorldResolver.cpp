#include "WorldResolver.h"

#include "CoreUObject_classes.hpp"
#include "Engine_classes.hpp"

#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace semod::world {
namespace {

constexpr int32_t kMaximumWorldLevels = 4096;
constexpr int32_t kMaximumActorsPerLevel = 1'000'000;

std::atomic<SDK::UEngine*> gCachedEngine{nullptr};

// The viewport can expose a replacement UWorld for a few frames while a
// travel/reset is in progress.  Publishing every observed pointer directly
// makes the dispatcher rebuild all world-owned state for each IPC request.  A
// candidate must therefore remain visible for a short, bounded window before
// it replaces the last published world.  The atomics keep this resolver safe
// when a read-only callback asks for the world from a non-game thread.
std::atomic<SDK::UWorld*> gPublishedWorld{nullptr};
// PreLoadMap runs before outgoing-world teardown. A timed quarantine alone
// expires inside a slow LoadMap and can rebind the still-visible old viewport.
// Block that exact identity until the viewport publishes a replacement. These
// are value-only identities; the outgoing pointer is never dereferenced later.
std::atomic<bool> gMapLoadPending{false};
std::atomic<SDK::UWorld*> gLoadingFromWorld{nullptr};
std::atomic<SDK::ULevel*> gLoadingFromLevel{nullptr};
std::atomic<std::int32_t> gLoadingFromIndex{-1},gLoadingFromSerial{0};
std::atomic<SDK::UWorld*> gCandidateWorld{nullptr};
std::atomic<std::uint64_t> gCandidateSinceMs{0};
std::atomic<std::uint32_t> gCandidateSamples{0};

// Validate the viewport chain on every observation. A few frames confirm the
// replacement without imposing a seconds-long delay on legitimate travel.
constexpr std::uint32_t kWorldCandidateSamples = 3;
constexpr std::uint64_t kWorldCandidateWindowMs = 50;

bool IsReadableAddress(const void* address, std::size_t size) noexcept {
    if (!address || size == 0) {
        return false;
    }

    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) == 0 ||
        info.State != MEM_COMMIT ||
        (info.Protect & PAGE_GUARD) != 0 ||
        info.Protect == PAGE_NOACCESS) {
        return false;
    }

    const DWORD baseProtection = info.Protect & 0xFFu;
    const bool readable =
        baseProtection == PAGE_READONLY ||
        baseProtection == PAGE_READWRITE ||
        baseProtection == PAGE_WRITECOPY ||
        baseProtection == PAGE_EXECUTE_READ ||
        baseProtection == PAGE_EXECUTE_READWRITE ||
        baseProtection == PAGE_EXECUTE_WRITECOPY;
    if (!readable) {
        return false;
    }

    const auto start = reinterpret_cast<std::uintptr_t>(address);
    const auto regionStart = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    const auto regionEnd = regionStart + info.RegionSize;
    return start >= regionStart && start + size >= start && start + size <= regionEnd;
}

bool IsLiveEngineObject(SDK::UEngine* engine) noexcept {
    if (!engine || !IsReadableAddress(engine, sizeof(SDK::UObject)) ||
        engine->IsDefaultObject() ||
        !engine->IsA(SDK::UEngine::StaticClass())) {
        return false;
    }
    // UEngine is process-global and survives map travel.  Do not require an
    // UObject array index round-trip here: the array is rebuilt during GC and
    // its transient index can disagree with a still-live engine pointer,
    // which would make every CurrentGameWorld() call rescan candidates and
    // expose a different viewport world to the dispatcher.
    return true;
}

bool IsUsableGameInstance(SDK::UGameInstance* gameInstance) noexcept {
    if (!gameInstance || !IsReadableAddress(gameInstance, sizeof(SDK::UObject)) ||
        gameInstance->IsDefaultObject() ||
        !gameInstance->IsA(SDK::UGameInstance::StaticClass()) ||
        !IsReadableAddress(&gameInstance->LocalPlayers,
                           sizeof(gameInstance->LocalPlayers))) {
        return false;
    }
    const int32_t localCount = gameInstance->LocalPlayers.Num();
    if (localCount < 0 || localCount > 16) return false;
    if (localCount == 0) return true;
    auto* locals = gameInstance->LocalPlayers.GetDataPtr();
    return locals && IsReadableAddress(locals, sizeof(SDK::ULocalPlayer*));
}

bool IsViewportWorldChainUsable(
    SDK::UGameViewportClient* viewport,
    SDK::UWorld* world) noexcept {
    if (!viewport || !world ||
        !IsReadableAddress(viewport, sizeof(SDK::UObject)) ||
        viewport->IsDefaultObject() ||
        !viewport->IsA(SDK::UGameViewportClient::StaticClass()) ||
        !IsReadableAddress(&viewport->World, sizeof(viewport->World)) ||
        viewport->World != world ||
        !IsReadableAddress(world, sizeof(SDK::UObject)) ||
        world->IsDefaultObject() ||
        !world->IsA(SDK::UWorld::StaticClass()) ||
        !IsReadableAddress(&world->OwningGameInstance,
                           sizeof(world->OwningGameInstance))) {
        return false;
    }

    SDK::UGameInstance* gameInstance = world->OwningGameInstance;
    // During bootstrap/travel UE may not have assigned a game instance yet.
    // Wait for the viewport chain to recover before exposing any world.
    if (!gameInstance || !IsUsableGameInstance(gameInstance)) return false;

    if (IsReadableAddress(&viewport->GameInstance,
                          sizeof(viewport->GameInstance)) &&
        viewport->GameInstance && viewport->GameInstance != gameInstance) {
        return false;
    }
    return true;
}

void ClearWorldCandidate() noexcept {
    gCandidateWorld.store(nullptr, std::memory_order_release);
    gCandidateSinceMs.store(0, std::memory_order_release);
    gCandidateSamples.store(0, std::memory_order_release);
}

// A packaged UE process can keep more than one UEngine-shaped object in the
// global object array while a map is being torn down.  The first non-CDO entry
// is not necessarily the engine driving the on-screen game viewport.  Validate
// the complete viewport -> world -> game-instance chain before selecting one.
int ScoreEngineWorldCandidate(
    SDK::UEngine* engine,
    SDK::UWorld** worldOut) noexcept {
    if (worldOut) *worldOut = nullptr;
    if (!engine || !IsReadableAddress(engine, sizeof(SDK::UObject)) ||
        engine->IsDefaultObject() ||
        !engine->IsA(SDK::UEngine::StaticClass()) ||
        !IsReadableAddress(&engine->GameViewport,
                           sizeof(engine->GameViewport))) {
        return -1;
    }

    SDK::UGameViewportClient* viewport = engine->GameViewport;
    if (!viewport ||
        !IsReadableAddress(viewport, sizeof(SDK::UObject)) ||
        viewport->IsDefaultObject() ||
        !viewport->IsA(SDK::UGameViewportClient::StaticClass()) ||
        !IsReadableAddress(&viewport->World, sizeof(viewport->World))) {
        return -1;
    }

    SDK::UWorld* world = viewport->World;
    if (!IsViewportWorldChainUsable(viewport, world)) {
        return -1;
    }

    int score = 1;
    SDK::UGameInstance* gameInstance = world->OwningGameInstance;
    if (!gameInstance ||
        !IsReadableAddress(gameInstance, sizeof(SDK::UObject)) ||
        gameInstance->IsDefaultObject() ||
        !gameInstance->IsA(SDK::UGameInstance::StaticClass())) {
        if (worldOut) *worldOut = world;
        return score;
    }
    score += 2;

    if (viewport->GameInstance == gameInstance) score += 2;

    if (!IsReadableAddress(&gameInstance->LocalPlayers,
                           sizeof(gameInstance->LocalPlayers))) {
        if (worldOut) *worldOut = world;
        return score;
    }

    const int32_t localCount = gameInstance->LocalPlayers.Num();
    SDK::ULocalPlayer* const* locals = gameInstance->LocalPlayers.GetDataPtr();
    if (localCount <= 0 || localCount > 16 || !locals ||
        !IsReadableAddress(locals, sizeof(SDK::ULocalPlayer*))) {
        if (worldOut) *worldOut = world;
        return score;
    }
    score += 2;

    SDK::ULocalPlayer* local = gameInstance->LocalPlayers[0];
    if (local && IsReadableAddress(local, sizeof(SDK::UObject)) &&
        !local->IsDefaultObject() &&
        local->IsA(SDK::ULocalPlayer::StaticClass())) {
        score += 1;
        if (IsReadableAddress(&local->PlayerController,
                              sizeof(local->PlayerController)) &&
            local->PlayerController &&
            IsReadableAddress(local->PlayerController, sizeof(SDK::UObject)) &&
            !local->PlayerController->IsDefaultObject() &&
            local->PlayerController->IsA(SDK::APlayerController::StaticClass())) {
            score += 2;
        }
    }

    if (worldOut) *worldOut = world;
    return score;
}

SDK::UEngine* FindEngineUnprotected() noexcept {
    // UEngine is process-global. During map teardown its GameViewport/World
    // chain can be temporarily null or point at a transition world, but that
    // must not make the resolver select another UEngine-shaped UObject from
    // GObjects. Doing so causes the dispatcher to observe a different UWorld
    // on every IPC request and repeatedly rebuild all world-bound state. Keep
    // the first structurally valid engine cached and wait for its viewport to
    // recover instead.
    SDK::UEngine* cachedEngine =
        gCachedEngine.load(std::memory_order_acquire);
    if (cachedEngine && IsLiveEngineObject(cachedEngine)) {
        return cachedEngine;
    }

    gCachedEngine.store(nullptr, std::memory_order_release);
    SDK::UClass* engineClass = SDK::UEngine::StaticClass();
    if (!engineClass) {
        return nullptr;
    }

    auto* objects = SDK::UObject::GObjects.GetTypedPtr();
    if (!objects) {
        return nullptr;
    }

    const int32_t count = objects->Num();
    if (count <= 0) {
        return nullptr;
    }

    SDK::UEngine* bestEngine = nullptr;
    SDK::UWorld* bestWorld = nullptr;
    int bestScore = -1;
    for (int32_t index = 0; index < count; ++index) {
        SDK::UObject* object = objects->GetByIndex(index);
        if (!object || !IsReadableAddress(object, sizeof(void*))) {
            continue;
        }
        if (object->IsDefaultObject() || !object->IsA(engineClass) ||
            !IsLiveEngineObject(static_cast<SDK::UEngine*>(object))) {
            continue;
        }

        SDK::UWorld* candidateWorld = nullptr;
        const int candidateScore = ScoreEngineWorldCandidate(
            static_cast<SDK::UEngine*>(object), &candidateWorld);
        if (candidateScore > bestScore) {
            bestScore = candidateScore;
            bestEngine = static_cast<SDK::UEngine*>(object);
            bestWorld = candidateWorld;
        }
    }
    (void)bestWorld;
    gCachedEngine.store(
        bestScore >= 1 ? bestEngine : nullptr, std::memory_order_release);
    return gCachedEngine.load(std::memory_order_acquire);
}

std::int32_t WorldObjectSerial(const SDK::UWorld* world) noexcept {
    if(!world || !SDK::UObject::GObjects || world->Index<0 || world->Index>=SDK::UObject::GObjects->Num())return 0;
    auto* array=SDK::UObject::GObjects.GetTypedPtr();
    auto** chunks=array->GetDecrytedObjPtr();const auto chunk=world->Index/SDK::TUObjectArray::ElementsPerChunk;
    if(!chunks || chunk>=array->NumChunks || !chunks[chunk])return 0;
    auto* item=&chunks[chunk][world->Index%SDK::TUObjectArray::ElementsPerChunk];
    if(item->Object!=world)return 0;
    std::int32_t serial=0;std::memcpy(&serial,reinterpret_cast<const unsigned char*>(item)+0x10,4);return serial;
}

SDK::UWorld* CurrentGameWorldUnprotected() noexcept {
    SDK::UEngine* engine = FindEngineUnprotected();
    if (!engine) {
        return nullptr;
    }

    // A cached engine can temporarily lose its viewport during teardown. Keep
    // the engine cache intact and simply report no current world until the
    // same engine publishes a valid viewport/world chain again.
    SDK::UGameViewportClient* viewport = nullptr;
    if (!IsReadableAddress(&engine->GameViewport,
                           sizeof(engine->GameViewport)) ||
        !(viewport = engine->GameViewport) ||
        !IsReadableAddress(viewport, sizeof(SDK::UObject)) ||
        viewport->IsDefaultObject() ||
        !viewport->IsA(SDK::UGameViewportClient::StaticClass()) ||
        !IsReadableAddress(&viewport->World, sizeof(viewport->World))) {
        return nullptr;
    }

    SDK::UWorld* observedWorld = viewport->World;
    if (!IsViewportWorldChainUsable(viewport, observedWorld)) {
        // Readability is not authority: the outgoing world may still be alive
        // while its actors/components are being destroyed.
        return nullptr;
    }

    const bool mapLoadPending=gMapLoadPending.load(std::memory_order_acquire);
    if(mapLoadPending && observedWorld==gLoadingFromWorld.load(std::memory_order_relaxed) &&
        observedWorld->Index==gLoadingFromIndex.load(std::memory_order_relaxed) &&
        WorldObjectSerial(observedWorld)==gLoadingFromSerial.load(std::memory_order_relaxed) &&
        observedWorld->PersistentLevel==gLoadingFromLevel.load(std::memory_order_relaxed))return nullptr;

    SDK::UWorld* publishedWorld =
        gPublishedWorld.load(std::memory_order_acquire);
    if (!publishedWorld && !mapLoadPending) {
        gPublishedWorld.store(observedWorld, std::memory_order_release);
        ClearWorldCandidate();
        return observedWorld;
    }
    if (publishedWorld == observedWorld && !mapLoadPending) {
        ClearWorldCandidate();
        return publishedWorld;
    }

    // Never inspect or return the outgoing world here. It may already have
    // been collected; only the viewport's stable replacement is authoritative.
    const std::uint64_t nowMs = static_cast<std::uint64_t>(GetTickCount64());
    SDK::UWorld* candidate =
        gCandidateWorld.load(std::memory_order_relaxed);
    if (candidate != observedWorld) {
        gCandidateWorld.store(observedWorld, std::memory_order_relaxed);
        gCandidateSinceMs.store(nowMs, std::memory_order_relaxed);
        gCandidateSamples.store(1, std::memory_order_relaxed);
        return nullptr;
    }

    const std::uint32_t samples =
        gCandidateSamples.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::uint64_t since =
        gCandidateSinceMs.load(std::memory_order_relaxed);
    if (samples < kWorldCandidateSamples || since == 0 || nowMs < since ||
        nowMs - since < kWorldCandidateWindowMs) {
        return nullptr;
    }

    gPublishedWorld.store(observedWorld, std::memory_order_release);
    gMapLoadPending.store(false,std::memory_order_release);
    ClearWorldCandidate();
    return observedWorld;
}

void NotifyMapLoadBeginUnprotected() noexcept {
    if(gMapLoadPending.load(std::memory_order_acquire))return;
    SDK::UEngine* engine=FindEngineUnprotected();
    SDK::UGameViewportClient* viewport=engine ? engine->GameViewport : nullptr;
    SDK::UWorld* outgoing=viewport ? viewport->World : nullptr;
    if(!IsViewportWorldChainUsable(viewport,outgoing))outgoing=nullptr;
    gLoadingFromWorld.store(outgoing,std::memory_order_relaxed);
    gLoadingFromLevel.store(outgoing?outgoing->PersistentLevel:nullptr,std::memory_order_relaxed);
    gLoadingFromIndex.store(outgoing?outgoing->Index:-1,std::memory_order_relaxed);
    gLoadingFromSerial.store(outgoing?WorldObjectSerial(outgoing):0,std::memory_order_relaxed);
    ClearWorldCandidate();
    gMapLoadPending.store(true,std::memory_order_release);
}

SDK::UWorld* ActorWorldUnprotected(const SDK::AActor* actor) noexcept {
    if (!actor || !IsReadableAddress(actor, sizeof(void*)) ||
        actor->IsDefaultObject() || actor->bActorIsBeingDestroyed) {
        return nullptr;
    }

    SDK::UObject* outer = actor->Outer;
    SDK::UClass* levelClass = SDK::ULevel::StaticClass();
    if (!outer || !levelClass || !IsReadableAddress(outer, sizeof(void*)) ||
        !outer->IsA(levelClass)) {
        return nullptr;
    }

    auto* level = static_cast<SDK::ULevel*>(outer);
    SDK::UWorld* world = level->OwningWorld;
    if (!world || !IsReadableAddress(world, sizeof(void*))) {
        return nullptr;
    }
    return world;
}

bool IsLiveActorInWorldUnprotected(
    const SDK::AActor* actor,
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept {
    if (!actor || !world || !actorClass ||
        !IsReadableAddress(actor, sizeof(void*))) {
        return false;
    }
    if (actor->IsDefaultObject() || actor->bActorIsBeingDestroyed ||
        !actor->IsA(actorClass)) {
        return false;
    }
    return ActorWorldUnprotected(actor) == world;
}

SDK::AActor* FindActorInWorldUnprotected(
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept {
    if (!world || !actorClass || !IsReadableAddress(world, sizeof(void*))) {
        return nullptr;
    }

    const int32_t levelCount = world->Levels.Num();
    SDK::ULevel* const* levels = world->Levels.GetDataPtr();
    if (levelCount <= 0 || levelCount > kMaximumWorldLevels || !levels ||
        !IsReadableAddress(levels, sizeof(SDK::ULevel*))) {
        return nullptr;
    }

    SDK::AActor* newest = nullptr;
    int32_t newestIndex = -1;

    for (int32_t levelIndex = 0; levelIndex < levelCount; ++levelIndex) {
        SDK::ULevel* level = levels[levelIndex];
        if (!level || !IsReadableAddress(level, sizeof(void*)) ||
            level->OwningWorld != world) {
            continue;
        }

        const int32_t actorCount = level->Actors.Num();
        SDK::AActor* const* actors = level->Actors.GetDataPtr();
        if (actorCount <= 0 || actorCount > kMaximumActorsPerLevel || !actors ||
            !IsReadableAddress(actors, sizeof(SDK::AActor*))) {
            continue;
        }

        for (int32_t actorIndex = 0; actorIndex < actorCount; ++actorIndex) {
            SDK::AActor* actor = actors[actorIndex];
            if (!actor || !IsReadableAddress(actor, sizeof(void*)) ||
                actor->Outer != level || actor->IsDefaultObject() ||
                actor->bActorIsBeingDestroyed || !actor->IsA(actorClass)) {
                continue;
            }

            if (actor->Index > newestIndex) {
                newest = actor;
                newestIndex = actor->Index;
            }
        }
    }

    return newest;
}

} // namespace

void NotifyMapLoadBegin() noexcept {
    __try { NotifyMapLoadBeginUnprotected(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        // Fail closed until a fresh viewport/world can be validated.
        gMapLoadPending.store(true,std::memory_order_release);
    }
}

SDK::UWorld* CurrentGameWorld() noexcept {
    __try {
        return CurrentGameWorldUnprotected();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

SDK::UWorld* ActorWorld(const SDK::AActor* actor) noexcept {
    __try {
        return ActorWorldUnprotected(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool IsLiveActorInWorld(
    const SDK::AActor* actor,
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept {
    __try {
        return IsLiveActorInWorldUnprotected(actor, world, actorClass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

SDK::AActor* FindActorInWorld(
    SDK::UWorld* world,
    SDK::UClass* actorClass) noexcept {
    __try {
        return FindActorInWorldUnprotected(world, actorClass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

} // namespace semod::world

