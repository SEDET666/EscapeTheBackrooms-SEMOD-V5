#pragma once
#include "ScriptVmTargetResolver.h"
#include <windows.h>

namespace semod::script_vm {
// Registration-only proof for another mod's inline detour. MinHook retains
// that branch in OUR trampoline; we never unhook, follow or call it ourselves.
struct EntryChainProof {
    const wchar_t* executable = nullptr;
    const void* forbidden[2]{};
    const char* reason = "no_existing_detour";
    std::uint32_t validated = 0;
};
inline bool ReadFileAt(HANDLE file, std::uint64_t offset, void* output, DWORD bytes) noexcept {
    LARGE_INTEGER at{}; at.QuadPart=static_cast<LONGLONG>(offset); DWORD read=0;
    return SetFilePointerEx(file,at,nullptr,FILE_BEGIN) && ReadFile(file,output,bytes,&read,nullptr) && read==bytes;
}
inline bool ReadableAddress(std::uintptr_t address, std::size_t bytes) noexcept {
    MEMORY_BASIC_INFORMATION page{};
    if (!address || !VirtualQuery(reinterpret_cast<void*>(address),&page,sizeof(page)) ||
        page.State!=MEM_COMMIT || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS))) return false;
    const auto p=page.Protect&0xff;
    const auto start=reinterpret_cast<std::uintptr_t>(page.BaseAddress);
    return (p==PAGE_READONLY || p==PAGE_READWRITE || p==PAGE_WRITECOPY || p==PAGE_EXECUTE_READ ||
        p==PAGE_EXECUTE_READWRITE || p==PAGE_EXECUTE_WRITECOPY) && address>=start &&
        address-start<=page.RegionSize && bytes<=page.RegionSize-(address-start);
}
inline bool ExecutableAddress(std::uintptr_t address) noexcept {
    MEMORY_BASIC_INFORMATION page{};
    if (!address || !VirtualQuery(reinterpret_cast<void*>(address),&page,sizeof(page)) ||
        page.State!=MEM_COMMIT || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS))) return false;
    const auto p=page.Protect&0xff;
    return p==PAGE_EXECUTE || p==PAGE_EXECUTE_READ || p==PAGE_EXECUTE_READWRITE || p==PAGE_EXECUTE_WRITECOPY;
}
inline std::uintptr_t RedirectDestination(const Image& v, std::uint32_t rva) noexcept {
    if (!v.InText(rva,16)) return 0;
    const auto* p=v.bytes+rva; const auto entry=reinterpret_cast<std::uintptr_t>(p);
    if (p[0]==0xe9) return entry+5+v.Read<std::int32_t>(rva+1);
    if (p[0]==0xff && p[1]==0x25) {
        const auto slot=entry+6+v.Read<std::int32_t>(rva+2);
        if (!ReadableAddress(slot,sizeof(std::uintptr_t))) return 0;
        std::uintptr_t target=0; std::memcpy(&target,reinterpret_cast<void*>(slot),sizeof(target)); return target;
    }
    if ((p[0]==0x48 && p[1]==0xb8 && p[10]==0xff && p[11]==0xe0) ||
        (p[0]==0x49 && p[1]==0xbb && p[10]==0x41 && p[11]==0xff && p[12]==0xe3))
        return v.Read<std::uintptr_t>(rva+2);
    return 0; // short branches/breakpoints/unknown patches are never adopted
}
inline bool DiskBodyMatches(HANDLE file,const Image& v,FunctionRange r) noexcept {
    IMAGE_DOS_HEADER dos{}; IMAGE_NT_HEADERS64 nt{};
    if (!ReadFileAt(file,0,&dos,sizeof(dos)) || dos.e_magic!=IMAGE_DOS_SIGNATURE || dos.e_lfanew<64 ||
        !ReadFileAt(file,static_cast<std::uint32_t>(dos.e_lfanew),&nt,sizeof(nt))) return false;
    const auto loadedNt=v.Read<std::uint32_t>(0x3c);
    if (nt.Signature!=IMAGE_NT_SIGNATURE || nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage!=v.size ||
        nt.FileHeader.TimeDateStamp!=v.Read<std::uint32_t>(loadedNt+8) ||
        nt.FileHeader.NumberOfSections==0 || nt.FileHeader.NumberOfSections>96 ||
        nt.FileHeader.SizeOfOptionalHeader!=sizeof(IMAGE_OPTIONAL_HEADER64)) return false;
    const auto sectionAt=static_cast<std::uint64_t>(dos.e_lfanew)+24+nt.FileHeader.SizeOfOptionalHeader;
    for (unsigned i=0;i<nt.FileHeader.NumberOfSections;++i) {
        IMAGE_SECTION_HEADER section{};
        if (!ReadFileAt(file,sectionAt+i*sizeof(section),&section,sizeof(section))) return false;
        if (r.begin<section.VirtualAddress || r.begin-section.VirtualAddress>=section.SizeOfRawData) continue;
        const auto count=r.end-r.begin;
        const auto offset=r.begin-section.VirtualAddress;
        if (count<64 || count>4096 || count>section.SizeOfRawData-offset ||
            !(section.Characteristics&IMAGE_SCN_MEM_EXECUTE)) return false;
        unsigned char original[4096]{};
        if (!ReadFileAt(file,static_cast<std::uint64_t>(section.PointerToRawData)+offset,original,count)) return false;
        // An original entry beginning with a branch is not this attestation
        // model. Require a real prologue plus an exact unmodified body after
        // the maximum supported 14-byte patch + two alignment bytes.
        const auto first=original[0];
        if (first==0xe9 || first==0xeb || first==0xcc || first==0xff ||
            (first==0x48 && original[1]==0xb8) || (first==0x49 && original[1]==0xbb)) return false;
        return std::memcmp(original+16,v.bytes+r.begin+16,count-16)==0;
    }
    return false;
}
inline bool VerifyExistingEntry(const Image& v,std::uint32_t rva,void* context) noexcept {
    auto* proof=static_cast<EntryChainProof*>(context);
    if (!proof) return false;
    proof->reason="existing_detour_destination_invalid";
    const auto r=v.Entry(rva);
    const auto destination=RedirectDestination(v,rva);
    const auto base=reinterpret_cast<std::uintptr_t>(v.bytes);
    if (!r.begin || !destination || !ExecutableAddress(destination) ||
        (destination>=base+r.begin && destination<base+r.end) ||
        reinterpret_cast<const void*>(destination)==proof->forbidden[0] ||
        reinterpret_cast<const void*>(destination)==proof->forbidden[1]) return false;
    proof->reason="existing_detour_original_file_unavailable";
    if (!proof->executable) return false;
    const HANDLE file=CreateFileW(proof->executable,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    bool valid=false;
    // Even a concurrent third-party unpatch must not leak an executable-file
    // handle or escape registration's SEH boundary.
    __try { valid=DiskBodyMatches(file,v,r); }
    __finally { CloseHandle(file); }
    proof->reason=valid ? "existing_detour_verified" : "existing_detour_original_body_mismatch";
    if (valid) ++proof->validated;
    return valid;
}
} // namespace semod::script_vm
