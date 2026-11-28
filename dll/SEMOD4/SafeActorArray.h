#pragma once

#include <Windows.h>
#include <cstdint>
#include <limits>
#include <type_traits>
#include "NativeCallStatus.h"

namespace semod::validation {

template <typename Array>
bool SafeActorArrayResult(const Array& array) noexcept {
    __try {
        const std::int32_t num = array.Num();
        const std::int32_t max = array.Max();
        if (num < 0 || max < num || max > 1000000) return false;

        const auto* data = array.GetDataPtr();
        if (max == 0) return num == 0 && data == nullptr;
        if (!data) return false;

        using Element = std::remove_cv_t<std::remove_reference_t<decltype(*data)>>;
        const auto address = reinterpret_cast<std::uintptr_t>(data);
        const auto capacity = static_cast<std::uintptr_t>(max);
        if (address < 0x10000 || (address % alignof(Element)) != 0 ||
            capacity > (std::numeric_limits<std::uintptr_t>::max)() / sizeof(Element)) {
            return false;
        }
        const auto bytes = capacity * sizeof(Element);
        if (bytes > (std::numeric_limits<std::uintptr_t>::max)() - address) return false;

        const auto end = address + bytes;
        auto cursor = address;
        while (cursor < end) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) != sizeof(mbi) ||
                mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE ||
                (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
            const DWORD protection = mbi.Protect & 0xff;
            // These are owning engine-heap outputs, never code, image data,
            // mapped views or readonly buffers. Page checks validate the header
            // shape, not that a private allocation is still owned/live.
            if (protection != PAGE_READWRITE) return false;
            const auto regionBase = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
            if (mbi.RegionSize > (std::numeric_limits<std::uintptr_t>::max)() - regionBase) return false;
            const auto regionEnd = regionBase + mbi.RegionSize;
            if (regionEnd <= cursor) return false;
            cursor = (regionEnd < end) ? regionEnd : end;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename Array>
bool ActorArrayCallSucceeded(const Array& array, std::uint64_t sequence) noexcept {
    if (gNativeCallFailureSequence != sequence) return false;
    if (SafeActorArrayResult(array)) return true;
    // An impossible result is also a failed call for callers that protect
    // follow-up work using the thread-local failure sequence.
    ++gNativeCallFailureSequence;
    return false;
}

} // namespace semod::validation
