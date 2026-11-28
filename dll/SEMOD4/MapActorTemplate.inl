// Included in NativeRuntime private namespace. UE 4.27 shipping GetArchetype
// was identified from the installed binary's cached annotation, UObject index,
// outer/class/name/flags path and GUObjectArray lookup; never guess an address.
// Exact machine-code fingerprint fails closed on a different engine build.
struct ActorTemplateBinding {reflection::WeakReference actor,source,world;std::uint64_t generation=0;};
using ActorTemplateTable=std::unordered_map<std::uintptr_t,ActorTemplateBinding>;
std::atomic<std::shared_ptr<const ActorTemplateTable>> gActorTemplates{std::make_shared<const ActorTemplateTable>()};
std::atomic<bool> gActorTemplatesActive{false};
using GetArchetypeFn=SDK::UObject*(__fastcall*)(const SDK::UObject*);
GetArchetypeFn gOriginalGetArchetype=nullptr;
DWORD gActorTemplateThread=0;
SDK::FUObjectItem* ActorTemplateItem(int index){
    auto* objects=SDK::UObject::GObjects.GetTypedPtr();if(!objects||index<0||index>=objects->Num())return nullptr;
    auto** chunks=objects->GetDecrytedObjPtr();const auto chunk=index/SDK::TUObjectArray::ElementsPerChunk;
    return chunks&&chunk<objects->NumChunks&&chunks[chunk]?&chunks[chunk][index%SDK::TUObjectArray::ElementsPerChunk]:nullptr;
}
SDK::UObject* ActorTemplateResolve(reflection::WeakReference id){
    auto* item=ActorTemplateItem(id.index);auto* object=item&&reflection::ItemSerial(item)==id.serial&&id.serial>0?item->Object:nullptr;
    std::uint32_t internalFlags=0;if(item)std::memcpy(&internalFlags,reinterpret_cast<const std::uint8_t*>(item)+8,sizeof(internalFlags));
    // UE4.27 Unreachable/PendingKill can precede UObject BeginDestroy.
    return object&&object->Index==id.index&&!(internalFlags&((1u<<28)|(1u<<29)))&&!(object->Flags&SDK::EObjectFlags::BeginDestroyed)&&!(object->Flags&SDK::EObjectFlags::FinishDestroyed)?object:nullptr;
}
reflection::WeakReference ActorTemplateWeak(SDK::UObject* object){
    if(!object)return {};auto* item=ActorTemplateItem(object->Index);int serial=reflection::ItemSerial(item);
    if(!serial){auto soft=SDK::UKismetSystemLibrary::Conv_ObjectToSoftObjectReference(object);serial=soft.WeakPtr.ObjectSerialNumber;soft.ObjectID.SubPathString.Free();}
    return {object->Index,serial};
}
SDK::UObject* __fastcall HookMapActorGetArchetype(const SDK::UObject* object){
    if(gActorTemplatesActive.load(std::memory_order_relaxed)&&GetCurrentThreadId()==gActorTemplateThread){
        const auto table=gActorTemplates.load(std::memory_order_acquire);const auto it=table->find(reinterpret_cast<std::uintptr_t>(object));
        if(it!=table->end()){
            const auto& b=it->second;auto* source=ActorTemplateResolve(b.source);
            if(b.generation==gState.worldLifecycleRevision&&ActorTemplateResolve(b.world)==gState.lastWorld&&ActorTemplateResolve(b.actor)==object&&source&&source->Class==object->Class)return source;
        }
    }
    return gOriginalGetArchetype(object);
}
void EnsureActorTemplateHook(){
    static std::once_flag once;static std::string error;
    std::call_once(once,[]{
        const auto* base=reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
        const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt=dos&&dos->e_magic==IMAGE_DOS_SIGNATURE?reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew):nullptr;
        static constexpr std::uint8_t fingerprint[]={0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83,0xec,0x30,0x48,0x63,0x59,0x0c,0x48,0x8b,0xf9,0x48,0x8d,0x0d,0xe0,0x5e,0x77,0x03,0xff,0x15,0x9a,0x65,0x5b,0x02,0x3b,0x1d,0xcc,0x5e,0x77,0x03,0x48,0x8d,0x0d,0xcd,0x5e,0x77,0x03,0x7d,0x75,0x48,0x8b,0xc3,0x48,0x8b,0x1d,0xb1,0x5e,0x77,0x03,0x8b,0x1c,0x83,0xff,0x15,0x80,0x65,0x5b,0x02,0x83,0xfb,0xff,0x74,0x63,0x3b,0x1d,0x79,0xc5,0xa9,0x03,0x7d,0x45,0x8b,0xc3,0x99,0x0f,0xb7,0xd2,0x03,0xc2,0xc1,0xf8,0x10,0x48,0x63,0xc8,0x81,0xe3,0xff,0xff,0x00,0x80,0x7d,0x0a,0xff,0xcb,0x81,0xcb,0x00,0x00,0xff,0xff,0xff,0xc3,0x48,0x63,0xc3,0x48,0x8d,0x14,0x40,0x48,0x8b,0x05,0x35,0xc5,0xa9,0x03,0x48,0x8b,0x0c,0xc8,0x48,0x8d,0x04,0xd1,0x48,0x8b,0x04,0xd1,0x48,0x8b,0x5c,0x24,0x48,0x48,0x83,0xc4,0x30,0x5f,0xc3,0x33,0xc0,0x48,0x8b,0x00,0x48,0x8b,0x5c,0x24,0x48,0x48,0x83,0xc4,0x30,0x5f,0xc3,0xff,0x15,0x18,0x65,0x5b,0x02,0x44,0x8b,0x4f,0x08,0x4c,0x8b,0x47,0x18,0x48,0x8b,0x57,0x20,0x48,0x8b,0x4f,0x10,0xc6,0x44,0x24,0x20,0x00,0xe8,0x6e,0x00,0x00,0x00,0x48,0x8b,0xd8,0x48,0x85,0xc0,0x74,0x30,0x48,0x8b,0x47,0x20,0x48,0x85,0xc0,0x74,0x09,0xf7,0x40,0x08,0x00,0x04,0x00,0x00,0x75,0x1b,0x8b,0x43,0x0c,0x4c,0x8d,0x44,0x24,0x40,0x48,0x8b,0xd7,0x89,0x44,0x24,0x40,0x48,0x8d,0x0d,0xee,0x5d,0x77,0x03,0xe8,0x59,0x69,0xff,0xff,0x48,0x8b,0xc3,0x48,0x8b,0x5c,0x24,0x48,0x48,0x83,0xc4,0x30,0x5f,0xc3};
        constexpr std::size_t rva=0x16b9280;
        if(!nt||nt->Signature!=IMAGE_NT_SIGNATURE||nt->OptionalHeader.SizeOfImage<rva+sizeof(fingerprint)||std::memcmp(base+rva,fingerprint,sizeof(fingerprint))!=0){error="actor_template_engine_fingerprint_mismatch";return;}
        auto* target=const_cast<std::uint8_t*>(base+rva);const auto init=MH_Initialize();
        if(init!=MH_OK&&init!=MH_ERROR_ALREADY_INITIALIZED){error="actor_template_hook_init_failed";return;}
        if(MH_CreateHook(target,reinterpret_cast<void*>(&HookMapActorGetArchetype),reinterpret_cast<void**>(&gOriginalGetArchetype))!=MH_OK){error="actor_template_hook_create_failed";return;}
        gActorTemplateThread=GetCurrentThreadId();
        if(MH_EnableHook(target)!=MH_OK){MH_RemoveHook(target);gOriginalGetArchetype=nullptr;error="actor_template_hook_enable_failed";return;}
        LogInfo("AMSE GetArchetype template hook enabled (exact UE4.27 binary fingerprint verified).");
    });
    if(!error.empty())throw std::runtime_error(error);
}
SDK::AActor* ResolveActorTemplate(SDK::UWorld* world,SDK::UClass* type,const std::string& path){
    if(path.empty())return nullptr;
    auto* object=AMSEFindLoadedObject(path);
    SDK::AActor* source=object&&object->IsA(SDK::AActor::StaticClass())?static_cast<SDK::AActor*>(object):nullptr;
    if(source&&!native::IsLiveActor(source,world))source=nullptr;
    if(!source||source->Class!=type)throw std::runtime_error("actor_template_source_missing_or_class_mismatch");
    // The stock client must resolve this exact placed actor from its cooked
    // map. A transient server-only clone is never a valid network template.
    if(!source->bNetStartup||!(source->Flags&SDK::EObjectFlags::WasLoaded)||!source->bNetLoadOnClient)throw std::runtime_error("actor_template_source_not_client_resolvable");
    EnsureActorTemplateHook();return source;
}
void BindActorTemplate(SDK::UWorld* world,SDK::AActor* actor,SDK::AActor* source){
    if(!source)return;EnsureActorTemplateHook();
    auto next=std::make_shared<ActorTemplateTable>(*gActorTemplates.load(std::memory_order_acquire));
    for(auto it=next->begin();it!=next->end();)if(it->second.generation!=gState.worldLifecycleRevision||!ActorTemplateResolve(it->second.actor)||!ActorTemplateResolve(it->second.source))it=next->erase(it);else ++it;
    if(next->size()>=8192)throw std::runtime_error("actor_template_binding_limit");
    const auto actorId=ActorTemplateWeak(actor),sourceId=ActorTemplateWeak(source),worldId=ActorTemplateWeak(world);
    if(ActorTemplateResolve(actorId)!=actor||ActorTemplateResolve(sourceId)!=source||ActorTemplateResolve(worldId)!=world)throw std::runtime_error("actor_template_weak_identity_unavailable");
    (*next)[reinterpret_cast<std::uintptr_t>(actor)]={actorId,sourceId,worldId,gState.worldLifecycleRevision};
    gActorTemplates.store(std::shared_ptr<const ActorTemplateTable>(std::move(next)),std::memory_order_release);gActorTemplatesActive.store(true,std::memory_order_release);
}

