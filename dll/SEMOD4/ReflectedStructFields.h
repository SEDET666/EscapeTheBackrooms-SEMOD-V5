#pragma once
#include <algorithm>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace semod::reflection {
// ChildProperties contains only the declaring struct's fields. NetQuantize
// vectors, for example, inherit X/Y/Z from FVector rather than redeclaring them.
template<class Struct, class Field>
bool CollectStructFields(Struct* type, std::vector<Field*>& fields, std::size_t maximumFields = 4096) {
    using Base = std::remove_pointer_t<decltype(type->Super)>;
    Base* current = type;
    std::vector<Base*> parents;
    // Small structs stay allocation free. Large generated structs previously
    // compared each field to all preceding fields, making recursive metadata
    // queries quadratic. Keep the same order/cycle checks with a linear set.
    std::unordered_set<Field*> seen;
    if (fields.size() >= 64) seen.insert(fields.begin(), fields.end());
    while (current) {
        if (parents.size() >= 64 ||
            std::find(parents.begin(), parents.end(), current) != parents.end()) return false;
        parents.push_back(current);
        for (Field* field = current->ChildProperties; field; field = field->Next) {
            if (fields.size() >= maximumFields) return false;
            if (fields.size() < 64) {
                if (std::find(fields.begin(), fields.end(), field) != fields.end()) return false;
            } else {
                if (seen.empty()) seen.insert(fields.begin(), fields.end());
                if (!seen.insert(field).second) return false;
            }
            fields.push_back(field);
        }
        current = current->Super;
    }
    return true;
}
}
