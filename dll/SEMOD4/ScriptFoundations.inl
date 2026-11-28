// Included by DebugFunctionRegistry.cpp. All entry points run in the existing
// game-thread dispatcher; only copied JSON values cross the IPC boundary.
namespace {
std::string FoundationToken() {
    unsigned char bytes[24]{};
    if(BCryptGenRandom(nullptr,bytes,sizeof(bytes),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0)
        throw std::runtime_error("script_token_rng_failed");
    const char* hex="0123456789abcdef";std::string value;
    for(auto b:bytes){value+=hex[b>>4];value+=hex[b&15];}return value;
}
bool FoundationPath(const std::string& path) {
    return path.size()>1 && path.size()<=2048 && path[0]=='/' && path.find("..") == std::string::npos &&
        path.find_first_of("\\\r\n\t\"'")==std::string::npos;
}
std::string UnwrapAssetTag(std::string text) {
    auto quote=text.find('\'');
    if(quote!=std::string::npos && text.back()=='\'')text=text.substr(quote+1,text.size()-quote-2);
    return text;
}
SDK::FName FoundationName(const std::string& name) {
    auto wide=Utf8ToWideDebug(name);return SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(wide.c_str()));
}
SDK::UClass* FoundationLoadedClass(const std::string& path) {
    if(path.empty())return nullptr;
    auto wide=Utf8ToWideDebug(path);
    auto value=SDK::UKismetSystemLibrary::MakeSoftClassPath(SDK::FString(wide.c_str()));
    SDK::TSoftClassPtr<SDK::UClass> soft{};soft.ObjectID.AssetPathName=value.AssetPathName;
    soft.ObjectID.SubPathString=value.SubPathString;
    // Resolve the engine's loaded-object hash; never scan all GObjects per asset.
    auto* result=SDK::UKismetSystemLibrary::Conv_SoftClassReferenceToClass(soft).Get();
    value.SubPathString.Free();return result;
}
std::string FoundationTag(const SDK::FAssetData& data,const char* name) {
    SDK::FString text;
    if(!SDK::UAssetRegistryHelpers::GetTagValue(data,FoundationName(name),&text))return {};
    auto result=UnwrapAssetTag(text.ToString());text.Free();return result;
}
bool FoundationAssetOps(reflection::NativeStructOps427* ops) {
    auto* function=FindFunctionInClassHierarchyByFullName(SDK::IAssetRegistry::StaticClass(),
        "Function AssetRegistry.AssetRegistry.GetAssetsByPath");
    if(!function)return false;
    for(auto* field=function->ChildProperties;field;field=field->Next){
        auto* property=static_cast<SDK::FProperty*>(field);
        if(property->Name.ToString()!="OutAssetData" || PropertyTypeName(property)!="ArrayProperty")continue;
        auto* inner=static_cast<SDK::FArrayProperty*>(property)->InnerProperty;
        if(!inner || PropertyTypeName(inner)!="StructProperty")return false;
        auto* type=static_cast<SDK::FStructProperty*>(inner)->Struct;
        return type && type->GetFullName()=="ScriptStruct CoreUObject.AssetData" &&
            type->Size==sizeof(SDK::FAssetData) && ValidatedNativeStructOps(type,ops,false);
    }
    return false;
}
struct FoundationAssetJob {
    std::string owner,path;bool recursive=false,done=false;std::size_t directory=0,index=0;
    std::vector<std::string> directories,rows;std::unordered_set<std::string> seen;
    SDK::TArray<SDK::FAssetData> current{};bool directoryReady=false;std::size_t bytes=0;
    reflection::NativeStructOps427 ops;
    void ClearCurrent(){for(auto& asset:current)ops.Destroy(&asset);current.Free();current={};}
    ~FoundationAssetJob(){ClearCurrent();}
};
struct FoundationLoadJob {
    std::string owner,path;bool isClass=false;SDK::TSoftObjectPtr<SDK::UObject> soft{};
    SDK::TSoftClassPtr<SDK::UClass> classSoft{};std::uint64_t generation=0;
    std::chrono::steady_clock::time_point started;
    ~FoundationLoadJob(){soft.ObjectID.SubPathString.Free();classSoft.ObjectID.SubPathString.Free();}
};
struct FoundationBatchJob {
    std::string owner;std::uint64_t generation=0;std::vector<std::string> operations;
    std::size_t cursor=0;
};
std::unordered_map<std::string,std::unique_ptr<FoundationAssetJob>> gFoundationAssets;
std::unordered_map<std::string,std::unique_ptr<FoundationLoadJob>> gFoundationLoads;
std::unordered_map<std::string,FoundationBatchJob> gFoundationBatches;
std::size_t FoundationOwnerJobs(const std::string& owner) {
    std::size_t count=0;
    for(auto& [_,j]:gFoundationAssets)if(j->owner==owner)++count;
    for(auto& [_,j]:gFoundationLoads)if(j->owner==owner)++count;
    for(auto& [_,j]:gFoundationBatches)if(j.owner==owner)++count;
    return count;
}
std::string FoundationObjectJson(SDK::UObject* object) {
    if(!object || ObjectByIndex(object->Index)!=object)return "null";
    const auto weak=NativeValueWeak(object);
    if(weak.serial<=0)throw std::runtime_error("object_weak_identity_unavailable");
    return "{\"object_index\":"+std::to_string(object->Index)+",\"full_name\":\""+JsonEscape(object->GetFullName())+
        "\",\"object_serial\":"+std::to_string(weak.serial)+",\"world_generation\":\""+
        std::to_string(GameThreadDispatcher::Instance().WorldGeneration())+"\",\"class_index\":"+
        std::to_string(object->Class->Index)+",\"class_full_name\":\""+JsonEscape(object->Class->GetFullName())+"\"}";
}
void ReleaseFoundationOwner(const std::string& owner) {
    ReleasePhysicsOwner(owner);ReleaseResourceOwner(owner);
    ClearNativeValues(owner);
    std::erase_if(gFoundationAssets,[&](const auto& e){return e.second->owner==owner;});
    std::erase_if(gFoundationLoads,[&](const auto& e){return e.second->owner==owner;});
    std::erase_if(gFoundationBatches,[&](const auto& e){return e.second.owner==owner;});
}
}

