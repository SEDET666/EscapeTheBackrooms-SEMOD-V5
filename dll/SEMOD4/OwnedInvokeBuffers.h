#pragma once
#include <algorithm>
#include <vector>

namespace semod::reflection {
template<class Array, class Free>
struct OwnedInvokeBuffers {
    std::vector<Array*> arrays;
private:
    // Reserve while registering ownership, when allocation failure can still
    // propagate normally. Cleanup also runs during exception unwinding.
    std::vector<void*> freed_;
public:

    void TrackArray(Array* array) {
        if (array && std::find(arrays.begin(), arrays.end(), array) == arrays.end()) {
            if (freed_.capacity() <= arrays.size())
                freed_.reserve((std::max)(arrays.size() + 1, freed_.capacity() * 2));
            arrays.push_back(array);
        }
    }

    ~OwnedInvokeBuffers() {
        // Aliased parent arrays can share nested headers. Snapshot every
        // allocation before freeing anything, then clear every still-live
        // header. Otherwise freeing one parent invalidates a sibling's child.
        for (auto it = arrays.rbegin(); it != arrays.rend(); ++it) {
            Array* array = *it;
            if (array && array->data &&
                std::find(freed_.begin(), freed_.end(), array->data) == freed_.end())
                freed_.push_back(array->data); // reserved by TrackArray
        }
        for (auto* array : arrays) {
            if (!array) continue;
            array->data = nullptr;
            array->num = array->max = 0;
        }
        for (auto* buffer : freed_) Free{}(buffer);
    }
};
}
