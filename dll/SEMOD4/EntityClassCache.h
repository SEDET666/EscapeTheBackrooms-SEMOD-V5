#pragma once

#include <cstdint>
#include <string_view>
#include <unordered_map>

namespace semod {

struct EntityClassIdentity final {
    const void* object = nullptr;
    int index = -1;
    int nameIndex = 0;
    std::uint32_t nameNumber = 0;
    const void* outer = nullptr;

    bool operator==(const EntityClassIdentity&) const = default;
};

inline bool IsEntityClassSoftPath(std::string_view path) noexcept {
    // Match the authored directory, including non-Character entity actors.
    return path.starts_with("/Game/Entity/");
}

class EntityClassCache final {
public:
    template<class ResolveSoftPath>
    bool IsEntity(const EntityClassIdentity& identity, ResolveSoftPath&& resolve) {
        if (!identity.object) return false;
        const auto found = entries_.find(identity.object);
        if (found != entries_.end() && found->second.identity == identity) {
            return found->second.entity;
        }
        // Resolve before insertion: nested UE events must not invalidate an iterator.
        const auto path = resolve();
        const bool entity = IsEntityClassSoftPath(path);
        if (!path.empty() && path.front() == '/') {
            entries_.insert_or_assign(identity.object, Entry{identity, entity});
        } else {
            // A failed conversion or SDK short name is not a negative classification.
            entries_.erase(identity.object);
        }
        return entity;
    }

    void Clear() { entries_.clear(); }

private:
    struct Entry final {
        EntityClassIdentity identity;
        bool entity;
    };
    std::unordered_map<const void*, Entry> entries_;
};

} // namespace semod