GameTaskResult DebugFunctionRegistry::Foundation(const std::string& command,const std::string& request) noexcept {
    try {
        auto owner=ExtractJsonString(request,"_secmd_owner");
        if(owner.empty() || owner.size()>128 || IsScriptOwnerCancelled(owner))return Fail("script_owner_required_or_cancelled");

        auto id=ExtractJsonString(request,"id");
        if(command=="secommand.value.release"){
            if(!ReleaseNativeValueOwned(id,owner))return Fail("native_value_not_owned");
            return Ok("\"released\":true");
        }
        if(!SDK::UObject::GObjects)return Fail("gobjects_not_ready");
        if(command=="secommand.resource.begin") {
            const auto path=ExtractJsonString(request,"path");
            if(!FoundationPath(path))return Fail("asset_directory_invalid");
            bool recursive=true;TryExtractJsonBool(request,"recursive",&recursive);
            if(FoundationOwnerJobs(owner)>=8 || gFoundationAssets.size()>=32)return Fail("script_resource_job_limit");
            id=FoundationToken();auto job=std::make_unique<FoundationAssetJob>();job->owner=owner;job->path=path;
            // FAssetData owns hidden shared tags and chunk arrays. Validate its
            // real engine destructor before requesting a single allocation.
            if(!FoundationAssetOps(&job->ops))return Fail("asset_data_native_ops_unavailable");
            job->recursive=recursive;job->directories.push_back(path);gFoundationAssets.emplace(id,std::move(job));
            return Ok("\"id\":\""+id+"\"");
        }
        if(command=="secommand.resource.cancel") {
            auto it=gFoundationAssets.find(id);if(it==gFoundationAssets.end() || it->second->owner!=owner)return Fail("asset_job_not_owned");
            gFoundationAssets.erase(it);return Ok();
        }
        if(command=="secommand.resource.page") {
            auto it=gFoundationAssets.find(id);if(it==gFoundationAssets.end() || it->second->owner!=owner)return Fail("asset_job_not_owned");
            auto& job=*it->second;std::int32_t cursor=0,limit=128;
            TryExtractJsonInt32(request,"cursor",&cursor);TryExtractJsonInt32(request,"limit",&limit);
            if(cursor<0 || static_cast<std::size_t>(cursor)>job.rows.size() || limit<1 || limit>256)return Fail("asset_page_invalid");
            auto ref=SDK::UAssetRegistryHelpers::GetAssetRegistry();auto* object=ref.GetObjectRef();
            SDK::FScriptInterface validated{};
            if(!object || !MakeScriptInterface(object,SDK::IAssetRegistry::StaticClass(),&validated))return Fail("asset_registry_interface_unavailable");
            // Generated IAssetRegistry wrappers call ProcessEvent on UObject.
            // Native interface subobject pointers must never be passed here.
            auto* registry=reinterpret_cast<SDK::IAssetRegistry*>(validated.ObjectPointer);
            const bool loading=registry->IsLoadingAssets();
            const auto started=std::chrono::steady_clock::now();std::size_t steps=0;
            while(!loading && !job.done && job.rows.size()<static_cast<std::size_t>(cursor+limit)) {
                if(job.directory>=job.directories.size()){job.done=true;break;}
                if(!job.directoryReady) {
                    const auto dir=job.directories[job.directory];
                    if(job.recursive) {
                        auto wide=Utf8ToWideDebug(dir);SDK::TArray<SDK::FString> sub{};
                        registry->GetSubPaths(SDK::FString(wide.c_str()),&sub,false);
                        for(auto& v:sub){auto path=v.ToString();if(FoundationPath(path) && path.rfind(dir+"/",0)==0 &&
                            std::find(job.directories.begin(),job.directories.end(),path)==job.directories.end())job.directories.push_back(path);v.Free();}
                        sub.Free();
                        if(job.directories.size()>65536)return Fail("asset_directory_limit");
                    }
                    registry->GetAssetsByPath(FoundationName(dir),&job.current,false,false);job.directoryReady=true;job.index=0;
                }
                if(job.index>=static_cast<std::size_t>(job.current.Num())){
                    job.ClearCurrent();++job.directory;job.directoryReady=false;
                }else {
                    const auto& a=job.current[static_cast<int>(job.index++)];auto path=a.ObjectPath.GetRawString();
                    if(job.seen.insert(path).second){
                        auto generated=FoundationTag(a,"GeneratedClass");auto* type=FoundationLoadedClass(generated);
                        auto* loaded=SDK::UAssetRegistryHelpers::IsAssetLoaded(a)?SDK::UAssetRegistryHelpers::GetAsset(a):nullptr;
                        std::string cdoId="null";
                        if(type && type->DefaultObject){auto* prop=FindPropertyInSelectedClass(type,{},"ID");std::string value;
                            if(prop && ReadPropertyValue(type->DefaultObject,prop,0,&value))cdoId="\""+JsonEscape(value)+"\"";}
                        auto row="{\"package_path\":\""+JsonEscape(a.PackagePath.GetRawString())+"\",\"package_name\":\""+JsonEscape(a.PackageName.GetRawString())+
                            "\",\"object_path\":\""+JsonEscape(path)+"\",\"name\":\""+JsonEscape(a.AssetName.ToString())+
                            "\",\"asset_class\":\""+JsonEscape(a.AssetClass.ToString())+"\",\"generated_class\":\""+JsonEscape(generated)+
                            "\",\"parent_class\":\""+JsonEscape(FoundationTag(a,"ParentClass"))+"\",\"native_parent_class\":\""+JsonEscape(FoundationTag(a,"NativeParentClass"))+
                            "\",\"loaded\":"+(loaded?"true":"false")+",\"class_loaded\":"+(type?"true":"false")+",\"cdo_id\":"+cdoId+"}";
                        job.bytes+=row.size();job.rows.push_back(std::move(row));
                        if(job.rows.size()>1000000 || job.bytes>(64u<<20))return Fail("asset_snapshot_limit");
                    }
                }
                if(++steps>=256 || std::chrono::steady_clock::now()-started>=std::chrono::microseconds(1000))break;
            }
            std::ostringstream out;out<<"\"id\":\""<<id<<"\",\"assets\":[";
            auto next=std::min(job.rows.size(),static_cast<std::size_t>(cursor+limit));
            for(auto i=static_cast<std::size_t>(cursor);i<next;++i){if(i!=cursor)out<<',';out<<job.rows[i];}
            out<<"],\"cursor\":"<<next<<",\"done\":"<<(job.done && next==job.rows.size()?"true":"false")
               <<",\"discovered\":"<<job.rows.size()<<",\"directories_visited\":"<<job.directory<<",\"directories_discovered\":"<<job.directories.size()<<",\"registry_loading\":"<<(loading?"true":"false");
            return Ok(out.str());
        }
        if(command=="secommand.asset.begin") {
            auto path=ExtractJsonString(request,"path");bool isClass=false;TryExtractJsonBool(request,"is_class",&isClass);
            if(!FoundationPath(path) || path.find('.')==std::string::npos)return Fail("asset_path_invalid");
            // A retired level-script class must not resurrect an otherwise empty
            // map package. Current-world classes can still be resolved normally.
            if(isClass && runtime_catalog::IsWorldPackageClassPath(path) && !FoundationLoadedClass(path))
                return Fail("map_class_requires_current_world");
            auto* world=world::CurrentGameWorld();if(!world)return Fail("world_context_not_ready");
            if(FoundationOwnerJobs(owner)>=8 || gFoundationLoads.size()>=64)return Fail("script_resource_job_limit");
            auto job=std::make_unique<FoundationLoadJob>();job->owner=owner;job->path=path;job->isClass=isClass;
            job->generation=GameThreadDispatcher::Instance().WorldGeneration();job->started=std::chrono::steady_clock::now();
            SDK::FLatentActionInfo info{};info.Linkage=-1;static int uuid=1900000000;info.UUID=++uuid;
            info.CallbackTarget=world->OwningGameInstance?static_cast<SDK::UObject*>(world->OwningGameInstance):world;
            auto wide=Utf8ToWideDebug(path);
            if(isClass){auto soft=SDK::UKismetSystemLibrary::MakeSoftClassPath(SDK::FString(wide.c_str()));job->classSoft.ObjectID.AssetPathName=soft.AssetPathName;job->classSoft.ObjectID.SubPathString=soft.SubPathString;
                SDK::UKismetSystemLibrary::LoadAssetClass(world,job->classSoft,{},info);
            }else {auto soft=SDK::UKismetSystemLibrary::MakeSoftObjectPath(SDK::FString(wide.c_str()));job->soft.ObjectID.AssetPathName=soft.AssetPathName;job->soft.ObjectID.SubPathString=soft.SubPathString;
                SDK::UKismetSystemLibrary::LoadAsset(world,job->soft,{},info);}
            id=FoundationToken();gFoundationLoads.emplace(id,std::move(job));return Ok("\"id\":\""+id+"\"");
        }
        if(command=="secommand.asset.poll" || command=="secommand.asset.cancel") {
            auto it=gFoundationLoads.find(id);if(it==gFoundationLoads.end() || it->second->owner!=owner)return Fail("asset_load_not_owned");
            auto& job=*it->second;
            if(command=="secommand.asset.cancel"){gFoundationLoads.erase(it);return Ok();}
            if(job.generation!=GameThreadDispatcher::Instance().WorldGeneration()){gFoundationLoads.erase(it);return Fail("asset_world_changed");}
            SDK::UObject* value=job.isClass?static_cast<SDK::UObject*>(SDK::UKismetSystemLibrary::Conv_SoftClassReferenceToClass(job.classSoft).Get()):SDK::UKismetSystemLibrary::Conv_SoftObjectReferenceToObject(job.soft);
            if(value){auto encoded=FoundationObjectJson(value);gFoundationLoads.erase(it);return Ok("\"done\":true,\"object\":"+encoded);}
            if(std::chrono::steady_clock::now()-job.started>std::chrono::seconds(30)){gFoundationLoads.erase(it);return Fail("asset_load_timeout");}
            return Ok("\"done\":false");
        }
        if(command=="secommand.batch.begin") {
            auto raw=ExtractJsonRawValue(request,"operations");auto ops=SplitJsonArrayRaw(raw,1025);
            if(ops.empty() || ops.size()>1024 || raw.size()>(2u<<20))return Fail("batch_operations_invalid");
            if(FoundationOwnerJobs(owner)>=8 || gFoundationBatches.size()>=64)return Fail("script_resource_job_limit");
            FoundationBatchJob job;job.owner=owner;job.generation=GameThreadDispatcher::Instance().WorldGeneration();job.operations=std::move(ops);
            id=FoundationToken();gFoundationBatches.emplace(id,std::move(job));return Ok("\"id\":\""+id+"\"");
        }
        if(command=="secommand.batch.poll" || command=="secommand.batch.cancel") {
            auto it=gFoundationBatches.find(id);if(it==gFoundationBatches.end() || it->second.owner!=owner)return Fail("batch_not_owned");
            if(command=="secommand.batch.cancel"){gFoundationBatches.erase(it);return Ok();}
            auto& job=it->second;auto generation=GameThreadDispatcher::Instance().WorldGeneration();
            if(generation!=job.generation){gFoundationBatches.erase(it);return Fail("batch_world_changed");}
            const auto start=std::chrono::steady_clock::now();std::ostringstream out;out<<"\"results\":[";std::size_t steps=0;
            while(job.cursor<job.operations.size() && steps<32) {
                if(!GameThreadDispatcher::Instance().TryAcquireScriptExecution(owner))break;
                const auto& op=job.operations[job.cursor];auto target=ExtractJsonRawValue(op,"target");
                std::int32_t index=-1,serial=0;TryExtractJsonInt32(target,"object_index",&index);TryExtractJsonInt32(target,"object_serial",&serial);
                auto expectedGeneration=ExtractJsonString(target,"world_generation");auto fullname=ExtractJsonString(target,"full_name");
                auto* object=reflection::ResolveWeakReference({index,serial},SDK::UObject::GObjects->Num(),ObjectItemByIndex);
                GameTaskResult result=Fail("batch_stale_object");
                if(object && ObjectByIndex(index)==object && !fullname.empty() && object->GetFullName()==fullname && expectedGeneration==std::to_string(generation)){
                    const auto kind=ExtractJsonString(op,"kind");std::string inner;
                    auto base="\"class_index\":"+std::to_string(object->Class->Index)+",\"class_full_name\":\""+JsonEscape(object->Class->GetFullName())+
                        "\",\"object_index\":"+std::to_string(index)+",\"object_full_name\":\""+JsonEscape(fullname)+"\"";
                    if(kind=="invoke"){
                        auto fn=ExtractJsonString(op,"function");auto args=ExtractJsonRawValue(op,"args");if(args.empty())args="{}";
                        inner="{\"_secmd_owner\":\""+JsonEscape(owner)+"\",\"params\":{"+base+",\"function_index\":-1,\"function_full_name\":\""+JsonEscape(fn)+"\",\"args\":"+args+"}}";
                        result=InvokeFunction(inner);
                    }else if(kind=="write"){
                        auto property=ExtractJsonString(op,"property");auto value=ExtractJsonRawValue(op,"value");
                        inner="{\"_secmd_owner\":\""+JsonEscape(owner)+"\",\"params\":{"+base+",\"property_name\":\""+JsonEscape(property)+"\",\"value\":\""+JsonEscape(value)+"\"}}";
                        result=WriteProperty(inner);
                    }else result=Fail("batch_operation_unsupported");
                }
                if(steps++)out<<',';out<<"{\"index\":"<<job.cursor<<",\"ok\":"<<(result.ok?"true":"false")<<",\"error\":\""<<JsonEscape(result.error)<<"\",\"result\":"<<(result.ok?result.dataJson:"null")<<'}';++job.cursor;
                // Budget is checked between indivisible engine calls. A single
                // game function may itself take longer and cannot be preempted.
                if(std::chrono::steady_clock::now()-start>=std::chrono::microseconds(1000))break;
            }
            bool done=job.cursor==job.operations.size();out<<"],\"cursor\":"<<job.cursor<<",\"done\":"<<(done?"true":"false");
            if(done)gFoundationBatches.erase(it);return Ok(out.str());
        }
        return Fail("script_foundation_command_unknown");
    } catch(const std::exception& e){return Fail(e.what());}catch(...){return Fail("script_foundation_failed");}
}
