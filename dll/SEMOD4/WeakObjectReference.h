#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace semod::reflection {
struct WeakReference { std::int32_t index=-1, serial=0; };
static_assert(sizeof(WeakReference)==8);

template<class Item> bool ItemAlive(const Item* item) noexcept {
    static_assert(sizeof(Item)==0x18 && offsetof(Item,Object)==0);
    std::uint32_t flags=0;
    if (!item || !item->Object) return false;
    std::memcpy(&flags,reinterpret_cast<const std::uint8_t*>(item)+8,sizeof(flags));
    return !(flags & ((1u<<28)|(1u<<29))); // UE4.27 Unreachable/PendingKill
}

// UE 4.27.2 FUObjectItem: UObject* (0), Flags (8), ClusterRootIndex (12),
// SerialNumber (16). Dumper-8 preserves the final 16 bytes as Pad_8.
// Never use SDK FWeakObjectPtr::Get(): its generated body ignores the serial.
template<class Item> std::int32_t ItemSerial(const Item* item) noexcept {
    static_assert(sizeof(Item)==0x18 && offsetof(Item,Object)==0);
    std::int32_t serial=0;
    if(item)std::memcpy(&serial,reinterpret_cast<const std::uint8_t*>(item)+0x10,sizeof(serial));
    return serial;
}
template<class ItemAt> auto ResolveWeakReference(WeakReference weak,std::int32_t count,ItemAt itemAt,bool includeGarbage=false) noexcept -> decltype(itemAt(0)->Object) {
    if(weak.serial<=0 || weak.index<0 || weak.index>=count)return nullptr;
    auto* item=itemAt(weak.index);
    return item && (includeGarbage || ItemAlive(item)) && ItemSerial(item)==weak.serial ? item->Object : nullptr;
}
template<class Object,class ItemAt> bool MakeWeakReference(Object* object,std::int32_t index,std::int32_t count,ItemAt itemAt,WeakReference* result) noexcept {
    if(!result)return false;
    if(!object){*result={-1,0};return true;}
    if(index<0 || index>=count)return false;
    auto* item=itemAt(index);
    if(!ItemAlive(item) || item->Object!=object)return false;
    const auto serial=ItemSerial(item);
    // Allocation of a new UE weak serial belongs to the engine. Do not invent
    // one or mutate FUObjectItem; reject an uninitialized identity instead.
    if(serial<=0)return false;
    *result={index,serial};return true;
}
}
