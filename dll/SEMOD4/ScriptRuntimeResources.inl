// Included in DebugFunctionRegistry.cpp after ScriptFoundations.inl.
// All maps and UE objects are confined to the validated game thread.
namespace {
std::string RuntimeFailure(const std::string& owner);
GameTaskResult RuntimeResetWorld(const std::string& owner);
struct ScriptResourceLease {
    std::string owner,id;reflection::WeakReference object,actor;
    std::uint64_t generation=0;enum Kind {Borrowed,Actor,Component,Material} kind=Borrowed;
    reflection::WeakReference previousMaterial,materialComponent;
    std::unordered_map<std::string,std::string> values;
    std::string restoreDependency;
    bool restoreDestination=false;SDK::FVector destination{};SDK::FRotator destinationRotation{};
    bool spawnFinished=false;
    SDK::FTransform deferredTransform{};
    struct SavedProperty {
        std::string name,type;int offset=0,size=0;unsigned char mask=0;
        std::array<unsigned char,24> bytes{};
    };
    std::vector<SavedProperty> restoreProperties;
    bool attachmentSaved=false,collisionSaved=false,collisionEnabled=false,movementSaved=false;
    reflection::WeakReference savedParent;
    SDK::FName savedSocket{};SDK::FTransform savedRelative{};
    bool savedIgnoreCorrections=false,savedAcceptClientPosition=false;
};
std::unordered_map<std::string,ScriptResourceLease> gScriptResources;
std::atomic<unsigned> gRuntimeResourceCount{0};
thread_local unsigned gScriptRuntimeCallDepth=0;
SDK::UObject* ResourceWeak(reflection::WeakReference ref) {
    return SDK::UObject::GObjects?reflection::ResolveWeakReference(ref,SDK::UObject::GObjects->Num(),ObjectItemByIndex):nullptr;
}
// Retirement may inspect a pending-kill tick solely to wait for its queued
// graph task. This does not authorize gameplay calls on the object.
SDK::UObject* ResourceRetirementWeak(reflection::WeakReference ref) {
    return SDK::UObject::GObjects?reflection::ResolveWeakReference(ref,SDK::UObject::GObjects->Num(),ObjectItemByIndex,true):nullptr;
}
bool ResourceMakeWeak(SDK::UObject* object,reflection::WeakReference* ref) {
    if(!object)return reflection::MakeWeakReference(object,-1,0,ObjectItemByIndex,ref);
    // Ask UE to allocate its real serial. Never assign/invent FUObjectItem serials.
    auto soft=SDK::UKismetSystemLibrary::Conv_ObjectToSoftObjectReference(object);
    soft.ObjectID.SubPathString.Free();
    return reflection::MakeWeakReference(object,object->Index,SDK::UObject::GObjects->Num(),ObjectItemByIndex,ref);
}
SDK::AActor* ResourceActor(SDK::UObject* object) {
    for(unsigned depth=0;object && depth<64;object=object->Outer,++depth)
        if(object->IsA(SDK::AActor::StaticClass()))return static_cast<SDK::AActor*>(object);
    return nullptr;
}
ScriptResourceLease* ResourceLease(const std::string& owner,const std::string& id) {
    const auto it=gScriptResources.find(id);
    if(it==gScriptResources.end() || it->second.owner!=owner ||
       it->second.generation!=GameThreadDispatcher::Instance().WorldGeneration())return nullptr;
    auto* actor=ResourceWeak(it->second.actor);
    if(!actor || !world::IsLiveActorInWorld(static_cast<SDK::AActor*>(actor),world::CurrentGameWorld(),SDK::AActor::StaticClass()) ||
       !ResourceWeak(it->second.object))return nullptr;
    return &it->second;
}
std::string ResourceLeaseJson(const ScriptResourceLease& lease) {
    return "{\"$ue_resource\":\""+lease.id+"\",\"world_generation\":\""+std::to_string(lease.generation)+"\"}";
}
ScriptResourceLease& ResourceCreateLease(const std::string& owner,SDK::UObject* object,SDK::AActor* actor,ScriptResourceLease::Kind kind) {
    if(!object || !actor || gScriptResources.size()>=1024)throw std::runtime_error("resource_lease_capacity_or_object_invalid");
    std::size_t count=0;for(auto& [_,r]:gScriptResources)if(r.owner==owner)++count;
    if(count>=128)throw std::runtime_error("resource_owner_capacity");
    ScriptResourceLease r;r.owner=owner;r.id=FoundationToken();r.kind=kind;r.generation=GameThreadDispatcher::Instance().WorldGeneration();
    if(!ResourceMakeWeak(object,&r.object) || !ResourceMakeWeak(actor,&r.actor))throw std::runtime_error("resource_weak_identity_unavailable");
    auto id=r.id;auto& created=gScriptResources.emplace(id,std::move(r)).first->second;
    gRuntimeResourceCount.store(static_cast<unsigned>(gScriptResources.size()),std::memory_order_release);return created;
}
ScriptResourceLease& ResourceBorrow(const std::string& owner,SDK::UObject* object,SDK::AActor* actor){
    for(auto& [_,lease]:gScriptResources)if(lease.owner==owner && lease.generation==GameThreadDispatcher::Instance().WorldGeneration() &&
        ResourceWeak(lease.object)==object && ResourceWeak(lease.actor)==actor)return lease;
    return ResourceCreateLease(owner,object,actor,ScriptResourceLease::Borrowed);
}
bool ResourceNotify(SDK::UObject* object,const std::string& name,bool runNotify=true) {
    auto* property=FindPropertyInSelectedClass(object->Class,{},name);
    if(!property)return false;
    SDK::UNetPushModelHelpers::MarkPropertyDirty(object,FoundationName(name));
    if(!runNotify || !(property->PropertyFlags&0x100000000ull))return true;
    // UE4.27 FProperty::RepNotifyFunc follows Offset_Internal at 0x50.
    // SDK preserves this field in Pad_50; validate name/function/parameter layout.
    static_assert(offsetof(SDK::FProperty,Offset)==0x4c && sizeof(SDK::FName)==8);
    SDK::FName notify{};std::memcpy(&notify,reinterpret_cast<unsigned char*>(property)+0x50,sizeof(notify));
    auto nameString=notify.ToString();if(nameString.empty() || nameString=="None")return false;
    auto* function=FindFunctionInClassHierarchyByName(object->Class,nameString);
    if(!function || function->Size!=0 || (function->FunctionFlags&0x40u))return false;
    object->ProcessEvent(function,nullptr);return true;
}
bool ResourceRestoreUnsafe(ScriptResourceLease& lease) {
    // A still-readable outgoing UObject can already be EndPlay/GC-owned.
    // Never restore/notify/teleport it from a delayed plugin unload.
    if(lease.generation!=GameThreadDispatcher::Instance().WorldGeneration() ||
       !world::CurrentGameWorld())return false;
    auto* ownerActor=ResourceWeak(lease.actor);
    if(!ownerActor || !world::IsLiveActorInWorld(static_cast<SDK::AActor*>(ownerActor),
        world::CurrentGameWorld(),SDK::AActor::StaticClass()))return false;
    auto* object=ResourceWeak(lease.object);if(!object)return false;
    bool restored=true;
    // The restore journal contains only host-captured bounded POD, never script
    // offsets, arbitrary byte strings, UObject pointers or network calls.
    for(auto it=lease.restoreProperties.rbegin();it!=lease.restoreProperties.rend();++it){
        auto* p=FindPropertyInSelectedClass(object->Class,{},it->name);
        if(!p || p->ArrayDim!=1 || PropertyTypeName(p)!=it->type){restored=false;continue;}
        int offset=p->Offset,size=p->ElementSize;unsigned char mask=0;
        if(it->type=="BoolProperty"){auto* b=static_cast<SDK::FBoolProperty*>(p);offset+=b->ByteOffset;size=1;mask=b->FieldMask;}
        if(offset!=it->offset || size!=it->size || mask!=it->mask || offset<0 || size<=0 ||
           size>24 || static_cast<std::int64_t>(offset)+size>object->Class->Size){restored=false;continue;}
        auto* dest=reinterpret_cast<unsigned char*>(object)+offset;
        if(mask)*dest=static_cast<unsigned char>((*dest&~mask)|(it->bytes[0]&mask));
        else std::memcpy(dest,it->bytes.data(),size);
    }
    for(auto& saved:lease.restoreProperties)if(!ResourceNotify(object,saved.name,false))restored=false;
    lease.restoreProperties.clear();
    if(lease.movementSaved && object->IsA(SDK::UCharacterMovementComponent::StaticClass())){
        auto* movement=static_cast<SDK::UCharacterMovementComponent*>(object);
        movement->bIgnoreClientMovementErrorChecksAndCorrection=lease.savedIgnoreCorrections;
        movement->bServerAcceptClientAuthoritativePosition=lease.savedAcceptClientPosition;
        lease.movementSaved=false;
    }
    if(lease.attachmentSaved && object->IsA(SDK::AActor::StaticClass())){
        auto* actor=static_cast<SDK::AActor*>(object);
        actor->K2_DetachFromActor(SDK::EDetachmentRule::KeepWorld,SDK::EDetachmentRule::KeepWorld,SDK::EDetachmentRule::KeepWorld);
        auto* parent=ResourceWeak(lease.savedParent);
        if(parent && parent->IsA(SDK::USceneComponent::StaticClass())){
            actor->K2_AttachToComponent(static_cast<SDK::USceneComponent*>(parent),lease.savedSocket,
                SDK::EAttachmentRule::KeepRelative,SDK::EAttachmentRule::KeepRelative,SDK::EAttachmentRule::KeepRelative,false);
            SDK::FHitResult hit{};actor->K2_SetActorRelativeTransform(lease.savedRelative,false,&hit,true);
        }
        lease.attachmentSaved=false;
    }
    if(lease.collisionSaved && object->IsA(SDK::AActor::StaticClass())){
        static_cast<SDK::AActor*>(object)->SetActorEnableCollision(lease.collisionEnabled);lease.collisionSaved=false;
    }
    if(lease.restoreDestination && object->IsA(SDK::AActor::StaticClass()) && !ResourceWeak(lease.savedParent))
        static_cast<SDK::AActor*>(object)->K2_TeleportTo(lease.destination,lease.destinationRotation);
    lease.restoreDestination=false;lease.restoreDependency.clear();lease.values.clear();
    if(object->IsA(SDK::AActor::StaticClass()))static_cast<SDK::AActor*>(object)->ForceNetUpdate();
    return restored;
}
bool ResourceRestoreProtected(ScriptResourceLease* lease,bool* restored){
    const auto depth=gScriptRuntimeCallDepth;
    __try{*restored=ResourceRestoreUnsafe(*lease);return true;}
    __except((GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION || GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR)
        ?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){gScriptRuntimeCallDepth=depth;return false;}
}
bool ResourceRestore(ScriptResourceLease& lease){
    ++gScriptRuntimeCallDepth;struct RestoreDepthGuard{~RestoreDepthGuard(){--gScriptRuntimeCallDepth;}}guard;
    bool restored=false;return ResourceRestoreProtected(&lease,&restored) && restored;
}
void ResourceRestoreDependents(const std::string& owner,const std::string& parent){
    // Restore movement before actor collision/attachment and safe exit.
    for(int pass=0;pass<2;++pass)for(auto& [_,child]:gScriptResources)
        if(child.owner==owner && child.restoreDependency==parent &&
           (pass==0 ? ResourceWeak(child.object)!=ResourceWeak(child.actor) : ResourceWeak(child.object)==ResourceWeak(child.actor)))
            ResourceRestore(child);
}
void ResourceDisposeUnsafe(ScriptResourceLease& lease) {
    if(lease.generation!=GameThreadDispatcher::Instance().WorldGeneration() ||
       !world::CurrentGameWorld())return; // outgoing world owns destruction
    auto* ownerActor=ResourceWeak(lease.actor);
    if(!ownerActor || !world::IsLiveActorInWorld(static_cast<SDK::AActor*>(ownerActor),
        world::CurrentGameWorld(),SDK::AActor::StaticClass()))return;
    if(lease.kind==ScriptResourceLease::Actor)ResourceRestoreDependents(lease.owner,lease.id);
    auto* object=ResourceWeak(lease.object);if(!object)return;
    ResourceRestore(lease);
    auto* actor=ResourceWeak(lease.actor);
    if(lease.kind==ScriptResourceLease::Component && actor && object->IsA(SDK::UActorComponent::StaticClass()))
        static_cast<SDK::UActorComponent*>(object)->K2_DestroyComponent(static_cast<SDK::AActor*>(actor));
    else if(lease.kind==ScriptResourceLease::Actor && object==actor && object->IsA(SDK::AActor::StaticClass()))
        static_cast<SDK::AActor*>(object)->K2_DestroyActor();
    else if(lease.kind==ScriptResourceLease::Material){
        auto* component=ResourceWeak(lease.materialComponent);
        if(component && component->IsA(SDK::UPrimitiveComponent::StaticClass())){
            auto* primitive=static_cast<SDK::UPrimitiveComponent*>(component);
            if(primitive->BodyInstance.PhysMaterialOverride==object)
                primitive->SetPhysMaterialOverride(static_cast<SDK::UPhysicalMaterial*>(ResourceWeak(lease.previousMaterial)));
        }
    }
}
bool ResourceDisposeProtected(ScriptResourceLease* lease){
    __try{ResourceDisposeUnsafe(*lease);return true;}
    __except((GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION || GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR)
        ?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){return false;}
}
void ResourceDispose(ScriptResourceLease& lease){
    try{if(!ResourceDisposeProtected(&lease))LogWarning("[SECOMMAND] Resource cleanup native fault, owner=%s lease=%s",lease.owner.c_str(),lease.id.c_str());}
    catch(...){LogWarning("[SECOMMAND] Resource cleanup exception, owner=%s lease=%s",lease.owner.c_str(),lease.id.c_str());}
}
bool PhysicsDeferOwnerRelease(const std::string& owner);
bool PhysicsDeferLeaseRelease(const std::string& owner,const std::string& lease);
void ReleaseResourceActor(const std::string& owner,const std::string& id){
    auto found=gScriptResources.find(id);
    if(found==gScriptResources.end() || found->second.owner!=owner || found->second.kind!=ScriptResourceLease::Actor)return;
    const auto actorRef=found->second.actor;ResourceRestoreDependents(owner,id);
    // Also used by delayed physics teardown; never release another vehicle.
    for(auto kind:{ScriptResourceLease::Material,ScriptResourceLease::Component,ScriptResourceLease::Borrowed})
        for(auto& [_,child]:gScriptResources)if(child.owner==owner && child.kind==kind && child.actor.index==actorRef.index && child.actor.serial==actorRef.serial)ResourceDispose(child);
    ResourceDispose(found->second);
    std::erase_if(gScriptResources,[&](const auto& entry){const auto& child=entry.second;return child.owner==owner && child.actor.index==actorRef.index && child.actor.serial==actorRef.serial;});
    gRuntimeResourceCount.store(static_cast<unsigned>(gScriptResources.size()),std::memory_order_release);
}
void ReleaseResourceOwner(const std::string& owner) {
    if(PhysicsDeferOwnerRelease(owner))return;
    for(auto& [_,r]:gScriptResources)if(r.owner==owner && r.kind==ScriptResourceLease::Actor)ResourceRestoreDependents(owner,r.id);
    // Detach/restore borrowed objects before destroying their leased parents.
    for(auto kind:{ScriptResourceLease::Borrowed,ScriptResourceLease::Material,ScriptResourceLease::Component,ScriptResourceLease::Actor})
        for(auto& [_,r]:gScriptResources)if(r.owner==owner && r.kind==kind)ResourceDispose(r);
    std::erase_if(gScriptResources,[&](const auto& e){return e.second.owner==owner;});
    gRuntimeResourceCount.store(static_cast<unsigned>(gScriptResources.size()),std::memory_order_release);
}
std::string ResourceId(const std::string& raw){return ExtractJsonString(raw,"$ue_resource");}
double ResourceNumber(const std::string& args,const char* key,double fallback,double lo,double hi){
    const auto raw=ExtractJsonRawValue(args,key);if(raw.empty())return fallback;
    char* end=nullptr;errno=0;const double value=std::strtod(raw.c_str(),&end);
    if(errno || end!=raw.c_str()+raw.size() || !std::isfinite(value) || value<lo || value>hi)throw std::runtime_error(std::string("resource_numeric_range:")+key);
    return value;
}
bool ResourceBool(const std::string& args,const char* key,bool fallback){
    if(ExtractJsonRawValue(args,key).empty())return fallback;
    bool value=false;if(!TryExtractJsonBool(args,key,&value))throw std::runtime_error(std::string("resource_bool_required:")+key);return value;
}
std::string ResourceReply(const GameTaskResult& result){
    return result.ok?"{\"ok\":true,\"data\":"+result.dataJson+"}":"{\"ok\":false,\"error\":\""+JsonEscape(result.error)+"\"}";
}
SDK::FVector ResourceVector(const std::string& args,const char* key,SDK::FVector fallback={},double limit=1e8){
    const auto raw=ExtractJsonRawValue(args,key);if(raw.empty())return fallback;
    if(raw.front()!='{' || raw.back()!='}')throw std::runtime_error(std::string("resource_vector_required:")+key);
    return {static_cast<float>(ResourceNumber(raw,"X",fallback.X,-limit,limit)),
        static_cast<float>(ResourceNumber(raw,"Y",fallback.Y,-limit,limit)),
        static_cast<float>(ResourceNumber(raw,"Z",fallback.Z,-limit,limit))};
}
std::string ResourceVectorJson(const SDK::FVector& v){
    if(!std::isfinite(v.X)||!std::isfinite(v.Y)||!std::isfinite(v.Z))throw std::runtime_error("resource_engine_vector_nonfinite");
    std::ostringstream out;out.precision(9);out<<"{\"X\":"<<v.X<<",\"Y\":"<<v.Y<<",\"Z\":"<<v.Z<<'}';return out.str();
}
std::string ResourceRotationJson(const SDK::FRotator& r){
    if(!std::isfinite(r.Pitch)||!std::isfinite(r.Yaw)||!std::isfinite(r.Roll))throw std::runtime_error("resource_engine_rotation_nonfinite");
    std::ostringstream out;out.precision(9);out<<"{\"Pitch\":"<<r.Pitch<<",\"Yaw\":"<<r.Yaw<<",\"Roll\":"<<r.Roll<<'}';return out.str();
}
template<class T>std::string ResourceHitIdentity(const T& weak){
    // Comparison identity only. No API accepts this value as a capability or a
    // native address. Resolve the SERIAL as well as index before publishing it.
    reflection::WeakReference ref{weak.ObjectIndex,weak.ObjectSerialNumber};
    if(!ResourceWeak(ref))return "null";
    return "\""+std::to_string(GameThreadDispatcher::Instance().WorldGeneration())+":"+
        std::to_string(ref.index)+":"+std::to_string(ref.serial)+"\"";
}
// Fixed generic reflected operations. No user-selected RPC, file/network access,
// latent action, allocation or arbitrary Blueprint call is permitted in a phase.
bool ResourcePhaseFunction(const std::string& name) {
    static const std::unordered_set<std::string> functions={
        "Function Engine.Actor.K2_GetActorLocation","Function Engine.Actor.K2_GetActorRotation","Function Engine.Actor.GetTransform",
        "Function Engine.Actor.K2_SetActorLocationAndRotation","Function Engine.Actor.K2_SetActorRelativeLocation","Function Engine.Actor.K2_SetActorRelativeRotation",
        "Function Engine.Actor.K2_DetachFromActor","Function Engine.Actor.SetActorEnableCollision",
        "Function Engine.Actor.GetActorEnableCollision","Function Engine.Actor.SetActorTickEnabled","Function Engine.Actor.SetActorHiddenInGame",
        "Function Engine.Actor.SetReplicates","Function Engine.Actor.SetReplicateMovement","Function Engine.Actor.SetNetDormancy",
        "Function Engine.Actor.FlushNetDormancy","Function Engine.Actor.ForceNetUpdate","Function Engine.Actor.GetInputAxisValue",
        "Function Engine.Actor.SetLifeSpan","Function Engine.Actor.IsActorTickEnabled",
        "Function Engine.Pawn.IsLocallyControlled","Function Engine.Controller.IsLocalController","Function Engine.Controller.GetControlRotation",
        "Function Engine.CharacterMovementComponent.GetCurrentAcceleration","Function Engine.CharacterMovementComponent.GetMaxAcceleration",
        "Function Engine.SceneComponent.K2_GetComponentLocation","Function Engine.SceneComponent.K2_GetComponentRotation",
        "Function Engine.SceneComponent.K2_GetComponentToWorld","Function Engine.SceneComponent.K2_GetComponentScale",
        "Function Engine.SceneComponent.GetForwardVector","Function Engine.SceneComponent.GetRightVector","Function Engine.SceneComponent.GetUpVector",
        "Function Engine.SceneComponent.K2_SetWorldLocationAndRotation","Function Engine.SceneComponent.SetRelativeLocationAndRotation",
        "Function Engine.SceneComponent.SetMobility","Function Engine.ActorComponent.SetComponentTickEnabled",
        "Function Engine.PrimitiveComponent.GetPhysicsLinearVelocity","Function Engine.PrimitiveComponent.GetPhysicsAngularVelocityInDegrees",
        "Function Engine.PrimitiveComponent.SetPhysicsLinearVelocity","Function Engine.PrimitiveComponent.SetPhysicsAngularVelocityInDegrees",
        "Function Engine.PrimitiveComponent.WakeAllRigidBodies","Function Engine.PrimitiveComponent.PutRigidBodyToSleep",
        "Function Engine.PrimitiveComponent.IsAnyRigidBodyAwake","Function Engine.PrimitiveComponent.IsSimulatingPhysics",
        "Function Engine.PrimitiveComponent.SetSimulatePhysics","Function Engine.PrimitiveComponent.SetEnableGravity",
        "Function Engine.PrimitiveComponent.SetLinearDamping","Function Engine.PrimitiveComponent.SetAngularDamping",
        "Function Engine.PrimitiveComponent.SetMassOverrideInKg","Function Engine.PrimitiveComponent.SetCollisionEnabled",
        "Function Engine.PrimitiveComponent.SetCollisionProfileName","Function Engine.PrimitiveComponent.SetCollisionResponseToAllChannels",
        "Function Engine.PrimitiveComponent.SetCollisionResponseToChannel","Function Engine.PrimitiveComponent.SetGenerateOverlapEvents",
        "Function Engine.BoxComponent.SetBoxExtent","Function Engine.SkeletalMesh.GetBounds",
        "Function Engine.Actor.K2_TeleportTo","Function Engine.Actor.GetAttachParentActor",
        "Function Engine.ActorComponent.SetIsReplicated","Function Engine.PrimitiveComponent.SetCollisionObjectType",
        "Function Engine.PrimitiveComponent.SetNotifyRigidBodyCollision","Function Engine.PrimitiveComponent.SetUseCCD",
        "Function Engine.PrimitiveComponent.SetAllUseCCD","Function Engine.PrimitiveComponent.SetCenterOfMass",
        "Function Engine.PrimitiveComponent.SetPhysicsMaxAngularVelocityInDegrees",
        "Function SmoothSyncPlugin.SmoothSync.clearBuffer","Function SmoothSyncPlugin.SmoothSync.enableSmoothSync",
        "Function SmoothSyncPlugin.SmoothSync.forceStateSendNextFrame"
    };
    return functions.contains(name);
}
GameTaskResult RuntimeResourceOperationUnsafe(const std::string& owner,const std::string& request,bool phase) {
    ++gScriptRuntimeCallDepth;
    struct InternalCallGuard{~InternalCallGuard(){--gScriptRuntimeCallDepth;}} internalCall;
    const auto op=ExtractJsonString(request,"operation"),target=ExtractJsonRawValue(request,"target"),args=ExtractJsonRawValue(request,"arguments");
    auto* lease=ResourceLease(owner,ResourceId(target));
    if(op=="valid")return Ok(std::string("\"valid\":")+(lease?"true":"false"));
    if(!lease)return Fail("resource_not_owned_or_stale");
    auto* object=ResourceWeak(lease->object);auto* actor=static_cast<SDK::AActor*>(ResourceWeak(lease->actor));
    static const std::unordered_set<std::string> mutating={"notify","movement.options","restore.link","restore.destination","attachment.set"};
    if(mutating.contains(op) && !SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
    if(op=="restore")return ResourceRestore(*lease)?Ok():Fail("resource_restore_layout_changed");
    if(op=="state.get" || op=="state.set"){
        const auto key=ExtractJsonString(args,"key");if(key.empty() || key.size()>64)return Fail("resource_state_key_invalid");
        if(op=="state.get"){auto found=lease->values.find(key);return Ok("\"value\":"+(found==lease->values.end()?std::string("null"):found->second));}
        const auto value=ExtractJsonRawValue(args,"value");if(value.empty() || value.size()>8192 || (!lease->values.contains(key) && lease->values.size()>=16))return Fail("resource_state_capacity");
        lease->values[key]=value;return Ok();
    }
    if(op=="notify")return ResourceNotify(object,ExtractJsonString(args,"property"),ResourceBool(args,"repnotify",true))?Ok():Fail("resource_notify_invalid");
    if(op=="movement.options"){
        if(!object->IsA(SDK::UCharacterMovementComponent::StaticClass()) || !lease->movementSaved)return Fail("resource_saved_movement_required");
        auto* m=static_cast<SDK::UCharacterMovementComponent*>(object);
        const auto ignore=ResourceBool(args,"ignore_corrections",m->bIgnoreClientMovementErrorChecksAndCorrection);
        const auto accept=ResourceBool(args,"accept_client_position",m->bServerAcceptClientAuthoritativePosition);
        m->bIgnoreClientMovementErrorChecksAndCorrection=ignore;m->bServerAcceptClientAuthoritativePosition=accept;return Ok();
    }
    if(op=="restore.link"){
        auto* parent=ResourceLease(owner,ResourceId(ExtractJsonRawValue(args,"parent")));
        if(!parent || parent->kind!=ScriptResourceLease::Actor)return Fail("resource_owned_parent_required");
        if(!lease->restoreDependency.empty() && lease->restoreDependency!=parent->id)return Fail("resource_restore_already_linked");
        lease->restoreDependency=parent->id;return Ok();
    }
    if(op=="restore.destination"){
        if(object!=actor || !lease->attachmentSaved)return Fail("resource_saved_actor_attachment_required");
        auto position=ResourceVector(args,"position");auto raw=ExtractJsonRawValue(args,"rotation");
        SDK::FRotator rotation{static_cast<float>(ResourceNumber(raw,"Pitch",0,-36000,36000)),static_cast<float>(ResourceNumber(raw,"Yaw",0,-36000,36000)),static_cast<float>(ResourceNumber(raw,"Roll",0,-36000,36000))};
        lease->destination=position;lease->destinationRotation=rotation;lease->restoreDestination=true;return Ok();
    }
    if(op=="attachment.matches"){
        auto* parent=ResourceLease(owner,ResourceId(ExtractJsonRawValue(args,"parent")));
        if(object!=actor || !parent || ResourceWeak(parent->object)!=ResourceWeak(parent->actor))return Fail("resource_parent_actor_required");
        return Ok(std::string("\"matches\":")+(actor->GetAttachParentActor()==ResourceWeak(parent->actor)?"true":"false"));
    }
    if(op=="attachment.set"){
        if(object!=actor || !SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_actor_authority_required");
        auto* parent=ResourceLease(owner,ResourceId(ExtractJsonRawValue(args,"parent")));
        if(!parent || ResourceWeak(parent->object)!=ResourceWeak(parent->actor) || parent->id==lease->id)return Fail("resource_parent_actor_required");
        auto location=ResourceVector(args,"location");const auto raw=ExtractJsonRawValue(args,"rotation");
        auto rotation=SDK::FRotator{static_cast<float>(ResourceNumber(raw,"Pitch",0,-36000,36000)),static_cast<float>(ResourceNumber(raw,"Yaw",0,-36000,36000)),static_cast<float>(ResourceNumber(raw,"Roll",0,-36000,36000))};
        auto* parentActor=static_cast<SDK::AActor*>(ResourceWeak(parent->actor));
        if(actor->GetAttachParentActor()!=parentActor)
            actor->K2_AttachToActor(parentActor,{},SDK::EAttachmentRule::KeepWorld,SDK::EAttachmentRule::KeepWorld,SDK::EAttachmentRule::KeepWorld,false);
        SDK::FHitResult hit{};actor->K2_SetActorRelativeLocation(location,false,&hit,true);actor->K2_SetActorRelativeRotation(rotation,false,&hit,true);return Ok();
    }
    if(op=="overlap"){
        auto* other=ResourceLease(owner,ResourceId(ExtractJsonRawValue(args,"actor")));
        if(!other || !object->IsA(SDK::UPrimitiveComponent::StaticClass()) || ResourceWeak(other->object)!=ResourceWeak(other->actor))return Fail("resource_overlap_targets_invalid");
        return Ok(std::string("\"overlapping\":")+(static_cast<SDK::UPrimitiveComponent*>(object)->IsOverlappingActor(static_cast<SDK::AActor*>(ResourceWeak(other->actor)))?"true":"false"));
    }
    if(op=="player.snapshot"){
        if(phase || !object->IsA(SDK::APawn::StaticClass()))return Fail("resource_worker_pawn_required");
        for(auto& player:native::Players(world::CurrentGameWorld()))if(player.pawn==object)
            return Ok("\"name\":\""+JsonEscape(native::PlayerName(player))+"\",\"steam_id\":\""+JsonEscape(native::SteamId(player))+"\",\"controller\":"+FoundationObjectJson(player.controller)+",\"state\":"+FoundationObjectJson(player.state));
        return Fail("resource_player_not_in_world");
    }
    if(op=="identity")return Ok("\"object\":"+FoundationObjectJson(object));
    if(op=="input.snapshot"){
        if(!object->IsA(SDK::ACharacter::StaticClass()))return Fail("resource_character_required");
        auto* character=static_cast<SDK::ACharacter*>(object);auto* movement=character->CharacterMovement;
        if(!movement)return Fail("resource_character_movement_missing");
        const auto acceleration=movement->GetCurrentAcceleration();const auto rotation=character->Controller?character->Controller->GetControlRotation():SDK::FRotator{};
        std::ostringstream out;out<<"\"acceleration\":{\"X\":"<<acceleration.X<<",\"Y\":"<<acceleration.Y<<",\"Z\":"<<acceleration.Z
            <<"},\"view\":{\"Pitch\":"<<rotation.Pitch<<",\"Yaw\":"<<rotation.Yaw<<",\"Roll\":"<<rotation.Roll
            <<"},\"max_acceleration\":"<<movement->GetMaxAcceleration()<<",\"jump_pressed\":"<<(character->bPressedJump?"true":"false")
            <<",\"crouch\":"<<((character->bIsCrouched||movement->bWantsToCrouch)?"true":"false")
            <<",\"controller_valid\":"<<(character->Controller?"true":"false")
            <<",\"local\":"<<(character->IsLocallyControlled()?"true":"false")
            <<",\"sample_ms\":"<<GetTickCount64();return Ok(out.str());
    }
    if(op=="mesh.bounds"){
        if(!object->IsA(SDK::UMeshComponent::StaticClass()))return Fail("resource_mesh_component_required");
        auto* component=static_cast<SDK::UMeshComponent*>(object);SDK::FBoxSphereBounds bounds{};
        if(object->IsA(SDK::USkeletalMeshComponent::StaticClass())){
            auto* mesh=static_cast<SDK::USkeletalMeshComponent*>(object)->SkeletalMesh;
            if(!mesh)return Fail("resource_mesh_asset_missing");bounds=mesh->GetBounds();
        }else if(object->IsA(SDK::UStaticMeshComponent::StaticClass())){
            auto* mesh=static_cast<SDK::UStaticMeshComponent*>(object)->StaticMesh;
            if(!mesh)return Fail("resource_mesh_asset_missing");bounds=mesh->GetBounds();
        }else return Fail("resource_mesh_component_type_not_supported");
        const auto worldCenter=SDK::UKismetMathLibrary::TransformLocation(component->K2_GetComponentToWorld(),bounds.Origin);
        const auto localCenter=SDK::UKismetMathLibrary::InverseTransformLocation(actor->GetTransform(),worldCenter);
        return Ok("\"origin\":"+ResourceVectorJson(bounds.Origin)+",\"extent\":"+ResourceVectorJson(bounds.BoxExtent)+
            ",\"scale\":"+ResourceVectorJson(component->K2_GetComponentScale())+",\"origin_in_actor\":"+ResourceVectorJson(localCenter));
    }
    if(op=="body.snapshot"){
        if(!object->IsA(SDK::UPrimitiveComponent::StaticClass()))return Fail("resource_primitive_required");
        auto* body=static_cast<SDK::UPrimitiveComponent*>(object);
        const auto position=body->K2_GetComponentLocation(),velocity=body->GetPhysicsLinearVelocity({});
        const auto rotation=body->K2_GetComponentRotation();const auto angular=body->GetPhysicsAngularVelocityInDegrees({});
        return Ok("\"position\":"+ResourceVectorJson(position)+",\"rotation\":"+ResourceRotationJson(rotation)+
            ",\"velocity\":"+ResourceVectorJson(velocity)+",\"angular\":"+ResourceVectorJson(angular)+
            ",\"simulating\":"+(body->IsSimulatingPhysics({})?"true":"false")+",\"awake\":"+(body->IsAnyRigidBodyAwake()?"true":"false"));
    }
    if(op=="body.apply"){
        if(!SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
        if(!object->IsA(SDK::UPrimitiveComponent::StaticClass()) || lease->kind!=ScriptResourceLease::Component)return Fail("resource_owned_primitive_required");
        auto* body=static_cast<SDK::UPrimitiveComponent*>(object);
        const bool hasVelocity=!ExtractJsonRawValue(args,"velocity").empty(),hasAngular=!ExtractJsonRawValue(args,"angular").empty();
        const bool hasPosition=!ExtractJsonRawValue(args,"position").empty(),hasRotation=!ExtractJsonRawValue(args,"rotation").empty();
        const auto velocity=ResourceVector(args,"velocity",{},100000),angular=ResourceVector(args,"angular",{},720);
        const auto position=ResourceVector(args,"position");auto rawRotation=ExtractJsonRawValue(args,"rotation");
        SDK::FRotator rotation{};if(hasRotation){
            if(rawRotation.front()!='{'||rawRotation.back()!='}')return Fail("resource_rotation_required");
            rotation={static_cast<float>(ResourceNumber(rawRotation,"Pitch",0,-36000,36000)),
                static_cast<float>(ResourceNumber(rawRotation,"Yaw",0,-36000,36000)),static_cast<float>(ResourceNumber(rawRotation,"Roll",0,-36000,36000))};
        }
        const bool wake=ResourceBool(args,"wake",false);
        // Validate every value before the first mutation. No simulation toggle
        // or allocation happens in this operation; engine contacts retain Z.
        if(hasPosition||hasRotation){SDK::FHitResult hit{};body->K2_SetWorldLocationAndRotation(
            hasPosition?position:body->K2_GetComponentLocation(),hasRotation?rotation:body->K2_GetComponentRotation(),false,&hit,true);}
        if(hasVelocity)body->SetPhysicsLinearVelocity(velocity,false,{});
        if(hasAngular)body->SetPhysicsAngularVelocityInDegrees(angular,false,{});
        if(wake)body->WakeAllRigidBodies();return Ok();
    }
    if(op=="scene.trace"){
        const auto start=ResourceVector(args,"start"),end=ResourceVector(args,"end");
        const double dx=end.X-start.X,dy=end.Y-start.Y,dz=end.Z-start.Z;
        if(dx*dx+dy*dy+dz*dz>1e12)return Fail("resource_trace_distance_limit");
        const auto profile=ExtractJsonString(args,"profile");
        if(profile!="Pawn" && profile!="BlockAll" && profile!="BlockAllDynamic" && profile!="Visibility")return Fail("resource_trace_profile_not_allowed");
        const bool complex=ResourceBool(args,"complex",false);
        const auto rawIgnored=ExtractJsonRawValue(args,"ignored");
        if(!rawIgnored.empty() && (rawIgnored.front()!='['||rawIgnored.back()!=']'))return Fail("resource_trace_ignored_array_required");
        const auto entries=SplitJsonArrayRaw(rawIgnored,65);if(entries.size()>64)return Fail("resource_trace_ignored_capacity");
        SDK::TArray<SDK::AActor*> ignored;
        struct FreeIgnored{SDK::TArray<SDK::AActor*>& array;~FreeIgnored(){array.Free();}} freeIgnored{ignored};
        for(auto& raw:entries){auto* ignoredLease=ResourceLease(owner,ResourceId(raw));
            if(!ignoredLease)return Fail("resource_trace_ignored_lease_stale");
            ignored.Add(static_cast<SDK::AActor*>(ResourceWeak(ignoredLease->actor)));}
        SDK::FHitResult hit{};auto name=FNameFromUtf8Debug(profile);
        SDK::UKismetSystemLibrary::LineTraceSingleByProfile(actor,start,end,name,complex,ignored,SDK::EDrawDebugTrace::None,&hit,true,{},{},0);
        const SDK::FVector point{hit.ImpactPoint.X,hit.ImpactPoint.Y,hit.ImpactPoint.Z},normal{hit.ImpactNormal.X,hit.ImpactNormal.Y,hit.ImpactNormal.Z};
        return Ok("\"blocking\":"+std::string(hit.bBlockingHit?"true":"false")+",\"penetrating\":"+(hit.bStartPenetrating?"true":"false")+
            ",\"point\":"+ResourceVectorJson(point)+",\"normal\":"+ResourceVectorJson(normal)+
            ",\"actor\":"+ResourceHitIdentity(hit.Actor)+",\"component\":"+ResourceHitIdentity(hit.Component));
    }
    if(op=="network.configure"){
        if(object!=actor || lease->kind!=ScriptResourceLease::Actor)return Fail("resource_owned_actor_required");
        if(!SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
        const auto frequency=ResourceNumber(args,"frequency",actor->NetUpdateFrequency,1,120);
        const auto priority=ResourceNumber(args,"priority",actor->NetPriority,0.01,10);
        const auto cull=ResourceNumber(args,"cull_distance_squared",actor->NetCullDistanceSquared,0,1e14);
        const bool replicate=ResourceBool(args,"replicates",actor->bReplicates),movement=ResourceBool(args,"replicate_movement",actor->bReplicateMovement);
        const bool temporary=ResourceBool(args,"net_temporary",actor->bNetTemporary),startup=ResourceBool(args,"net_startup",actor->bNetStartup),tear=ResourceBool(args,"tear_off",actor->bTearOff);
        const bool relevant=ResourceBool(args,"always_relevant",actor->bAlwaysRelevant),onlyOwner=ResourceBool(args,"only_relevant_to_owner",actor->bOnlyRelevantToOwner);
        const bool ownerRelevancy=ResourceBool(args,"use_owner_relevancy",actor->bNetUseOwnerRelevancy),load=ResourceBool(args,"net_load_on_client",actor->bNetLoadOnClient);
        const auto dormancy=ResourceNumber(args,"dormancy",static_cast<unsigned>(actor->NetDormancy),0,4);
        if(std::floor(dormancy)!=dormancy)return Fail("resource_dormancy_integer_required");
        actor->bNetTemporary=temporary;actor->bNetStartup=startup;actor->bTearOff=tear;
        actor->bAlwaysRelevant=relevant;actor->bOnlyRelevantToOwner=onlyOwner;actor->bNetUseOwnerRelevancy=ownerRelevancy;actor->bNetLoadOnClient=load;
        actor->NetCullDistanceSquared=static_cast<float>(cull);actor->NetUpdateFrequency=static_cast<float>(frequency);actor->MinNetUpdateFrequency=static_cast<float>(frequency);actor->NetPriority=static_cast<float>(priority);
        actor->SetReplicates(replicate);actor->SetReplicateMovement(movement);actor->SetNetDormancy(static_cast<SDK::ENetDormancy>(static_cast<unsigned>(dormancy)));
        actor->FlushNetDormancy();actor->ForceNetUpdate();return Ok();
    }
    const auto base="\"_secmd_owner\":\""+JsonEscape(owner)+"\",\"class_index\":"+std::to_string(object->Class->Index)+
        ",\"class_full_name\":\""+JsonEscape(object->Class->GetFullName())+"\",\"object_index\":"+std::to_string(object->Index)+
        ",\"object_full_name\":\""+JsonEscape(object->GetFullName())+"\"";
    if(op=="read" || op=="write"){
        if(op=="write" && !SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
        const auto property=ExtractJsonString(args,"property");auto* p=FindPropertyInSelectedClass(object->Class,{},property);
        if(!p)return Fail("resource_property_not_found");
        const auto type=PropertyTypeName(p);
        // Bounded scalar/known POD only. Objects/arrays/opaque values cannot be
        // injected through a phase callback or turn a resource into a pointer.
        const bool scalar=type=="BoolProperty" || type=="FloatProperty" || type=="DoubleProperty" || type=="IntProperty" || type=="ByteProperty" || type=="EnumProperty";
        bool vector=false;if(type=="StructProperty"){
            auto* s=static_cast<SDK::FStructProperty*>(p)->Struct;
            vector=s && (s->GetFullName()=="ScriptStruct CoreUObject.Vector" || s->GetFullName()=="ScriptStruct CoreUObject.Rotator");
        }
        if(!scalar && !vector)return Fail("resource_property_type_not_bounded");
        auto inner="{"+base+",\"property_name\":\""+JsonEscape(property)+"\"";
        if(op=="read")return DebugFunctionRegistry::Instance().ReadProperty(inner+"}");
        auto raw=ExtractJsonRawValue(args,"value");if(raw.empty() || raw.size()>256)return Fail("resource_property_value_invalid");
        return DebugFunctionRegistry::Instance().WriteProperty(inner+",\"value\":\""+JsonEscape(raw)+"\"}");
    }
    if(op=="invoke"){
        if(!SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
        const auto function=ExtractJsonString(args,"function");if(!ResourcePhaseFunction(function))return Fail("resource_function_not_allowed");
        auto parameters=ExtractJsonRawValue(args,"args");if(parameters.empty())parameters="{}";
        if(parameters.size()>4096)return Fail("resource_arguments_limit");
        ++gScriptRuntimeCallDepth;struct Guard{~Guard(){--gScriptRuntimeCallDepth;}}guard;
        return DebugFunctionRegistry::Instance().InvokeFunction("{"+base+",\"function_index\":-1,\"function_full_name\":\""+JsonEscape(function)+"\",\"args\":"+parameters+"}");
    }
    if(phase && op!="restore.capture")return Fail("resource_phase_operation_not_allowed");
    if(!SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("resource_host_authority_required");
    if(op=="restore.capture"){
        for(auto& [_,other]:gScriptResources)if(other.id!=lease->id && ResourceWeak(other.object)==object &&
            (!other.restoreProperties.empty() || other.attachmentSaved || other.collisionSaved || other.movementSaved))
            return Fail("resource_restore_object_already_leased");
        // Validate the whole request before appending anything to the journal.
        std::vector<ScriptResourceLease::SavedProperty> saved;
        auto propertyRaw=ExtractJsonRawValue(args,"properties");
        if(!propertyRaw.empty() && (propertyRaw.front()!='[' || propertyRaw.back()!=']'))return Fail("resource_restore_property_array_required");
        auto properties=SplitJsonArrayRaw(propertyRaw,33);
        if(properties.size()>32 || lease->restoreProperties.size()+properties.size()>32)return Fail("resource_restore_capacity");
        for(auto& raw:properties){
            auto name=ExtractJsonString("{\"name\":"+raw+"}","name");
            auto* p=FindPropertyInSelectedClass(object->Class,{},name);
            if(!p || name.empty() || p->ArrayDim!=1)return Fail("resource_restore_property_invalid");
            ScriptResourceLease::SavedProperty s;s.name=name;s.type=PropertyTypeName(p);s.offset=p->Offset;s.size=p->ElementSize;
            const bool scalar=s.type=="BoolProperty" || s.type=="ByteProperty" || s.type=="IntProperty" || s.type=="FloatProperty" || s.type=="DoubleProperty";
            bool pod=false;if(s.type=="StructProperty"){
                auto* type=static_cast<SDK::FStructProperty*>(p)->Struct;
                pod=type && (type->GetFullName()=="ScriptStruct CoreUObject.Vector" || type->GetFullName()=="ScriptStruct CoreUObject.Rotator");
            }
            if(!scalar && !pod)return Fail("resource_restore_property_not_bounded");
            if(s.type=="BoolProperty"){auto* b=static_cast<SDK::FBoolProperty*>(p);s.offset+=b->ByteOffset;s.size=1;s.mask=b->FieldMask;}
            if(s.offset<0 || s.size<=0 || s.size>24 || static_cast<std::int64_t>(s.offset)+s.size>object->Class->Size)return Fail("resource_restore_layout_invalid");
            std::memcpy(s.bytes.data(),reinterpret_cast<unsigned char*>(object)+s.offset,s.size);saved.push_back(std::move(s));
        }
        const bool attachment=ResourceBool(args,"attachment",false),collision=ResourceBool(args,"collision",false),movement=ResourceBool(args,"movement",false);
        if((attachment || collision) && object!=actor)return Fail("resource_actor_required");
        if(movement && !object->IsA(SDK::UCharacterMovementComponent::StaticClass()))return Fail("resource_movement_required");
        reflection::WeakReference parent{};
        if(attachment && !lease->attachmentSaved && actor->RootComponent && !ResourceMakeWeak(actor->RootComponent->AttachParent,&parent))return Fail("resource_restore_parent_identity");
        for(auto& s:saved){bool exists=false;for(auto& old:lease->restoreProperties)if(old.name==s.name)exists=true;
            if(!exists)lease->restoreProperties.push_back(std::move(s));}
        if(attachment && !lease->attachmentSaved){
            lease->savedParent=parent;if(actor->RootComponent){auto* root=actor->RootComponent;
                lease->savedSocket=root->AttachSocketName;lease->savedRelative=SDK::UKismetMathLibrary::MakeTransform(root->RelativeLocation,root->RelativeRotation,root->RelativeScale3D);}
            lease->attachmentSaved=true;
        }
        if(collision && !lease->collisionSaved){lease->collisionEnabled=actor->GetActorEnableCollision();lease->collisionSaved=true;}
        if(movement && !lease->movementSaved){auto* m=static_cast<SDK::UCharacterMovementComponent*>(object);
            lease->savedIgnoreCorrections=m->bIgnoreClientMovementErrorChecksAndCorrection;lease->savedAcceptClientPosition=m->bServerAcceptClientAuthoritativePosition;lease->movementSaved=true;}
        return Ok();
    }
    if(op=="components"){
        if(object!=actor)return Fail("resource_actor_required");
        const auto type=ExtractJsonString(args,"class");SDK::UClass* cls=nullptr;
        if(type=="PrimitiveComponent")cls=SDK::UPrimitiveComponent::StaticClass();
        else if(type=="SceneComponent")cls=SDK::USceneComponent::StaticClass();
        else if(type=="BoxComponent")cls=SDK::UBoxComponent::StaticClass();
        else if(type=="SkeletalMeshComponent")cls=SDK::USkeletalMeshComponent::StaticClass();
        else if(type=="StaticMeshComponent")cls=SDK::UStaticMeshComponent::StaticClass();
        else return Fail("resource_component_class_not_allowed");
        auto components=actor->K2_GetComponentsByClass(SDK::TSubclassOf<SDK::UActorComponent>(cls));
        struct FreeComponents{SDK::TArray<SDK::UActorComponent*>& array;~FreeComponents(){array.Free();}}freeComponents{components};
        if(components.Num()>64)return Fail("resource_components_capacity");
        std::string output="\"leases\":[";bool first=true;
        for(auto* component:components){if(!component)continue;auto& borrowed=ResourceBorrow(owner,component,actor);
            if(!first)output+=',';first=false;output+=ResourceLeaseJson(borrowed);}
        return Ok(output+"]");
    }
    if(op=="reference"){
        const auto property=ExtractJsonString(args,"property");auto* p=FindPropertyInSelectedClass(object->Class,{},property);
        if(!p || p->ArrayDim!=1 || p->Offset<0 || p->Offset+static_cast<int>(sizeof(void*))>object->Class->Size ||
           (PropertyTypeName(p)!="ObjectProperty" && PropertyTypeName(p)!="ObjectPropertyBase"))return Fail("resource_object_property_required");
        auto* referenced=*reinterpret_cast<SDK::UObject**>(reinterpret_cast<unsigned char*>(object)+p->Offset);
        if(!referenced)return Ok("\"lease\":null");auto* ownerActor=ResourceActor(referenced);
        if(!ownerActor || !world::IsLiveActorInWorld(ownerActor,world::CurrentGameWorld(),SDK::AActor::StaticClass()))return Fail("resource_reference_world_invalid");
        auto& child=ResourceBorrow(owner,referenced,ownerActor);return Ok("\"lease\":"+ResourceLeaseJson(child));
    }
    if(op=="actor.finish"){
        if(lease->kind!=ScriptResourceLease::Actor || object!=actor)return Fail("resource_owned_actor_required");
        if(lease->spawnFinished)return Fail("resource_actor_already_finished");
        // A second FinishSpawning is invalid even when the first call fails.
        lease->spawnFinished=true;
        SDK::FTransform transform=lease->deferredTransform;
        auto* finished=SDK::UGameplayStatics::FinishSpawningActor(actor,transform);
        if(finished!=actor)return Fail("resource_finish_spawning_failed");return Ok();
    }
    if(op=="component.create"){
        const auto type=ExtractJsonString(args,"class");SDK::UClass* cls=nullptr;
        if(type=="BoxComponent")cls=SDK::UBoxComponent::StaticClass();
        else if(type=="SceneComponent")cls=SDK::USceneComponent::StaticClass();
        else if(type=="AudioComponent")cls=SDK::UAudioComponent::StaticClass();
        else return Fail("resource_component_class_not_allowed");
        SDK::FTransform identity{};identity.Rotation.W=1;identity.Scale3D={1,1,1};
        auto* component=actor->AddComponentByClass(SDK::TSubclassOf<SDK::UActorComponent>(cls),true,identity,false);
        if(!component)return Fail("resource_component_create_failed");
        try{auto& created=ResourceCreateLease(owner,component,actor,ScriptResourceLease::Component);return Ok("\"lease\":"+ResourceLeaseJson(created));}
        catch(...){component->K2_DestroyComponent(actor);throw;}
    }
    if(op=="material.create" || op=="material.read" || op=="material.write"){
        auto* primitive=object->IsA(SDK::UPrimitiveComponent::StaticClass())?static_cast<SDK::UPrimitiveComponent*>(object):nullptr;
        auto* material=object->IsA(SDK::UPhysicalMaterial::StaticClass())?static_cast<SDK::UPhysicalMaterial*>(object):nullptr;
        if(op=="material.create"){
            if(!primitive)return Fail("resource_primitive_required");
            for(auto& [_,r]:gScriptResources)if(r.kind==ScriptResourceLease::Material && ResourceWeak(r.materialComponent)==primitive)
                return Fail("resource_material_component_already_leased");
            const auto friction=ResourceNumber(args,"friction",0.18,0,5),stat=ResourceNumber(args,"static_friction",0.22,0,10);
            const auto restitution=ResourceNumber(args,"restitution",0,0,1);
            const auto combine=ResourceNumber(args,"friction_combine",0,0,3);
            const auto bounce=ResourceNumber(args,"restitution_combine",0,0,3);
            if(std::floor(combine)!=combine || std::floor(bounce)!=bounce)return Fail("resource_material_combine_integer_required");
            const bool overrideFriction=ResourceBool(args,"override_friction_combine",false);
            const bool overrideBounce=ResourceBool(args,"override_restitution_combine",false);
            reflection::WeakReference previous{};if(!ResourceMakeWeak(primitive->BodyInstance.PhysMaterialOverride,&previous))return Fail("resource_previous_material_identity");
            auto* fresh=SDK::UGameplayStatics::SpawnObject(SDK::TSubclassOf<SDK::UObject>(SDK::UPhysicalMaterial::StaticClass()),primitive);
            if(!fresh || !fresh->IsA(SDK::UPhysicalMaterial::StaticClass()))return Fail("resource_material_create_failed");
            auto* physical=static_cast<SDK::UPhysicalMaterial*>(fresh);physical->Friction=static_cast<float>(friction);
            physical->StaticFriction=static_cast<float>(stat);physical->Restitution=static_cast<float>(restitution);
            physical->FrictionCombineMode=static_cast<SDK::EFrictionCombineMode>(static_cast<unsigned>(combine));physical->bOverrideFrictionCombineMode=overrideFriction;
            physical->RestitutionCombineMode=static_cast<SDK::EFrictionCombineMode>(static_cast<unsigned>(bounce));physical->bOverrideRestitutionCombineMode=overrideBounce;
            // Store the material in a reflected engine reference before returning.
            primitive->SetPhysMaterialOverride(static_cast<SDK::UPhysicalMaterial*>(fresh));
            const auto componentWeak=lease->object;
            try{auto& created=ResourceCreateLease(owner,fresh,actor,ScriptResourceLease::Material);created.previousMaterial=previous;created.materialComponent=componentWeak;
                return Ok("\"lease\":"+ResourceLeaseJson(created));}
            catch(...){primitive->SetPhysMaterialOverride(static_cast<SDK::UPhysicalMaterial*>(ResourceWeak(previous)));throw;}
        }
        if(!material || lease->kind!=ScriptResourceLease::Material)return Fail("resource_owned_material_required");
        if(op=="material.write"){
            const auto friction=ResourceNumber(args,"friction",material->Friction,0,5),stat=ResourceNumber(args,"static_friction",material->StaticFriction,0,10);
            const auto restitution=ResourceNumber(args,"restitution",material->Restitution,0,1);
            const auto combine=ResourceNumber(args,"friction_combine",static_cast<unsigned>(material->FrictionCombineMode),0,3);
            const auto bounce=ResourceNumber(args,"restitution_combine",static_cast<unsigned>(material->RestitutionCombineMode),0,3);
            if(std::floor(combine)!=combine || std::floor(bounce)!=bounce)return Fail("resource_material_combine_integer_required");
            const bool overrideFriction=ResourceBool(args,"override_friction_combine",material->bOverrideFrictionCombineMode);
            const bool overrideBounce=ResourceBool(args,"override_restitution_combine",material->bOverrideRestitutionCombineMode);
            auto* c=ResourceWeak(lease->materialComponent);if(!c)return Fail("resource_material_component_expired");
            // PhysX may already cache this UPhysicalMaterial. A fresh instance,
            // configured before first bind, makes edits affect actual contacts.
            auto* fresh=SDK::UGameplayStatics::SpawnObject(SDK::TSubclassOf<SDK::UObject>(SDK::UPhysicalMaterial::StaticClass()),c);
            if(!fresh || !fresh->IsA(SDK::UPhysicalMaterial::StaticClass()))return Fail("resource_material_create_failed");
            auto* physical=static_cast<SDK::UPhysicalMaterial*>(fresh);physical->Friction=static_cast<float>(friction);
            physical->StaticFriction=static_cast<float>(stat);physical->Restitution=static_cast<float>(restitution);
            physical->FrictionCombineMode=static_cast<SDK::EFrictionCombineMode>(static_cast<unsigned>(combine));physical->bOverrideFrictionCombineMode=overrideFriction;
            physical->RestitutionCombineMode=static_cast<SDK::EFrictionCombineMode>(static_cast<unsigned>(bounce));physical->bOverrideRestitutionCombineMode=overrideBounce;
            auto* primitive=static_cast<SDK::UPrimitiveComponent*>(c);primitive->SetPhysMaterialOverride(physical);
            reflection::WeakReference weak{};if(!ResourceMakeWeak(physical,&weak)){primitive->SetPhysMaterialOverride(material);return Fail("resource_material_identity_failed");}
            lease->object=weak;material=physical;
        }
        std::ostringstream out;out<<"\"friction\":"<<material->Friction<<",\"static_friction\":"<<material->StaticFriction<<",\"restitution\":"<<material->Restitution<<",\"friction_combine\":"<<static_cast<int>(material->FrictionCombineMode)<<",\"restitution_combine\":"<<static_cast<int>(material->RestitutionCombineMode)<<",\"override_friction_combine\":"<<(material->bOverrideFrictionCombineMode?"true":"false")<<",\"override_restitution_combine\":"<<(material->bOverrideRestitutionCombineMode?"true":"false");
        return Ok(out.str());
    }
    if(op=="body.configure"){
        if(!object->IsA(SDK::UPrimitiveComponent::StaticClass()) || lease->kind!=ScriptResourceLease::Component)return Fail("resource_owned_primitive_required");
        auto* body=static_cast<SDK::UPrimitiveComponent*>(object);
        const auto mass=ResourceNumber(args,"mass_kg",body->GetMass(),0.01,1000000);
        const auto linear=ResourceNumber(args,"linear_damping",body->GetLinearDamping(),0,1000);
        const auto angular=ResourceNumber(args,"angular_damping",body->GetAngularDamping(),0,1000);
        const auto depen=ResourceNumber(args,"max_depenetration",body->BodyInstance.MaxDepenetrationVelocity,0,100000);
        const auto positionIterations=ResourceNumber(args,"position_iterations",body->BodyInstance.PositionSolverIterationCount,1,255);
        const auto velocityIterations=ResourceNumber(args,"velocity_iterations",body->BodyInstance.VelocitySolverIterationCount,1,255);
        if(std::floor(positionIterations)!=positionIterations || std::floor(velocityIterations)!=velocityIterations)return Fail("resource_body_integer_iterations_required");
        body->BodyInstance.PositionSolverIterationCount=static_cast<unsigned char>(positionIterations);body->BodyInstance.VelocitySolverIterationCount=static_cast<unsigned char>(velocityIterations);
        body->BodyInstance.bOverrideMaxDepenetrationVelocity=true;body->BodyInstance.MaxDepenetrationVelocity=static_cast<float>(depen);
        body->SetMassOverrideInKg({},static_cast<float>(mass),true);body->SetLinearDamping(static_cast<float>(linear));body->SetAngularDamping(static_cast<float>(angular));
        return Ok();
    }
    return Fail("resource_operation_unknown");
}
void ResourceOperationCpp(const std::string& owner,const std::string& request,bool phase,GameTaskResult* result){
    *result=RuntimeResourceOperationUnsafe(owner,request,phase);
}
bool ResourceOperationProtected(const std::string& owner,const std::string& request,bool phase,GameTaskResult* result){
    const auto previousDepth=gScriptRuntimeCallDepth;
    __try{ResourceOperationCpp(owner,request,phase,result);return true;}
    __except((GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION || GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR)
        ?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){gScriptRuntimeCallDepth=previousDepth;return false;}
}
GameTaskResult RuntimeResourceOperation(const std::string& owner,const std::string& request,bool phase=false){
    GameTaskResult result;
    if(!ResourceOperationProtected(owner,request,phase,&result))return Fail("resource_native_access_fault");
    return result;
}

}

GameTaskResult DebugFunctionRegistry::RuntimeResource(const std::string& command,const std::string& request) noexcept {
    try{
        if(!GameThreadDispatcher::Instance().IsGameThread())return Fail("resource_game_thread_required");
        const auto owner=ExtractJsonString(request,"_secmd_owner");
        if(owner.empty() || owner.size()>128 || IsScriptOwnerCancelled(owner))return Fail("resource_owner_required");
        if(command=="secommand.runtime.world_reset")return RuntimeResetWorld(owner);
        const auto failure=RuntimeFailure(owner);
        if(command=="secommand.runtime.status")return Ok("\"failed\":"+std::string(failure.empty()?"false":"true")+",\"error\":\""+JsonEscape(failure)+"\"");
        if(!failure.empty())return Fail("runtime_owner_failed:"+failure);
        if(command=="secommand.runtime.spawn"){
            const auto path=ExtractJsonString(request,"path");auto* cls=FoundationLoadedClass(path);auto* current=world::CurrentGameWorld();
            if(!FoundationPath(path) || !cls || !cls->IsSubclassOf(SDK::AActor::StaticClass()))return Fail("resource_loaded_actor_class_required");
            if(!current || !SDK::UKismetSystemLibrary::IsServer(current))return Fail("resource_host_authority_required");
            const auto raw=ExtractJsonRawValue(request,"transform");SDK::FTransform transform{};transform.Rotation.W=1;transform.Scale3D={1,1,1};
            // Use the same reflected Transform codec as ordinary UE calls.
            auto* fn=FindFunctionInClassHierarchyByFullName(SDK::UGameplayStatics::StaticClass(),"Function Engine.GameplayStatics.BeginDeferredActorSpawnFromClass");
            if(!fn)return Fail("resource_spawn_metadata_unavailable");SDK::FProperty* transformProperty=nullptr;
            for(auto* f=fn->ChildProperties;f;f=f->Next){auto* p=static_cast<SDK::FProperty*>(f);if(p->Name.ToString()=="SpawnTransform"){transformProperty=p;break;}}
            InvokeMarshalArena arena;
            if(!transformProperty || transformProperty->ElementSize!=sizeof(transform) || !WriteInvokeValue(transformProperty,reinterpret_cast<std::uint8_t*>(&transform),raw,&arena,0))return Fail("resource_transform_invalid");
            auto* spawned=SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(current,SDK::TSubclassOf<SDK::AActor>(cls),transform,SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn,nullptr);
            if(!spawned)return Fail("resource_actor_spawn_failed");
            try{auto& lease=ResourceCreateLease(owner,spawned,spawned,ScriptResourceLease::Actor);lease.deferredTransform=transform;return Ok("\"lease\":"+ResourceLeaseJson(lease));}
            catch(...){spawned->K2_DestroyActor();throw;}
        }
        if(command=="secommand.runtime.lease"){
            const auto raw=ExtractJsonRawValue(request,"object");std::int32_t index=-1;TryExtractJsonInt32(raw,"object_index",&index);
            auto* object=ObjectByIndex(index);auto fullname=ExtractJsonString(raw,"full_name");
            if(!object || fullname.empty() || object->GetFullName()!=fullname)return Fail("resource_object_identity_invalid");
            auto* actor=ResourceActor(object);
            if(!actor || !world::IsLiveActorInWorld(actor,world::CurrentGameWorld(),SDK::AActor::StaticClass()))return Fail("resource_object_not_in_current_world");
            auto& lease=ResourceBorrow(owner,object,actor);
            return Ok("\"lease\":"+ResourceLeaseJson(lease));
        }
        if(command=="secommand.runtime.release"){
            const auto id=ResourceId(ExtractJsonRawValue(request,"lease"));auto it=gScriptResources.find(id);
            if(it==gScriptResources.end() || it->second.owner!=owner)return Fail("resource_not_owned");
            if(it->second.kind==ScriptResourceLease::Actor){
                if(PhysicsDeferLeaseRelease(owner,id))return Ok("\"cleanup_pending\":true");
                ReleaseResourceActor(owner,id);
            }else{ResourceDispose(it->second);gScriptResources.erase(it);}
            gRuntimeResourceCount.store(static_cast<unsigned>(gScriptResources.size()),std::memory_order_release);return Ok();
        }
        if(command=="secommand.runtime.op")return RuntimeResourceOperation(owner,request);
        return Fail("resource_command_unknown");
    }catch(const std::exception& e){return Fail(e.what());}catch(...){return Fail("resource_operation_failed");}
}
