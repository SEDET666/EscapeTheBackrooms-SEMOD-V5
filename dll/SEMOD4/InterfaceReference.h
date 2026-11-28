#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace semod::reflection {
// UE4 FImplementedInterface and TArray layouts. The SDK pads out UClass's
// interface table, so locate it inside the SDK's bounded class layout, without
// assuming a game-specific offset. Never dereference a candidate table directly.
struct ImplementedInterface {
    std::uintptr_t type = 0;
    std::int32_t offset = 0;
    std::uint8_t blueprint = 0;
    std::uint8_t padding[3]{};
};
static_assert(sizeof(ImplementedInterface) == 16);

template<class Read, class Valid, class Matches>
bool FindInterfaceImplementation(std::uintptr_t type, std::size_t begin,
        std::size_t end, Read read, Valid valid, Matches matches,
        ImplementedInterface* result) {
    struct Array { std::uintptr_t data; std::int32_t num, max; };
    static_assert(sizeof(Array) == 16);
    if (!type || !result || end < begin || end > 4096) return false;
    bool found = false;
    for (auto offset = begin; offset + sizeof(Array) <= end; offset += alignof(Array)) {
        Array array{};
        if (!read(type + offset, &array, sizeof(array)) || !array.data ||
                array.num <= 0 || array.num > 256 || array.max < array.num || array.max > 4096)
            continue;
        std::vector<ImplementedInterface> entries(static_cast<std::size_t>(array.num));
        if (!read(array.data, entries.data(), entries.size() * sizeof(entries[0]))) continue;
        bool allValid = true;
        for (const auto& entry : entries) if (entry.blueprint > 1 || !valid(entry)) { allValid = false; break; }
        if (!allValid) continue;
        for (const auto& entry : entries) if (matches(entry)) {
            // An ambiguous padded layout is unsafe. Do not invent an address.
            if (found) return false;
            *result = entry; found = true;
        }
    }
    return found;
}
}
