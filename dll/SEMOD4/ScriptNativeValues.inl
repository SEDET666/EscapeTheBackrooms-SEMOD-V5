// Included inside DebugFunctionRegistry's anonymous namespace, game thread only.
// These native structs own native strings/maps/shared IDs but contain no strong
// UObject references. Unknown native types never gain memcpy-based support.
bool OpaqueStructType(SDK::UStruct* type) {
    if(!type)return false;const auto name=type->GetFullName();
    return name=="ScriptStruct AdvancedSessions.BPUniqueNetId" ||
           name=="ScriptStruct Engine.UniqueNetIdRepl" ||
           name=="ScriptStruct OnlineSubsystemUtils.BlueprintSessionResult";
}
bool ValidatedNativeStructOps(SDK::UStruct* type,reflection::NativeStructOps427* out,bool requireCopy=true) {
    if(!type || ObjectByIndex(type->Index)!=type || sizeof(SDK::UStruct)!=0xb0)return false;
    struct Tail {std::uint32_t flags;bool prepared;std::uint8_t pad[3];void* ops;} tail{};
    if(!reflection::NativeStructOps427::Read(reinterpret_cast<const std::uint8_t*>(type)+sizeof(SDK::UStruct),&tail,sizeof(tail)) ||
       !tail.prepared || (requireCopy && !(tail.flags&0x1000)))return false;
    return reflection::NativeStructOps427::Resolve(tail.ops,type->Size,out,requireCopy);
}
bool OpaqueStructOps(SDK::UStruct* type,reflection::NativeStructOps427* out) {
    return OpaqueStructType(type) && ValidatedNativeStructOps(type,out);
}
struct ScriptNativeValue {
    std::string owner,typeName;reflection::WeakReference source{},type{};
    std::uint64_t generation=0;reflection::NativeStructOps427 ops;void* data=nullptr;bool constructed=false;
    std::chrono::steady_clock::time_point created;
    ~ScriptNativeValue(){if(data){if(constructed)ops.Destroy(data);UC::FMemory::Free(data);}}
};
std::unordered_map<std::string,std::unique_ptr<ScriptNativeValue>> gNativeValues;
thread_local std::string gNativeValueOwner;
thread_local SDK::UObject* gNativeValueSource=nullptr;
struct NativeValueExport {SDK::UStruct* type;const void* address;std::string id;};
thread_local std::vector<NativeValueExport> gNativeValueExports;
struct NativeValueScope {
    std::string previous;SDK::UObject* source;std::vector<NativeValueExport> exports;bool committed=false;
    explicit NativeValueScope(const std::string& request):previous(std::move(gNativeValueOwner)),source(gNativeValueSource),exports(std::move(gNativeValueExports)){
        gNativeValueOwner=ExtractJsonString(request,"_secmd_owner");gNativeValueSource=nullptr;
        gNativeValueExports.clear();
        if(gNativeValueOwner.size()>128)gNativeValueOwner.clear();
    }
    void Commit(){committed=true;}
    ~NativeValueScope(){if(!committed)for(const auto& value:gNativeValueExports)gNativeValues.erase(value.id);
        gNativeValueExports=std::move(exports);gNativeValueOwner=std::move(previous);gNativeValueSource=source;}
};
reflection::WeakReference NativeValueWeak(SDK::UObject* object) {
    if(!object || ObjectByIndex(object->Index)!=object)return {};
    auto* item=ObjectItemByIndex(object->Index);
    if(item && reflection::ItemSerial(item)<=0){
        // Let the engine allocate the weak serial; do not modify FUObjectItem.
        auto soft=SDK::UKismetSystemLibrary::Conv_ObjectToSoftObjectReference(object);
        (void)SDK::UKismetSystemLibrary::Conv_SoftObjectReferenceToObject(soft);
        soft.ObjectID.SubPathString.Free();item=ObjectItemByIndex(object->Index);
    }
    return item?reflection::WeakReference{object->Index,reflection::ItemSerial(item)}:reflection::WeakReference{};
}
bool NativeValueLive(const ScriptNativeValue& value) {
    return SDK::UObject::GObjects && value.generation==GameThreadDispatcher::Instance().WorldGeneration() &&
        std::chrono::steady_clock::now()-value.created<std::chrono::seconds(60) &&
        reflection::ResolveWeakReference(value.type,SDK::UObject::GObjects->Num(),ObjectItemByIndex) &&
        reflection::ResolveWeakReference(value.source,SDK::UObject::GObjects->Num(),ObjectItemByIndex);
}
std::string NativeValueToken(){unsigned char bytes[24]{};if(BCryptGenRandom(nullptr,bytes,sizeof(bytes),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0)throw std::runtime_error("native_value_rng_failed");std::string id;for(auto b:bytes){id+="0123456789abcdef"[b>>4];id+="0123456789abcdef"[b&15];}return id;}
std::string HoldNativeValue(SDK::UStruct* type,const std::uint8_t* address) {
    if(gNativeValueOwner.empty() || !gNativeValueSource)throw std::runtime_error("native_value_owner_required");
    const auto encode=[&](const std::string& id){return "{\"$ue_native\":\""+id+"\",\"type\":\""+JsonEscape(type->GetFullName())+"\"}";};
    for(const auto& exported:gNativeValueExports)if(exported.type==type && exported.address==address)return encode(exported.id);
    reflection::NativeStructOps427 ops;if(!OpaqueStructOps(type,&ops))throw std::runtime_error("native_value_struct_ops_unavailable");
    std::size_t own=0;for(auto it=gNativeValues.begin();it!=gNativeValues.end();){if(!NativeValueLive(*it->second))it=gNativeValues.erase(it);else{if(it->second->owner==gNativeValueOwner)++own;++it;}}
    if(own>=256 || gNativeValues.size()>=2048)throw std::runtime_error("native_value_limit_release_unused_values");
    auto value=std::make_unique<ScriptNativeValue>();value->owner=gNativeValueOwner;value->typeName=type->GetFullName();value->ops=ops;
    value->source=NativeValueWeak(gNativeValueSource);value->type=NativeValueWeak(type);
    if(value->source.serial<=0 || value->type.serial<=0)throw std::runtime_error("native_value_weak_identity_unavailable");
    value->generation=GameThreadDispatcher::Instance().WorldGeneration();value->created=std::chrono::steady_clock::now();
    value->data=UC::FMemory::Realloc(nullptr,ops.size,16);if(!value->data)throw std::bad_alloc();
    ops.Construct(value->data);value->constructed=true;if(!ops.Copy(value->data,address))throw std::runtime_error("native_value_copy_failed");
    const auto id=NativeValueToken();gNativeValueExports.push_back({type,address,id});gNativeValues.emplace(id,std::move(value));
    return encode(id);
}
void ClearNativeValues(const std::string& owner){std::erase_if(gNativeValues,[&](const auto& pair){return pair.second->owner==owner;});}
ScriptNativeValue* FindNativeValue(SDK::UStruct* type,const std::string& raw){
    auto it=gNativeValues.find(ExtractJsonString(raw,"$ue_native"));
    if(!type || it==gNativeValues.end() || gNativeValueOwner.empty() || it->second->owner!=gNativeValueOwner ||
        !NativeValueLive(*it->second) || it->second->typeName!=type->GetFullName())return nullptr;
    return it->second.get();
}
bool ReleaseNativeValueOwned(const std::string& id,const std::string& owner){
    auto it=gNativeValues.find(id);if(it==gNativeValues.end() || owner.empty() || it->second->owner!=owner)return false;
    gNativeValues.erase(it);return true;
}
