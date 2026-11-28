#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// UE4.27 shipping VM identification. No absolute engine RVA or generic function
// prologue is trusted. Require .pdata function entries, FFrame field accesses,
// both callspace branches, and the ProcessInternal -> bytecode interpreter edge.
// All reads are bounded by the mapped image; the host supplies the SEH boundary.
namespace semod::script_vm {
struct FunctionRange { std::uint32_t begin = 0, end = 0; };
struct Targets { std::uint32_t internal = 0, local = 0, skip = 0; };
struct Image;
// A redirected entry requires a separate disk/body/destination proof. The
// default remains fail-closed; passing an arbitrary "allow hooks" flag is not
// sufficient to turn a branch into a trusted engine entry.
using EntryVerifier = bool (*)(const Image&, std::uint32_t, void*) noexcept;
struct Image {
    const std::uint8_t* bytes = nullptr;
    std::size_t size = 0;
    std::uint32_t text = 0, textSize = 0, table = 0, tableSize = 0;
    bool Contains(std::size_t at, std::size_t count) const noexcept {
        return bytes && at <= size && count <= size - at;
    }
    template<class T> T Read(std::size_t at) const noexcept {
        T value{};
        if (Contains(at, sizeof(T))) std::memcpy(&value, bytes + at, sizeof(T));
        return value;
    }
    bool InText(std::uint32_t at, std::size_t count = 1) const noexcept {
        return at >= text && at - text <= textSize && count <= textSize - (at - text) && Contains(at, count);
    }
    FunctionRange Function(std::size_t index) const noexcept {
        if (index >= tableSize / 12) return {};
        const auto at = table + index * 12;
        const FunctionRange r{Read<std::uint32_t>(at), Read<std::uint32_t>(at + 4)};
        if (r.end <= r.begin || !InText(r.begin, r.end - r.begin)) return {};
        return r;
    }
    std::size_t LowerBound(std::uint32_t rva) const noexcept {
        std::size_t lo = 0, hi = tableSize / 12;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (Read<std::uint32_t>(table + mid * 12) < rva) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
    FunctionRange Entry(std::uint32_t rva) const noexcept {
        const auto r = Function(LowerBound(rva));
        return r.begin == rva ? r : FunctionRange{};
    }
};

inline Image Parse(const void* base, std::size_t size) noexcept {
    Image v{static_cast<const std::uint8_t*>(base), size};
    if (!v.Contains(0, 0x40) || v.Read<std::uint16_t>(0) != 0x5a4d) return {};
    const std::size_t nt = v.Read<std::uint32_t>(0x3c);
    if (!v.Contains(nt, 24) || v.Read<std::uint32_t>(nt) != 0x4550 ||
        v.Read<std::uint16_t>(nt + 4) != 0x8664) return {};
    const auto count = v.Read<std::uint16_t>(nt + 6);
    const auto optionalSize = v.Read<std::uint16_t>(nt + 20);
    const auto opt = nt + 24;
    if (!count || count > 96 || optionalSize < 0x90 || !v.Contains(opt, optionalSize) ||
        v.Read<std::uint16_t>(opt) != 0x20b || v.Read<std::uint32_t>(opt + 0x6c) < 4 ||
        v.Read<std::uint32_t>(opt + 0x38) != size) return {};
    v.table = v.Read<std::uint32_t>(opt + 0x88);
    v.tableSize = v.Read<std::uint32_t>(opt + 0x8c);
    if (!v.table || !v.tableSize || v.tableSize % 12 || !v.Contains(v.table, v.tableSize)) return {};
    const auto sections = opt + optionalSize;
    if (!v.Contains(sections, static_cast<std::size_t>(count) * 40)) return {};
    for (std::size_t i = 0; i < count; ++i) {
        const auto s = sections + i * 40;
        if (std::memcmp(v.bytes + s, ".text\0\0\0", 8) != 0) continue;
        if (v.text || (v.Read<std::uint32_t>(s + 36) & 0x60000000u) != 0x60000000u) return {};
        v.text = v.Read<std::uint32_t>(s + 12);
        v.textSize = v.Read<std::uint32_t>(s + 8);
        if (!v.text || !v.textSize || !v.Contains(v.text, v.textSize)) return {};
    }
    return v.text ? v : Image{};
}

template<std::size_t N>
inline std::uint32_t Find(const Image& v, FunctionRange r, const std::uint8_t (&pattern)[N]) noexcept {
    if (!r.begin || r.end <= r.begin || r.end - r.begin < N || r.end - r.begin > 4096 ||
        !v.InText(r.begin, r.end - r.begin)) return 0;
    for (auto at = r.begin; at <= r.end - N; ++at)
        if (std::memcmp(v.bytes + at, pattern, N) == 0) return at;
    return 0;
}
inline bool EntryRedirected(const Image& v, std::uint32_t rva) noexcept {
    if (!v.InText(rva, 16)) return true;
    // An unowned detour must never be adopted as the interpreter. Own hooks
    // use their already validated cached target and retained trampoline.
    const auto* p = v.bytes + rva;
    return p[0] == 0xe9 || p[0] == 0xeb || p[0] == 0xcc ||
        (p[0] == 0xff && p[1] == 0x25) ||
        (p[0] == 0x48 && p[1] == 0xb8 && p[10] == 0xff && p[11] == 0xe0) ||
        (p[0] == 0x49 && p[1] == 0xbb && p[10] == 0x41 && p[11] == 0xff && p[12] == 0xe3);
}
inline bool EntryAllowed(const Image& v, std::uint32_t rva, bool owned,
                         EntryVerifier verifier, void* context) noexcept {
    return !EntryRedirected(v,rva) || owned || (verifier && verifier(v,rva,context));
}
inline bool IsLocal(const Image& v, std::uint32_t rva, bool owned = false,
                    EntryVerifier verifier = nullptr, void* context = nullptr) noexcept {
    if (rva & 15u) return false; // verified shipping VM functions are 16-byte aligned
    const auto r = v.Entry(rva);
    if (!r.begin) return false;
    // FFrame.Code; EX_Return loop; Stack.Step(Object, Buffer); EX_Nothing
    // result path. These are instruction groups, not a wildcard prologue.
    static constexpr std::uint8_t code[] = {0x48,0x8b,0x42,0x20};
    static constexpr std::uint8_t loop[] = {0x48,0x89,0x43,0x20,0x48,0x8b,0xd3,0x0f,0xb6,0xc1,0x48,0x8b,0x4b,0x18,0x4d,0x8b,0x0c,0xc6,0x41,0xff,0xd1,0x48,0x8b,0x43,0x20,0x0f,0xb6,0x08,0x80,0xf9,0x04};
    static constexpr std::uint8_t result[] = {0x80,0xf9,0x0b};
    const auto a = Find(v, r, code), b = Find(v, r, loop), c = Find(v, r, result);
    return a && b > a && c > b && EntryAllowed(v,rva,owned,verifier,context);
}
inline Targets FromInternal(const Image& v, std::uint32_t rva, std::uint32_t ownedLocal = 0,
                            EntryVerifier verifier = nullptr, void* context = nullptr) noexcept {
    if (rva & 15u) return {};
    const auto r = v.Entry(rva);
    if (!r.begin) return {};
    static constexpr std::uint8_t frame[] = {0x4c,0x8b,0x72,0x10};
    static constexpr std::uint8_t callspace[] = {0xff,0x90,0x28,0x02,0x00,0x00,0x33,0xf6,0x44,0x8b,0xf8,0xa8,0x01};
    static constexpr std::uint8_t remote[] = {0x4c,0x8b,0x4d,0x78,0x4c,0x8b,0x45,0x28};
    static constexpr std::uint8_t local[] = {0x41,0xf6,0xc7,0x02,0x74,0x10,0x4c,0x8b,0xc7,0x48,0x8b,0xd5,0x48,0x8b,0xcb,0xe8};
    const auto a = Find(v, r, frame), b = Find(v, r, callspace), c = Find(v, r, remote), d = Find(v, r, local);
    if (!a || b <= a || c <= b || d <= c || sizeof(local) + 4 > r.end - d || !v.InText(d, sizeof(local) + 4)) return {};
    if (!EntryAllowed(v,rva,false,verifier,context)) return {};
    const auto call = d + sizeof(local) - 1;
    const auto dest = static_cast<std::int64_t>(call) + 5 + v.Read<std::int32_t>(call + 1);
    if (dest <= 0 || dest > UINT32_MAX || dest == rva) return {};
    const auto target = static_cast<std::uint32_t>(dest);
    return IsLocal(v, target, target == ownedLocal,verifier,context) ? Targets{rva, target} : Targets{};
}
inline bool IsSkip(const Image& v, std::uint32_t rva) noexcept {
    if ((rva & 15u) || EntryRedirected(v, rva)) return false;
    const auto r = v.Entry(rva);
    static constexpr std::uint8_t size[] = {0x49,0x63,0x51,0x58,0x4d,0x8b,0xf1,0x4d,0x8b,0xf8};
    static constexpr std::uint8_t parms[] = {0x48,0x8b,0x53,0x20,0x49,0x8b,0x76,0x50,0x80,0x3a,0x16};
    static constexpr std::uint8_t step[] = {0x48,0x89,0x43,0x20,0x48,0x8b,0xd3,0x4d,0x8b,0x4c,0xcd,0x00,0x48,0x8b,0x4b,0x18,0x41,0xff,0xd1};
    static constexpr std::uint8_t destroy[] = {0x49,0x8b,0x9e,0x80,0x00,0x00,0x00};
    static constexpr std::uint8_t result[] = {0x8b,0x43,0x3c,0x33,0xd2,0x0f,0xaf,0x43,0x38,0x49,0x8b,0xcf,0x4c,0x63,0xc0};
    const auto a=Find(v,r,size),b=Find(v,r,parms),c=Find(v,r,step),d=Find(v,r,destroy),e=Find(v,r,result);
    return a && b>a && c>b && d>c && e>d;
}
inline std::uint32_t ResolveSkip(const Image& v, std::uint32_t processEvent) noexcept {
    if (!v.Entry(processEvent).begin) return 0;
    const auto start=v.LowerBound(processEvent);
    std::uint32_t found=0;
    for(std::size_t i=0;i<256;++i) {
        const auto r=v.Function(start+i);
        if(!r.begin || r.begin<processEvent || r.begin-processEvent>65536) break;
        if(!IsSkip(v,r.begin)) continue;
        if(found) return 0;
        found=r.begin;
    }
    return found;
}
inline Targets Resolve(const Image& v, std::uint32_t processEvent, std::uint32_t seed = 0,
                       std::uint32_t ownedLocal = 0, EntryVerifier verifier = nullptr,
                       void* context = nullptr) noexcept {
    if (!v.bytes) return {};
    if (seed) {
        auto pair = FromInternal(v, seed, ownedLocal,verifier,context);
        if (pair.internal) { pair.skip=ResolveSkip(v,pair.internal); return pair; }
    }
    // The supplied SDK identifies ProcessEvent, not either interpreter. Inspect
    // at most 256 adjacent .pdata entries / 64 KiB and prove each candidate. This
    // also works before any game Blueprint has loaded. No GObjects/text sweep.
    const auto pe = v.Entry(processEvent);
    if (!pe.begin) return {};
    Targets found{};
    const auto start = v.LowerBound(processEvent) + 1;
    for (std::size_t i = 0; i < 256; ++i) {
        const auto r = v.Function(start + i);
        if (!r.begin) break;
        if (r.begin < pe.end) continue;
        if (r.begin-pe.end>65536) break;
        const auto pair = FromInternal(v, r.begin, ownedLocal,verifier,context);
        if (!pair.internal) continue;
        if (found.internal && (found.internal != pair.internal || found.local != pair.local)) return {};
        found = pair;
    }
    if(found.internal) found.skip=ResolveSkip(v,found.internal);
    return found;
}
} // namespace semod::script_vm
