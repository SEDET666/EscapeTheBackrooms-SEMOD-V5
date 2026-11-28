#pragma once
#include <cstdint>

namespace semod {
// This cache stores names, not live UFunction handles. UE may reuse both the
// address and object index after travel. Compare the name and its declaring
// class/package as well before borrowing any cached strings. No string work or
// UObject scan occurs on a cache hit.
struct FunctionNameIdentity {
    std::int32_t index=-1,name=-1,ownerName=-1,packageName=-1;
    std::uint32_t number=0,ownerNumber=0,packageNumber=0;
    const void* owner=nullptr;
    const void* package=nullptr;
    bool operator==(const FunctionNameIdentity&) const = default;
};
template<class Function> FunctionNameIdentity ReadFunctionNameIdentity(const Function* function) noexcept {
    FunctionNameIdentity result;
    if(!function)return result;
    result.index=function->Index;result.name=function->Name.ComparisonIndex;result.number=function->Name.Number;
    if(auto* owner=function->Outer){
        result.owner=owner;result.ownerName=owner->Name.ComparisonIndex;result.ownerNumber=owner->Name.Number;
        if(auto* package=owner->Outer){
            result.package=package;result.packageName=package->Name.ComparisonIndex;result.packageNumber=package->Name.Number;
        }
    }
    return result;
}
}
