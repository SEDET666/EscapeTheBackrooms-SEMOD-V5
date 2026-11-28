#pragma once
#include <Windows.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Verified against the current game's x64 FMemory thunks. Both functions use
// GMalloc at RVA 0x050E6F18, initialize it via 0x013BA7A0, then dispatch to
// FMalloc::Free (+0x30) / Realloc (+0x20). A .text address alone is NOT proof.
namespace UC::EngineMemory {
inline constexpr std::uint32_t FreeRva = 0x013BA690;
inline constexpr std::uint32_t ReallocRva = 0x013C8B80;
inline constexpr std::array<unsigned char,52> FreeCode = {
 0x48,0x85,0xc9,0x74,0x2e,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x48,0x8b,0x0d,0x74,0xc8,0xd2,0x03,0x48,0x85,0xc9,0x75,0x0c,0xe8,0xf2,0x00,0x00,0x00,0x48,0x8b,0x0d,0x63,0xc8,0xd2,0x03,0x48,0x8b,0x01,0x48,0x8b,0xd3,0xff,0x50,0x30,0x48,0x83,0xc4,0x20,0x5b,0xc3
};
inline constexpr std::array<unsigned char,79> ReallocCode = {
 0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xf1,0x41,0x8b,0xd8,0x48,0x8b,0x0d,0x7c,0xe3,0xd1,0x03,0x48,0x8b,0xfa,0x48,0x85,0xc9,0x75,0x0c,0xe8,0xf7,0x1b,0xff,0xff,0x48,0x8b,0x0d,0x68,0xe3,0xd1,0x03,0x48,0x8b,0x01,0x44,0x8b,0xcb,0x4c,0x8b,0xc7,0x48,0x8b,0xd6,0x48,0x8b,0x5c,0x24,0x30,0x48,0x8b,0x74,0x24,0x38,0x48,0x83,0xc4,0x20,0x5f,0x48,0xff,0x60,0x20
};
inline bool Matches(const void* freeCode, std::size_t freeSize,
                    const void* reallocCode, std::size_t reallocSize) noexcept {
    return freeCode && reallocCode && freeSize == FreeCode.size() &&
        reallocSize == ReallocCode.size() &&
        std::memcmp(freeCode,FreeCode.data(),FreeCode.size())==0 &&
        std::memcmp(reallocCode,ReallocCode.data(),ReallocCode.size())==0;
}
inline bool ReadCode(HMODULE image,std::uint32_t rva,void* output,std::size_t bytes) noexcept {
    if(!image)return false;
    const auto* address=reinterpret_cast<const unsigned char*>(image)+rva;
    MEMORY_BASIC_INFORMATION page{};
    if(VirtualQuery(address,&page,sizeof(page))!=sizeof(page) || page.State!=MEM_COMMIT ||
       page.Type!=MEM_IMAGE || page.AllocationBase!=image || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
    const auto access=page.Protect&0xff;
    if(access!=PAGE_EXECUTE && access!=PAGE_EXECUTE_READ &&
       access!=PAGE_EXECUTE_READWRITE && access!=PAGE_EXECUTE_WRITECOPY)return false;
    SIZE_T copied=0;
    return ReadProcessMemory(GetCurrentProcess(),address,output,bytes,&copied) && copied==bytes;
}
inline bool ValidateLoadedImage() noexcept {
    const auto image=GetModuleHandleW(nullptr);
    std::array<unsigned char,FreeCode.size()> freeCode{};
    std::array<unsigned char,ReallocCode.size()> reallocCode{};
    return ReadCode(image,FreeRva,freeCode.data(),freeCode.size()) &&
        ReadCode(image,ReallocRva,reallocCode.data(),reallocCode.size()) &&
        Matches(freeCode.data(),freeCode.size(),reallocCode.data(),reallocCode.size());
}
}
