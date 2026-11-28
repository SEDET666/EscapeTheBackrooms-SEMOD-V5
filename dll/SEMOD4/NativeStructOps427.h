#pragma once
#include <Windows.h>
#include <array>
#include <cstdint>

namespace semod::reflection {
// UE4.27.2 Class.h UScriptStruct::ICppStructOps, MSVC x64 ABI.
// No addresses or vtable selectors come from a script. The caller supplies only
// the ops pointer in a validated, whitelisted UScriptStruct's private tail.
struct NativeStructOps427 final {
    void* instance=nullptr;std::array<void*,23> methods{};int size=0,alignment=0;
    static bool Read(const void* from,void* to,std::size_t bytes) noexcept {
        SIZE_T copied=0;return from && ReadProcessMemory(GetCurrentProcess(),from,to,bytes,&copied) && copied==bytes;
    }
    static bool EngineCode(void* address) noexcept {
        MEMORY_BASIC_INFORMATION page{};
        if(!address || !VirtualQuery(address,&page,sizeof(page)) || page.State!=MEM_COMMIT ||
           page.Type!=MEM_IMAGE || page.AllocationBase!=GetModuleHandleW(nullptr) ||
           (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
        const auto protect=page.Protect&0xff;
        return protect==PAGE_EXECUTE || protect==PAGE_EXECUTE_READ ||
               protect==PAGE_EXECUTE_READWRITE || protect==PAGE_EXECUTE_WRITECOPY;
    }
    static bool Resolve(void* pointer,int expectedSize,NativeStructOps427* out,bool requireCopy=true) noexcept {
        struct Header {void** table;int size,alignment;} header{};
        NativeStructOps427 value;
        if(!out || !Read(pointer,&header,sizeof(header)) || header.size!=expectedSize ||
           header.size<=0 || header.size>4096 || header.alignment<1 || header.alignment>16 ||
           (header.alignment&(header.alignment-1)) ||
           !Read(header.table,value.methods.data(),sizeof(value.methods)))return false;
        for(const auto index:{2u,3u,5u,6u,21u,22u})if(!EngineCode(value.methods[index]))return false;
        value.instance=pointer;value.size=header.size;value.alignment=header.alignment;
        if(requireCopy && !reinterpret_cast<bool(*)(void*)>(value.methods[21])(pointer))return false;
        *out=value;return true;
    }
    void Construct(void* destination) const {
        reinterpret_cast<void(*)(void*,void*)>(methods[3])(instance,destination);
    }
    bool Copy(void* destination,const void* source) const {
        return reinterpret_cast<bool(*)(void*,void*,const void*,int)>(methods[22])(instance,destination,source,1);
    }
    void Destroy(void* destination) const {
        if(reinterpret_cast<bool(*)(void*)>(methods[5])(instance))
            reinterpret_cast<void(*)(void*,void*)>(methods[6])(instance,destination);
    }
};
}
