#pragma once
#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace semod::script_vm {
// The third-argument UE ABI cannot identify execCallMath's function from the
// caller's FFrame. Bind a private fourth argument (slot identity) in a tiny x64
// tail thunk, preserving Context/Stack/Result and the caller's return address.
// Build once as RW, publish only after RX + instruction-cache flush. Never RWX.
class NativeExecBindings final {
    void* memory_ = nullptr;
    std::size_t count_ = 0;
    void* slots_ = nullptr;
    std::size_t slotSize_ = 0;
    void* dispatch_ = nullptr;
    static constexpr std::size_t Stride = 32;
public:
    bool Initialize(void* slots, std::size_t slotSize, std::size_t count, void* dispatch) noexcept {
        if (memory_) return count == count_ && slots == slots_ && slotSize == slotSize_ && dispatch == dispatch_;
        if (!slots || !slotSize || !count || !dispatch ||
            count > (std::numeric_limits<std::size_t>::max)() / Stride ||
            count > (std::numeric_limits<std::size_t>::max)() / slotSize) return false;
        const auto bytes = count * Stride;
        auto* p = static_cast<unsigned char*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!p) return false;
        for (std::size_t i = 0; i < count; ++i) {
            auto* t = p + i * Stride;
            std::memset(t, 0xcc, Stride);
            const unsigned char head[] = {0xf3,0x0f,0x1e,0xfa,0x49,0xb9}; // ENDBR64; mov r9, slot
            std::memcpy(t, head, sizeof(head));
            const auto slot = reinterpret_cast<std::uintptr_t>(slots) + i * slotSize;
            std::memcpy(t + 6, &slot, 8);
            t[14] = 0x48; t[15] = 0xb8; // mov rax, dispatch
            std::memcpy(t + 16, &dispatch, 8);
            t[24] = 0xff; t[25] = 0xe0; // jmp rax (no extra frame/unwind record)
        }
        DWORD previous = 0;
        if (!VirtualProtect(p, bytes, PAGE_EXECUTE_READ, &previous) ||
            !FlushInstructionCache(GetCurrentProcess(), p, bytes)) {
            VirtualFree(p, 0, MEM_RELEASE);
            return false;
        }
        memory_ = p; count_ = count; slots_ = slots; slotSize_ = slotSize; dispatch_ = dispatch;
        return true;
    }
    void* At(std::size_t index) const noexcept {
        return memory_ && index < count_ ? static_cast<unsigned char*>(memory_) + index * Stride : nullptr;
    }
    // Retain this bounded 2 MiB arena for process lifetime: a game thread may
    // already have fetched an ExecFunction pointer when restore completes.
    // Re-enable reuses the same immutable RX arena, with no growing allocation.
};
} // namespace semod::script_vm