void ClearActorTemplates(){
    gActorTemplatesActive.store(false,std::memory_order_release);
    gActorTemplates.store(std::make_shared<const ActorTemplateTable>(),std::memory_order_release);
}
bool HasActorTemplate(SDK::AActor* actor){
    const auto table=gActorTemplates.load(std::memory_order_acquire);
    const auto it=table->find(reinterpret_cast<std::uintptr_t>(actor));
    return it!=table->end()&&it->second.generation==gState.worldLifecycleRevision&&ActorTemplateResolve(it->second.actor)==actor;
}
void RequireActorTemplateDeletable(SDK::AActor* source){
    const auto table=gActorTemplates.load(std::memory_order_acquire);
    for(const auto& entry:*table)if(entry.second.generation==gState.worldLifecycleRevision&&
        ActorTemplateResolve(entry.second.source)==source&&ActorTemplateResolve(entry.second.actor))
        throw std::runtime_error("actor_template_source_required_by_copy");
}
void ConfigureActorTemplateNetwork(SDK::AActor* actor){
    actor->bNetStartup=false;actor->bNetTemporary=false;actor->bTearOff=false;
    actor->bNetLoadOnClient=true;actor->bAlwaysRelevant=true;actor->bOnlyRelevantToOwner=false;actor->bNetUseOwnerRelevancy=false;
    actor->SetReplicates(true);actor->SetReplicateMovement(true);
    if(actor->RootComponent&&!actor->RootComponent->bReplicates)actor->RootComponent->SetIsReplicated(true);
    actor->SetNetDormancy(SDK::ENetDormancy::DORM_Awake);actor->ForceNetUpdate();
}

std::string BoundActorTemplatePath(SDK::AActor* actor){
    if(!actor)return {};const auto table=gActorTemplates.load(std::memory_order_acquire);const auto it=table->find(reinterpret_cast<std::uintptr_t>(actor));
    if(it!=table->end()&&it->second.generation==gState.worldLifecycleRevision&&ActorTemplateResolve(it->second.actor)==actor){
        auto* source=ActorTemplateResolve(it->second.source);if(source&&source->Class==actor->Class)return SoftObjectReferencePath(source);
    }
    return actor->bNetStartup&&(actor->Flags&SDK::EObjectFlags::WasLoaded)&&actor->bNetLoadOnClient?SoftObjectReferencePath(actor):std::string{};
}
