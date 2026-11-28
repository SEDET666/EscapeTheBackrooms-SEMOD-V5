#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>

namespace semod {

struct ActorScanCursor final {
    int level = 0;
    int actor = 0;
};

// Resolve arrays afresh on each slice: streaming can reallocate them between pumps.
template<class World, class Visitor>
bool PumpActorScan(
    ActorScanCursor& cursor,
    World* world,
    Visitor&& visit,
    std::size_t maximumVisits = 96,
    std::chrono::microseconds budget = std::chrono::microseconds(350)) {
    if (!world) return true;
    const auto deadline = std::chrono::steady_clock::now() + budget;
    std::size_t visited = 0;
    while (cursor.level < std::clamp(world->Levels.Num(), 0, 4096) &&
           visited < maximumVisits) {
        if (visited != 0 && std::chrono::steady_clock::now() >= deadline) return false;
        ++visited;
        auto* level = world->Levels[cursor.level];
        if (!level || level->OwningWorld != world ||
            cursor.actor >= std::clamp(level->Actors.Num(), 0, 1000000)) {
            ++cursor.level;
            cursor.actor = 0;
            continue;
        }
        const int slot = cursor.actor++;
        const int actorCount = level->Actors.Num();
        auto* actor = level->Actors[slot];
        if (actor) visit(actor);
        // DestroyActor may erase or swap-remove this slot. Revisit its replacement
        // instead of skipping it; all arrays are resolved again after the callback.
        if (cursor.level < world->Levels.Num() && world->Levels[cursor.level] == level &&
            level->OwningWorld == world && level->Actors.Num() < actorCount &&
            slot < level->Actors.Num() && level->Actors[slot] != actor) {
            cursor.actor = slot;
        }
    }
    return cursor.level >= std::clamp(world->Levels.Num(), 0, 4096);
}

} // namespace semod
