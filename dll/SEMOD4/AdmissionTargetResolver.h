#pragma once
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <set>
#include <span>
#include <string_view>

namespace semod::admission {
struct Targets {std::uint32_t preLogin=0,login=0;explicit operator bool()const{return preLogin&&login;}};
// Resolve source-identified routines in the PE, not a guessed SDK offset.
// MSVC splits PreLogin into CHAININFO unwind ranges: walk to the primary entry
// rather than detouring into its middle. Also verify the adjacent virtual pair.
inline Targets ResolveTargets(std::span<const std::uint8_t> image,std::uintptr_t pointerBase) {
    const auto fits=[&](std::size_t at,std::size_t size){return at<=image.size()&&size<=image.size()-at;};
    if(!fits(0,sizeof(IMAGE_DOS_HEADER)))return {};
    IMAGE_DOS_HEADER dos{};std::memcpy(&dos,image.data(),sizeof(dos));
    if(dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<0||!fits(dos.e_lfanew,sizeof(IMAGE_NT_HEADERS64)))return {};
    IMAGE_NT_HEADERS64 nt{};std::memcpy(&nt,image.data()+dos.e_lfanew,sizeof(nt));
    if(nt.Signature!=IMAGE_NT_SIGNATURE||nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC)return {};
    std::size_t text=0,textSize=0,rdata=0,rdataSize=0;
    const auto sectionAt=std::size_t(dos.e_lfanew)+24+nt.FileHeader.SizeOfOptionalHeader;
    if(!fits(sectionAt,nt.FileHeader.NumberOfSections*sizeof(IMAGE_SECTION_HEADER)))return {};
    for(unsigned i=0;i<nt.FileHeader.NumberOfSections;++i){
        IMAGE_SECTION_HEADER s{};std::memcpy(&s,image.data()+sectionAt+i*sizeof(s),sizeof(s));
        const auto size=std::max(s.Misc.VirtualSize,s.SizeOfRawData);
        if(!fits(s.VirtualAddress,size))return {};
        if(!std::memcmp(s.Name,".text\0",6)){text=s.VirtualAddress;textSize=size;}
        if(!std::memcmp(s.Name,".rdata\0",7)){rdata=s.VirtualAddress;rdataSize=size;}
    }
    const auto directory=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if(!textSize||!rdataSize||!directory.Size||!fits(directory.VirtualAddress,directory.Size))return {};
    const auto primary=[&](std::uint32_t rva)->std::uint32_t {
        RUNTIME_FUNCTION f{};bool found=false;
        for(std::size_t i=0;i+sizeof(f)<=directory.Size;i+=sizeof(f)){
            std::memcpy(&f,image.data()+directory.VirtualAddress+i,sizeof(f));
            if(f.BeginAddress<=rva&&rva<f.EndAddress){found=true;break;}
        }
        if(!found)return 0;
        for(int depth=0;depth<16;++depth){
            if(!fits(f.UnwindData,4)||f.BeginAddress<text||f.BeginAddress>=text+textSize)return 0;
            const auto* u=image.data()+f.UnwindData;
            if(!(u[0]>>3&UNW_FLAG_CHAININFO))return f.BeginAddress;
            const auto chain=f.UnwindData+4+((unsigned(u[2])+1)&~1u)*2;
            if(!fits(chain,sizeof(f)))return 0;
            std::memcpy(&f,image.data()+chain,sizeof(f));
        }
        return 0;
    };
    const auto candidates=[&](std::wstring_view needle){
        std::set<std::uint32_t> strings,functions;
        for(std::size_t i=rdata;i+needle.size()*2+2<=rdata+rdataSize;i+=2)
            if(!std::memcmp(image.data()+i,needle.data(),needle.size()*2)&&image[i+needle.size()*2]==0&&image[i+needle.size()*2+1]==0)strings.insert(static_cast<std::uint32_t>(i));
        for(std::size_t i=text;i+7<=text+textSize;++i){
            const auto* p=image.data()+i;
            if((p[0]!=0x48&&p[0]!=0x4c)||p[1]!=0x8d||(p[2]&0xc7)!=5)continue;
            std::int32_t displacement=0;std::memcpy(&displacement,p+3,4);
            const auto dest=std::int64_t(i)+7+displacement;
            if(dest>=0&&dest<=UINT32_MAX&&strings.contains(static_cast<std::uint32_t>(dest)))if(auto f=primary(static_cast<std::uint32_t>(i)))functions.insert(f);
        }
        return functions;
    };
    const auto pre=candidates(L"incompatible_unique_net_id");
    const auto login=candidates(L"Failed to spawn player controller, GameSession is null");
    if(pre.size()!=1||login.size()!=1||*pre.begin()==*login.begin())return {};
    const Targets result{*pre.begin(),*login.begin()};
    for(std::size_t i=rdata;i+16<=rdata+rdataSize;i+=8){
        std::uintptr_t a=0,b=0;std::memcpy(&a,image.data()+i,8);std::memcpy(&b,image.data()+i+8,8);
        if(a==pointerBase+result.preLogin&&b==pointerBase+result.login)return result;
    }
    return {};
}
} // namespace semod::admission
