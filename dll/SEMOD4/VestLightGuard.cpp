#include "VestLightGuard.h"

#include "GameThreadDispatcher.h"
#include "IncrementalActorScan.h"
#include "RuntimeResourceCatalog.h"
#include "WorldResolver.h"
#include "CoreUObject_classes.hpp"
#include "Engine_classes.hpp"

#include <atomic>
#include <chrono>
#include <string>
#include <string_view>

namespace semod::vest_light_guard {
namespace {
std::atomic<bool> gEnabled{false};
std::atomic<bool> gSweepRequested{false};
std::atomic<bool> gCleanupPending{false};
std::atomic<std::uint64_t> gBlocked{0}, gDestroyed{0};
// Never read these from the ProcessEvent filter or the pipe worker.
SDK::UWorld* gSweepWorld = nullptr;
SDK::ULevel* gSweepLevel = nullptr;
ActorScanCursor gCursor{};
bool gScanning = false;
thread_local bool gInsideDestroy = false;

bool EqualPath(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

SDK::AActor* MatchingActor(const SDK::UObject* object) {
    if (!object || object->IsDefaultObject() || !object->Class) return nullptr;
    // Skip every unrelated actor before constructing its package path. Compare
    // the full path as well: another package can use the same Blueprint name.
    if (!EqualPath(object->Class->Name.GetRawString(), "BP_item_VestLight_C") ||
        !EqualPath(runtime_catalog::ClassPath(object->Class), kHandClassPath) ||
        !object->IsA(SDK::AActor::StaticClass())) return nullptr;
    return static_cast<SDK::AActor*>(const_cast<SDK::UObject*>(object));
}

void Destroy(SDK::AActor* actor) {
    if (!actor || actor->bActorIsBeingDestroyed || gInsideDestroy) return;
    gInsideDestroy = true;
    actor->K2_DestroyActor();
    gInsideDestroy = false;
    if (actor->bActorIsBeingDestroyed) gDestroyed.fetch_add(1, std::memory_order_relaxed);
}

void DestroyProtected(SDK::AActor* actor) noexcept {
    __try { Destroy(actor); }
    __except (EXCEPTION_EXECUTE_HANDLER) { gInsideDestroy = false; }
}

bool BlockBeginPlayUnprotected(const SDK::UObject* object) {
    auto* actor = MatchingActor(object);
    if (!actor) return false;
    gBlocked.fetch_add(1, std::memory_order_relaxed);
    // During travel the dispatcher may not yet know the new game thread.
    // Suppress the Blueprint immediately and let the next qualified pump
    // destroy it; never mutate a UObject from an unqualified/worker thread.
    if (GameThreadDispatcher::Instance().IsGameThread()) DestroyProtected(actor);
    if (!actor->bActorIsBeingDestroyed) RequestSweep();
    return true;
}

void PumpUnprotected(SDK::UWorld* world) {
    if (!Enabled()) {
        gSweepWorld = nullptr; gSweepLevel = nullptr; gCursor = {}; gScanning = false;
        gCleanupPending.store(false, std::memory_order_release);
        return;
    }
    if (!world) return;
    if (world != gSweepWorld || world->PersistentLevel != gSweepLevel) {
        gSweepWorld = world; gSweepLevel = world->PersistentLevel;
        gSweepRequested.store(true, std::memory_order_release);
    }
    if (gSweepRequested.exchange(false, std::memory_order_acq_rel)) { gCursor = {}; gScanning = true; }
    if (!gScanning) return;
    gCleanupPending.store(true, std::memory_order_release);
    // One finite pass on activation/rebind. No polling of GObjects and no
    // synchronous asset load. New spawns are covered by the BeginPlay hook.
    const bool done = PumpActorScan(gCursor, world, [world](SDK::AActor* actor) {
        if (!Enabled()) return;
        auto* target = MatchingActor(actor);
        if (target && !target->bActorIsBeingDestroyed && world::ActorWorld(target) == world) DestroyProtected(target);
    }, 512, std::chrono::microseconds(500));
    if (done) { gScanning = false; gCleanupPending.store(false, std::memory_order_release); }
}
}

void SetEnabled(bool enabled) noexcept {
    if (gEnabled.exchange(enabled, std::memory_order_acq_rel) != enabled) {
        gSweepRequested.store(enabled, std::memory_order_release);
        gCleanupPending.store(enabled, std::memory_order_release);
    }
}
bool Enabled() noexcept { return gEnabled.load(std::memory_order_acquire); }
void RequestSweep() noexcept {
    gSweepRequested.store(true, std::memory_order_release);
    gCleanupPending.store(true, std::memory_order_release);
}
void Pump(SDK::UWorld* world) noexcept {
    if (!GameThreadDispatcher::Instance().IsGameThread()) return;
    __try { PumpUnprotected(world); }
    __except (EXCEPTION_EXECUTE_HANDLER) { gInsideDestroy = false; RequestSweep(); }
}
bool BlockBeginPlay(const SDK::UObject* object) noexcept {
    if (!Enabled()) return false;
    __try { return BlockBeginPlayUnprotected(object); }
    __except (EXCEPTION_EXECUTE_HANDLER) { gInsideDestroy = false; return false; }
}
std::uint64_t BlockedCount() noexcept { return gBlocked.load(std::memory_order_relaxed); }
std::uint64_t DestroyedCount() noexcept { return gDestroyed.load(std::memory_order_relaxed); }
bool CleanupPending() noexcept { return gCleanupPending.load(std::memory_order_acquire); }
}
