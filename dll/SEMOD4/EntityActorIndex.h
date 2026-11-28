#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <limits>

namespace semod {

struct IndexedEntityActor final {
    const void* object = nullptr;
    int index = -1;
    int nameIndex = 0;
    std::uint32_t nameNumber = 0;
    const void* type = nullptr;
    const void* outer = nullptr;
    bool operator==(const IndexedEntityActor&) const = default;
};

class EntityActorIndex final {
public:
    bool Upsert(const IndexedEntityActor& actor) {
        const auto found = actors_.find(actor.object);
        if (found != actors_.end() && found->second == actor) return false;
        actors_.insert_or_assign(actor.object, actor);
        return true;
    }

    void Erase(const IndexedEntityActor& actor) {
        const auto found = actors_.find(actor.object);
        if (found != actors_.end() && found->second == actor) actors_.erase(found);
    }

    std::deque<IndexedEntityActor> Snapshot() const {
        std::deque<IndexedEntityActor> result;
        for (const auto& [_, actor] : actors_) result.push_back(actor);
        return result;
    }

    template<class IsLive> void Prune(IsLive&& live) {
        for (auto it = actors_.begin(); it != actors_.end();) {
            if (!live(it->second)) it = actors_.erase(it);
            else ++it;
        }
    }

    void Clear() { actors_.clear(); }
    std::size_t Size() const { return actors_.size(); }

private:
    std::unordered_map<const void*, IndexedEntityActor> actors_;
};

// Work scales with entity count, never with the number of map props. Permit
// the first UE call, then yield if destruction has exhausted this frame's budget.
template<class Destroy>
int DrainIndexedEntities(std::deque<IndexedEntityActor>& targets, Destroy&& destroy,
    std::chrono::microseconds budget = std::chrono::microseconds(2000),
    std::size_t maximumVisits = std::numeric_limits<std::size_t>::max()) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    int destroyed = 0;
    bool visited = false;
    std::size_t visits = 0;
    while (!targets.empty() && visits++ < maximumVisits) {
        if (visited && std::chrono::steady_clock::now() >= deadline) break;
        const auto actor = targets.front();
        targets.pop_front();
        if (destroy(actor)) ++destroyed;
        visited = true;
    }
    return destroyed;
}

} // namespace semod
