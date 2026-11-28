#include "RuntimeResourceCatalog.h"
#include "GeneratedResourceLabels.h"
#include "Protocol.h"
#include "WorldResolver.h"
#include "WeakObjectReference.h"
#include "AssetRegistry_classes.hpp"
#include "CoreUObject_structs.hpp"
#include "Engine_classes.hpp"
#include "Backrooms_classes.hpp"
#include "BP_Item_classes.hpp"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace semod::runtime_catalog {
namespace {
using Clock = std::chrono::steady_clock;
struct Row { std::string path,name,legacy,id; };
struct Candidate { std::string path,parent,nativeParent; };
struct Pending { std::string path; SDK::TSoftClassPtr<SDK::UClass> soft{}; Clock::time_point started; };
struct Job {
    bool started=false,complete=false;
    std::size_t next=0,settled=0;
    int objectCursor=0;
    SDK::UWorld* world=nullptr;
    std::uint64_t epoch=0;
    std::vector<std::string> paths,failures;
    std::vector<Pending> pending;
};
SDK::TArray<SDK::FAssetData> gAssets;
bool gRegistryRead=false,gRegistrySearch=false,gIndexed=false;
int gAssetCursor=0;
std::unordered_set<std::string> gWorldPackages;
std::vector<Candidate> gCandidates;
std::unordered_map<std::string,std::size_t> gCandidateIndex;
std::unordered_map<std::string,Row> gDropped,gHand,gEntities,gMaps,gActors,gMeshes;
std::unordered_map<std::string,bool> gKnownClassActors;
std::unordered_map<std::string,bool> gKnownResourceClasses;
bool gSpawnIndexed=false;
int gSpawnObjectCursor=0;
std::size_t gSpawnCandidateCursor=0;
Job gResources,gReflection,gSpawnUnknown;
std::uint32_t gUuid=0x53450000;
std::uint64_t gRevision=0,gTravelEpoch=1;
bool gReflectionLeaseOpen=false,gReflectionInterrupted=false;
struct ScanReferences {
    SDK::UWorld* world=nullptr;int worldIndex=-1,worldSerial=0;SDK::FName worldName{};
    SDK::UObjectReferencer* holder=nullptr;int holderIndex=-1,holderSerial=0;SDK::FName holderName{};
    std::unordered_set<SDK::UClass*> classes;
} gScanReferences;
std::string gOptionsSnapshot;
std::uint64_t gOptionsRevision=~0ull;

void Put(std::unordered_map<std::string,Row>& rows,Row row) {
    const auto found=rows.find(row.path);
    if(found!=rows.end() && found->second.name==row.name && found->second.legacy==row.legacy && found->second.id==row.id)return;
    const auto path=row.path;rows[path]=std::move(row);++gRevision;
}

bool Starts(const std::string& text,const char* prefix) { return text.rfind(prefix,0)==0; }
std::string Lower(std::string value) { for(auto& c:value)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return value; }
std::string Unwrap(std::string path) {
    const auto quote=path.find('\'');
    if(quote!=std::string::npos){const auto end=path.find_last_of('\'');if(end>quote)path=path.substr(quote+1,end-quote-1);}
    else {const auto space=path.find(' ');if(space!=std::string::npos)path.erase(0,space+1);}
    return path;
}
std::string Leaf(const std::string& path) { const auto p=path.find_last_of("/.");return p==std::string::npos?path:path.substr(p+1); }
std::string Legacy(const char* binding,const std::string& path) {
    // UE object names are case-insensitive; the new SDK reports Item while
    // some authored asset paths use item (notably the vest light Blueprint).
    const auto canonical=Lower(path),leaf=Lower(Leaf(path));
    for(const auto& row:kLegacyLabels)if(row.binding==binding &&
        (Lower(std::string(row.path))==canonical || (row.binding=="maps" && Lower(std::string(row.path))==leaf)))return std::string(row.label);
    return {};
}
std::string EntityName(std::string name) {
    for(const std::string part:{"BP_","_BP","_C"})for(auto p=name.find(part);p!=std::string::npos;p=name.find(part))name.erase(p,part.size());
    return name;
}
bool Live(SDK::UObject* object) {
    if (!object || !SDK::UObject::GObjects || object->Index<0 || object->Index>=SDK::UObject::GObjects->Num())return false;
    auto* array=SDK::UObject::GObjects.GetTypedPtr();
    const int chunk=object->Index/SDK::TUObjectArray::ElementsPerChunk;
    auto** chunks=array->GetDecrytedObjPtr();
    if(chunk>=array->NumChunks || !chunks || !chunks[chunk])return false;
    const auto* item=&chunks[chunk][object->Index%SDK::TUObjectArray::ElementsPerChunk];
    if(item->Object!=object)return false;
    std::uint32_t internal=0;std::memcpy(&internal,reinterpret_cast<const unsigned char*>(item)+8,sizeof(internal));
    return !(internal & ((1u<<26)|(1u<<27)|(1u<<28)|(1u<<29)|(1u<<31)))
        && !(static_cast<std::uint32_t>(object->Flags)&(0x200u|0x400u|0x1000u|0x2000u|0x8000u|0x10000u|0x20000000u));
}
std::string ObjectPath(SDK::UObject* object) {
    if(!Live(object))return {};
    std::string path=object->Name.GetRawString();
    int guard=0;
    for(auto* outer=object->Outer;outer && ++guard<128;outer=outer->Outer)path=outer->Name.GetRawString()+"."+path;
    return path;
}
bool Derived(SDK::UClass* type,SDK::UClass* base) {
    if(!base)return false;
    for(int guard=0;type && guard<256;++guard,type=static_cast<SDK::UClass*>(type->Super))if(type==base)return true;
    return false;
}
// Published catalogs contain strings/JSON, never permanent GC roots. During
// full reflection, a transient UObjectReferencer belongs to the active World.
// Its references keep metadata alive only while that World is reachable. Even
// C++ travel paths that bypass ProcessEvent cannot retain an outgoing package:
// the World -> holder -> classes/CDOs cycle has no independent global root.
SDK::FUObjectItem* ItemAt(int index) {
    if(!SDK::UObject::GObjects || index<0 || index>=SDK::UObject::GObjects->Num())return nullptr;
    auto* array=SDK::UObject::GObjects.GetTypedPtr();
    auto** chunks=array->GetDecrytedObjPtr();const int chunk=index/SDK::TUObjectArray::ElementsPerChunk;
    return chunks && chunk<array->NumChunks && chunks[chunk] ? &chunks[chunk][index%SDK::TUObjectArray::ElementsPerChunk] : nullptr;
}
bool WorldPackagePath(const std::string& path) {
    return gWorldPackages.count(Lower(path.substr(0,path.find_first_of(".:"))))!=0;
}
bool ScanReferencesLive() {
    auto* w=ItemAt(gScanReferences.worldIndex);auto* h=ItemAt(gScanReferences.holderIndex);
    return w && h && w->Object==gScanReferences.world && h->Object==gScanReferences.holder &&
        reflection::ItemSerial(w)==gScanReferences.worldSerial && reflection::ItemSerial(h)==gScanReferences.holderSerial &&
        Live(w->Object) && Live(h->Object) && w->Object->Name==gScanReferences.worldName && h->Object->Name==gScanReferences.holderName &&
        h->Object->Outer==w->Object;
}
void ReleaseScanReferences() noexcept {
    if(ScanReferencesLive()) {
        auto* world=gScanReferences.world;auto* holder=gScanReferences.holder;
        holder->ReferencedObjects.Clear();
        for(int i=world->ExtraReferencedObjects.Num()-1;i>=0;--i)
            if(world->ExtraReferencedObjects[i]==holder){world->ExtraReferencedObjects.Remove(i);break;}
    }
    // A dead World already owns cleanup. Do not touch its saved raw pointers.
    gScanReferences=ScanReferences{};gReflectionLeaseOpen=false;
}
void RetainClass(SDK::UClass* type) {
    if(!gReflectionLeaseOpen || !Live(type) || WorldPackagePath(ClassPath(type)))return;
    if(!gScanReferences.holder) {
        auto* world=world::CurrentGameWorld();if(!world || !Live(world))return;
        const auto epoch=gTravelEpoch;
        auto* holder=static_cast<SDK::UObjectReferencer*>(SDK::UGameplayStatics::SpawnObject(SDK::UObjectReferencer::StaticClass(),world));
        if(epoch!=gTravelEpoch)return;
        if(!Live(holder) || holder->Outer!=world)throw std::runtime_error("reflection_reference_holder_failed");
        world->ExtraReferencedObjects.Add(holder);
        gScanReferences.world=world;gScanReferences.worldIndex=world->Index;
        gScanReferences.worldSerial=reflection::ItemSerial(ItemAt(world->Index));gScanReferences.worldName=world->Name;
        gScanReferences.holder=holder;gScanReferences.holderIndex=holder->Index;
        gScanReferences.holderSerial=reflection::ItemSerial(ItemAt(holder->Index));gScanReferences.holderName=holder->Name;
    }
    if(!ScanReferencesLive())throw std::runtime_error("reflection_world_reference_expired");
    if(gScanReferences.classes.insert(type).second)gScanReferences.holder->ReferencedObjects.Add(type);
}
std::wstring Wide(const std::string& value) {
    if(value.empty())return {};
    const int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0);
    if(count<=0)return {};
    std::wstring result(count,L'\0');MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),count);return result;
}
SDK::FName Name(const char* value) { const auto wide=Wide(value);return SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(wide.c_str())); }
std::string Tag(const SDK::FAssetData& asset,const char* key) {
    SDK::FString result;
    if(!SDK::UAssetRegistryHelpers::GetTagValue(asset,Name(key),&result))return {};
    const std::string value=result.ToString();result.Free();return Unwrap(value);
}
SDK::TSoftClassPtr<SDK::UClass> Soft(const std::string& path) {
    const auto wide=Wide(path);
    const auto softPath=SDK::UKismetSystemLibrary::MakeSoftClassPath(SDK::FString(wide.c_str()));
    SDK::TSoftClassPtr<SDK::UClass> result{};
    result.ObjectID.AssetPathName=softPath.AssetPathName;
    result.ObjectID.SubPathString=softPath.SubPathString;
    return result;
}
SDK::UClass* Resolve(const SDK::TSoftClassPtr<SDK::UClass>& soft) {
    SDK::UClass* result=SDK::UKismetSystemLibrary::Conv_SoftClassReferenceToClass(soft).Get();
    return Live(result) ? result : nullptr;
}
void AddClass(SDK::UClass* type) {
    if(!Live(type))return;
    const std::string name=type->GetName(),path=ClassPath(type);
    if(path.empty() || Starts(name,"SKEL_") || Starts(name,"REINST_") || Starts(name,"TRASHCLASS_"))return;
    const bool actor=Derived(type,SDK::AActor::StaticClass());
    gKnownClassActors[path]=actor;
    gKnownResourceClasses[path]=Derived(type,SDK::ADroppedItem::StaticClass()) || Derived(type,SDK::ABP_Item_C::StaticClass());
    if(actor && Starts(path,"/") && !WorldPackagePath(path))Put(gActors,{path,name,{},{}});
    SDK::UObject* cdo=type->DefaultObject;
    if(Derived(type,SDK::ADroppedItem::StaticClass()) && type!=SDK::ADroppedItem::StaticClass() && Live(cdo) && cdo->IsA(SDK::ADroppedItem::StaticClass())) {
        const auto id=static_cast<SDK::ADroppedItem*>(cdo)->ID.ToString();
        Put(gDropped,{path,id,Legacy("dropped_items",path),id});
    }
    if(Derived(type,SDK::ABP_Item_C::StaticClass()) && type!=SDK::ABP_Item_C::StaticClass() && Live(cdo) && cdo->IsA(SDK::ABP_Item_C::StaticClass())) {
        const auto id=static_cast<SDK::ABP_Item_C*>(cdo)->ID.ToString();
        Put(gHand,{path,id,Legacy("hand_items",path),id});
    }
    if(Starts(path,"/Game/Entity/") && Derived(type,SDK::ACharacter::StaticClass())) {
        Put(gEntities,{path,EntityName(name),Legacy("entity_classes",path),{}});
    }
}
// Follow the registry's ParentClass chain, including Blueprint parents which
// themselves have not been loaded. NativeParentClass alone misses BP_Item children.
bool ResourceCandidate(const Candidate& c) {
    if(Starts(c.path,"/Game/Entity/"))return true;
    const Candidate* current=&c;
    for(int guard=0;guard<256;++guard){
        for(const auto* path:{&current->path,&current->parent,&current->nativeParent})
            if(*path=="/Script/Backrooms.DroppedItem" || *path=="/Game/NewInventorySystem/Items/BP_Item.BP_Item_C")return true;
        for(const auto* path:{&current->path,&current->parent}) {
            const auto known=gKnownResourceClasses.find(*path);
            if(known!=gKnownResourceClasses.end())return known->second;
        }
        const auto native=gKnownClassActors.find(current->nativeParent);
        if(native!=gKnownClassActors.end() && !native->second)return false;
        const auto next=gCandidateIndex.find(current->parent);
        if(next==gCandidateIndex.end()){
            // No ancestry tag: inspect the real class rather than silently omit it.
            return !Starts(current->parent,"/Script/") || current->nativeParent.empty();
        }
        current=&gCandidates[next->second];
    }
    return true;
}
bool IndexRegistry() {
    const auto started=Clock::now();
    if(!gRegistryRead){
        auto ref=SDK::UAssetRegistryHelpers::GetAssetRegistry();
        auto* registry=reinterpret_cast<SDK::IAssetRegistry*>(ref.GetObjectRef());
        if(!registry)return false;
        if(registry->IsLoadingAssets())return false;
        gAssets.Free();
        if(!registry->GetAllAssets(&gAssets,false) || gAssets.Num()==0){
            if(!gRegistrySearch){registry->SearchAllAssets(false);gRegistrySearch=true;}return false;
        }
        gRegistryRead=true;
    }
    int steps=0;
    while(gAssetCursor<gAssets.Num()) {
        const auto& a=gAssets[gAssetCursor++];
        const std::string cls=a.AssetClass.ToString(),package=a.PackageName.GetRawString();
        if(cls=="World") {
            gWorldPackages.insert(Lower(package));
            if(Starts(package,"/Game/Maps/")){const std::string name=a.AssetName.ToString();Put(gMaps,{package,name,Legacy("maps",package),{}});}
        } else if(cls=="StaticMesh") {
            std::string path=a.ObjectPath.GetRawString();
            if(!Starts(path,"/"))path=package+"."+a.AssetName.ToString();
            if(Starts(path,"/"))Put(gMeshes,{path,a.AssetName.ToString(),{},{}});
        } else if(cls.find("Blueprint")!=std::string::npos || cls=="Class") {
            std::string path=Tag(a,"GeneratedClass");
            if(path.empty()) {
                path=a.ObjectPath.GetRawString();
                if(!Starts(path,"/"))path=package+"."+a.AssetName.ToString();
                if(cls.find("GeneratedClass")==std::string::npos && cls!="Class")path+="_C";
            }
            if(Starts(path,"/") && !gCandidateIndex.count(path)) {
                const auto index=gCandidates.size();
                gCandidates.push_back({path,Tag(a,"ParentClass"),Tag(a,"NativeParentClass")});gCandidateIndex[path]=index;
            }
        }
        if((++steps&7)==0 && Clock::now()-started>=std::chrono::microseconds(1000))return false;
    }
    gIndexed=true;return true;
}
// Registry ancestry publishes unloaded Actor classes without loading their
// assets or CDOs. Missing ancestry alone uses the existing asynchronous loader.
int ActorCandidate(const Candidate& candidate) {
    const Candidate* current=&candidate;
    std::unordered_set<std::string> seen;
    for(int guard=0;guard<256 && seen.insert(current->path).second;++guard) {
        for(const auto* path:{&current->path,&current->nativeParent,&current->parent}) {
            if(path->empty())continue;
            const auto known=gKnownClassActors.find(*path);
            if(known!=gKnownClassActors.end())return known->second?1:0;
        }
        const auto parent=gCandidateIndex.find(current->parent);
        if(parent==gCandidateIndex.end())break;
        current=&gCandidates[parent->second];
    }
    return -1;
}
bool IndexSpawnAssets() {
    if(gSpawnIndexed)return true;
    if(!SDK::UObject::GObjects)return false;
    const auto started=Clock::now();int steps=0;
    while(gSpawnObjectCursor<SDK::UObject::GObjects->Num()) {
        auto* object=SDK::UObject::GObjects->GetByIndex(gSpawnObjectCursor++);
        if(Live(object)) {
            if(object->Class && (object->Class->CastFlags & SDK::EClassCastFlags::Class))AddClass(static_cast<SDK::UClass*>(object));
            else if(!(static_cast<std::uint32_t>(object->Flags)&(0x10u|0x20u|0x40u)) && object->IsA(SDK::UStaticMesh::StaticClass())) {
                const auto path=ObjectPath(object);
                if(Starts(path,"/") && !Starts(path,"/Engine/Transient."))Put(gMeshes,{path,object->GetName(),{},{}});
            }
        }
        if((++steps&31)==0 && Clock::now()-started>=std::chrono::microseconds(1000))return false;
    }
    while(gSpawnCandidateCursor<gCandidates.size()) {
        const auto& candidate=gCandidates[gSpawnCandidateCursor++];const int actor=ActorCandidate(candidate);
        const auto name=Leaf(candidate.path);
        if(actor==1 && !WorldPackagePath(candidate.path) && !Starts(name,"SKEL_") && !Starts(name,"REINST_") && !Starts(name,"TRASHCLASS_"))Put(gActors,{candidate.path,name,{},{}});
        else if(actor<0 && !WorldPackagePath(candidate.path) && !ResourceCandidate(candidate))gSpawnUnknown.paths.push_back(candidate.path);
        if((++steps&7)==0 && Clock::now()-started>=std::chrono::microseconds(1000))return false;
    }
    gSpawnUnknown.started=true;gSpawnIndexed=true;return true;
}
void ResetJob(Job& job) {
    for(auto& pending:job.pending)pending.soft.ObjectID.SubPathString.Free();
    job=Job{};
}
void Begin(Job& job,bool all) {
    ResetJob(job);job.started=true;
    for(const auto& candidate:gCandidates)if(!WorldPackagePath(candidate.path) && (all ? Starts(candidate.path,"/Game/") : ResourceCandidate(candidate)))job.paths.push_back(candidate.path);
    std::sort(job.paths.begin(),job.paths.end());
}
void Advance(Job& job,bool all) {
    if(!gIndexed && !IndexRegistry())return;
    if(!job.started)Begin(job,all);
    if(job.complete)return;
    const auto started=Clock::now();
    SDK::UWorld* world=world::CurrentGameWorld();
    if(!world || !Live(world))return;
    if(job.world && (job.world!=world || job.epoch!=gTravelEpoch)){
        // World-owned latent actions may have been cancelled during travel.
        for(const auto& pending:job.pending)job.paths.push_back(pending.path);
        for(auto& pending:job.pending)pending.soft.ObjectID.SubPathString.Free();
        job.pending.clear();
    }
    job.world=world;job.epoch=gTravelEpoch;
    const auto epoch=gTravelEpoch;const bool retain=&job==&gReflection && gReflectionLeaseOpen;
    for(std::size_t i=0;i<job.pending.size();) {
        auto* type=Resolve(job.pending[i].soft);
        if(epoch!=gTravelEpoch)return;
        if(type){if(retain)RetainClass(type);if(epoch!=gTravelEpoch)return;AddClass(type);++job.settled;job.pending[i].soft.ObjectID.SubPathString.Free();job.pending.erase(job.pending.begin()+i);}
        else if(Clock::now()-job.pending[i].started>std::chrono::seconds(30)){
            job.failures.push_back(job.pending[i].path);++job.settled;job.pending[i].soft.ObjectID.SubPathString.Free();job.pending.erase(job.pending.begin()+i);
        }else ++i;
    }
    int attempts=0;
    while(job.next<job.paths.size() && job.pending.size()<4 && attempts++<16 && Clock::now()-started<std::chrono::microseconds(1000)) {
        const std::string path=job.paths[job.next++];
        if(WorldPackagePath(path)){++job.settled;continue;}
        auto soft=Soft(path);auto* loaded=Resolve(soft);
        if(epoch!=gTravelEpoch){soft.ObjectID.SubPathString.Free();--job.next;return;}
        if(loaded){if(retain)RetainClass(loaded);if(epoch!=gTravelEpoch){soft.ObjectID.SubPathString.Free();--job.next;return;}AddClass(loaded);++job.settled;soft.ObjectID.SubPathString.Free();continue;}
        SDK::FLatentActionInfo info{};info.Linkage=-1;info.UUID=static_cast<int>(++gUuid);
        info.CallbackTarget=world->OwningGameInstance?static_cast<SDK::UObject*>(world->OwningGameInstance):world;
        // Empty delegate + INDEX_NONE continuation: complete without invoking
        // any gameplay Blueprint event on the callback target.
        SDK::UKismetSystemLibrary::LoadAssetClass(world,soft,{},info);
        if(epoch!=gTravelEpoch){soft.ObjectID.SubPathString.Free();--job.next;return;}
        job.pending.push_back({path,soft,Clock::now()});
    }
    if(job.next<job.paths.size() || !job.pending.empty())return;
    // Include native classes and classes registered by packages loaded above.
    // Grow the bound while scanning instead of freezing GObjects::Num at start.
    int steps=0;
    while(job.objectCursor<SDK::UObject::GObjects->Num()) {
        auto* object=SDK::UObject::GObjects->GetByIndex(job.objectCursor++);
        if(Live(object) && object->Class && (object->Class->CastFlags & SDK::EClassCastFlags::Class)){
            auto* type=static_cast<SDK::UClass*>(object);if(retain)RetainClass(type);if(epoch!=gTravelEpoch)return;AddClass(type);
        }
        if((++steps&31)==0 && Clock::now()-started>=std::chrono::microseconds(1000))return;
    }
    job.complete=true;
}
std::string Rows(const std::unordered_map<std::string,Row>& input, bool maps=false) {
    std::vector<const Row*> sorted;for(const auto& [path,row]:input)sorted.push_back(&row);
    std::sort(sorted.begin(),sorted.end(),[maps](const Row* a,const Row* b){
        if(maps) {
            const auto atRoot=[](const std::string& path) {
                return Starts(path,"/Game/Maps/") && path.find('/',std::strlen("/Game/Maps/"))==std::string::npos;
            };
            const bool ar=atRoot(a->path),br=atRoot(b->path);
            if(ar!=br)return ar;
        }
        const auto x=Lower(a->name),y=Lower(b->name);return x!=y?x<y:a->path<b->path;
    });
    std::ostringstream out;out<<'[';bool first=true;
    for(const auto* row:sorted){if(!first)out<<',';first=false;
        out<<"{\"value\":\""<<JsonEscape(row->path)<<"\",\"name\":\""<<JsonEscape(row->name)<<"\",\"id\":\""<<JsonEscape(row->id)<<"\",\"legacy_label\":\""<<JsonEscape(row->legacy)
           <<"\",\"label\":\""<<JsonEscape(row->name+(row->legacy.empty()?"":"　｜　"+row->legacy))<<"\"}";
    }out<<']';return out.str();
}
GameTaskResult Status(const Job& job,bool options) {
    const bool complete=job.complete && (!options || (gSpawnIndexed && gSpawnUnknown.complete));
    const auto& active=options&&job.complete?gSpawnUnknown:job;
    std::ostringstream out;out<<"{\"done\":"<<(complete?"true":"false")<<",\"phase\":\""<<(!gIndexed?"registry":options&&!gSpawnIndexed?"asset_inheritance":!active.started||active.next<active.paths.size()||!active.pending.empty()?"assets":"objects")
        <<"\",\"current\":"<<(!gIndexed?gAssetCursor:job.settled+(options?gSpawnUnknown.settled:0))<<",\"total\":"<<(!gIndexed?gAssets.Num():job.paths.size()+(options?gSpawnUnknown.paths.size():0))<<",\"failed_paths\":[";
    bool firstFailure=true;
    for(const auto& path:job.failures){if(!firstFailure)out<<',';firstFailure=false;out<<'"'<<JsonEscape(path)<<'"';}
    if(options)for(const auto& path:gSpawnUnknown.failures){if(!firstFailure)out<<',';firstFailure=false;out<<'"'<<JsonEscape(path)<<'"';}out<<']';
    if(!options)out<<",\"discovering_assets\":true";
    if(options){
        if(gOptionsRevision!=gRevision){gOptionsSnapshot="{\"dropped_items\":"+Rows(gDropped)+",\"hand_items\":"+Rows(gHand)+",\"entity_classes\":"+Rows(gEntities)+",\"actor_classes\":"+Rows(gActors)+",\"static_meshes\":"+Rows(gMeshes)+",\"maps\":"+Rows(gMaps,true)+"}";gOptionsRevision=gRevision;}
        out<<",\"options_by_binding\":"<<gOptionsSnapshot;
    }
    out<<'}';return {true,out.str(),{}};
}
}
std::string ClassPath(SDK::UClass* type) {
    return ObjectPath(type);
}
GameTaskResult Query(const std::string& request) noexcept {
    if(!GameThreadDispatcher::Instance().IsGameThread())return {false,{},"catalog_requires_game_thread"};
    try {
        if(!world::CurrentGameWorld())return Status(gResources,true);
        bool restart=false;TryExtractJsonBool(request,"restart",&restart);
        if(restart){
            ResetJob(gResources);ResetJob(gSpawnUnknown);gSpawnIndexed=false;gSpawnObjectCursor=0;gSpawnCandidateCursor=0;
            gKnownClassActors.clear();gKnownResourceClasses.clear();gDropped.clear();gHand.clear();gEntities.clear();gMaps.clear();gActors.clear();gMeshes.clear();++gRevision;
            gRegistryRead=false;gRegistrySearch=false;gIndexed=false;gAssetCursor=0;gCandidates.clear();gCandidateIndex.clear();
            // Reflection jobs retain their own path queue; a resource refresh
            // must not invalidate an editor scan already in flight.
        }
        if(!gIndexed && !IndexRegistry())return Status(gResources,true);
        if(!IndexSpawnAssets())return Status(gResources,true);
        Advance(gResources,false);
        if(gResources.complete)Advance(gSpawnUnknown,true);
        return Status(gResources,true);
    }catch(...){return {false,{},"runtime_resource_catalog_failed"};}
}
bool PrepareReflection(const std::string& request,GameTaskResult* progress) noexcept {
    if(!progress)return false;
    try {
        if(!GameThreadDispatcher::Instance().IsGameThread()){*progress={false,{},"catalog_requires_game_thread"};return false;}
        bool release=false;TryExtractJsonBool(request,"release_assets",&release);
        if(release){ReleaseScanReferences();*progress={true,"{\"released\":true}",{}};return false;}
        if(!world::CurrentGameWorld()){*progress=Status(gReflection,false);return false;}
        // Restart is explicit and sent only once; cursor=0 is repeated while
        // the asynchronous discovery phase is pending.
        bool restart=false;TryExtractJsonBool(request,"restart_assets",&restart);
        if(restart){
            ReleaseScanReferences();gReflectionInterrupted=false;
            ResetJob(gReflection);
            // Candidate metadata will be rebuilt; keep the published rows but
            // restart its bounded inheritance pass on the next resource query.
            ResetJob(gSpawnUnknown);gSpawnIndexed=false;gSpawnObjectCursor=0;gSpawnCandidateCursor=0;
            gRegistryRead=false;gRegistrySearch=false;gIndexed=false;gAssetCursor=0;gCandidates.clear();gCandidateIndex.clear();
        }
        if(gReflectionInterrupted){*progress={false,{},"reflection_interrupted_by_map_travel_restart_required"};return false;}
        if(!gReflection.started)gReflectionLeaseOpen=true;
        Advance(gReflection,true);
        if(!gReflection.complete){*progress=Status(gReflection,false);return false;}
        if(!gReflection.failures.empty()){
            // A scan with missing packages must never be labelled complete.
            *progress={false,{},"reflection_classes_failed_to_load:"+std::to_string(gReflection.failures.size())+":"+gReflection.failures.front()};
            return false;
        }
        return true;
    }catch(...){*progress={false,{},"reflection_asset_discovery_failed"};return false;}
}
bool IsWorldPackageClassPath(const std::string& path) { return WorldPackagePath(path); }
void OnTravelBoundary() noexcept {
    ++gTravelEpoch;
    if(gReflectionLeaseOpen)gReflectionInterrupted=true;
    ReleaseScanReferences();
    // Do not mutate an active loader's vectors from a nested travel event.
    // Advance detects this epoch and requeues old world-owned latent loads.
}
std::string HandPathForDropped(const std::string& path) {
    auto found=gDropped.find(path);if(found==gDropped.end())return {};
    // Prefer an existing authored pairing if several hand classes share an ID.
    std::string legacy=found->second.legacy,best;
    for(const auto& [handPath,row]:gHand)if(row.id==found->second.id){if(!legacy.empty() && row.legacy==legacy)return handPath;if(best.empty()||handPath<best)best=handPath;}
    return best;
}
}
