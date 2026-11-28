#pragma once
#include <Windows.h>
#include <cstdint>
#include <cstring>
namespace semod {
struct RawOwnedString {wchar_t* Data;std::int32_t NumElements,MaxElements;};
static_assert(sizeof(RawOwnedString)==16);
inline bool StringBufferAccess(const void* pointer,std::size_t size,bool writable) noexcept {
    if(!size)return true;
    auto n=reinterpret_cast<std::uintptr_t>(pointer);
    if(n<0x10000 || n>0x7fffffffffff || size>0x7fffffffffff-n)return false;
    const auto end=n+size;
    while(n<end){MEMORY_BASIC_INFORMATION m{};
        if(VirtualQuery(reinterpret_cast<void*>(n),&m,sizeof(m))!=sizeof(m) || m.State!=MEM_COMMIT ||
           (m.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
        const auto access=m.Protect&0xff;
        if(writable ? (m.Type!=MEM_PRIVATE || access!=PAGE_READWRITE) :
            (access!=PAGE_READONLY && access!=PAGE_READWRITE && access!=PAGE_WRITECOPY && access!=PAGE_EXECUTE_READ))return false;
        const auto limit=reinterpret_cast<std::uintptr_t>(m.BaseAddress)+m.RegionSize;
        if(limit<=n)return false;n=limit;
    }return true;
}
template<class Allocate,class Free>
bool CopyEngineString(RawOwnedString* destination,const RawOwnedString* source,Allocate allocate,Free free) {
    if(!source || !destination || source->NumElements<0 || source->MaxElements<source->NumElements || source->MaxElements>0x100000 ||
       destination->NumElements<0 || destination->MaxElements<destination->NumElements || destination->MaxElements>0x100000 ||
       (destination->Data && !destination->MaxElements) ||
       (destination->MaxElements && !destination->Data) ||
       !StringBufferAccess(destination,sizeof(*destination),true) ||
       (destination->Data && !StringBufferAccess(destination->Data,std::size_t(destination->MaxElements)*2,true)))return false;
    if(!StringBufferAccess(source->Data,std::size_t(source->NumElements)*2,false))return false;
    if(destination==source)return true;
    if(destination->Data && source->Data){
        const auto d=reinterpret_cast<std::uintptr_t>(destination->Data);
        const auto s=reinterpret_cast<std::uintptr_t>(source->Data);
        if(d<s+std::size_t(source->NumElements)*2 && s<d+std::size_t(destination->MaxElements)*2)
            return false; // Separate headers may own the same allocation.
    }
    const auto count=source->NumElements;
    const bool terminated=!count || source->Data[count-1]==L'\0';
    const auto required=count+(terminated?0:1);
    if(required>0x100001)return false;
    // Allocate/copy first; allocation failure preserves the original destination.
    wchar_t* replacement=required?static_cast<wchar_t*>(allocate(std::size_t(required)*2)):nullptr;
    if(required && !replacement)return false;
    if(count)std::memcpy(replacement,source->Data,std::size_t(count)*2);
    if(required && !terminated)replacement[required-1]=L'\0';
    auto* old=destination->Data;
    destination->Data=replacement;destination->NumElements=destination->MaxElements=required;
    if(old)free(old);
    return true;
}
}
