// Included inside semod, after the reflection marshaler. Game-thread only.
// Do not write a render/physics field first and then call its setter: many UE
// setters early-out on equality, leaving the actual scene state unchanged.


bool WriteEditorBodyInstance(SDK::UPrimitiveComponent* c,const std::string& raw) {
    if(!c||raw.size()>32768)return false;
    auto number=[&](const char* key,double* value){return ParseDoubleValue(JsonRawToText(ExtractJsonRawValue(raw,key)),value)&&std::isfinite(*value);};
    double enabled=0,objectType=0,linear=0,angular=0,massScale=0,mass=0;bool gravity=false,ccd=false,overrideMass=false;
    const auto profile=ExtractJsonString(raw,"CollisionProfileName"),responses=ExtractJsonRawValue(raw,"CollisionResponses");int channels[32]{};
    if(!number("CollisionEnabled",&enabled)||std::floor(enabled)!=enabled||enabled<0||enabled>3||!number("ObjectType",&objectType)||std::floor(objectType)!=objectType||objectType<0||objectType>31||
       !number("LinearDamping",&linear)||linear<0||linear>1e8||!number("AngularDamping",&angular)||angular<0||angular>1e8||!number("MassScale",&massScale)||massScale<=0||massScale>1e8||
       !number("MassInKg",&mass)||mass<0||mass>1e8||!TryExtractJsonBool(raw,"EnableGravity",&gravity)||!TryExtractJsonBool(raw,"UseCCD",&ccd)||!TryExtractJsonBool(raw,"OverrideMass",&overrideMass)||
       (overrideMass&&mass<=0)||profile.empty()||profile.size()>256||responses.empty())return false;
    for(int i=0;i<32;++i){double response=0;if(!ParseDoubleValue(JsonRawToText(ExtractJsonRawValue(responses,"Channel"+std::to_string(i))),&response)||!std::isfinite(response)||response<0||response>2||std::floor(response)!=response)return false;channels[i]=static_cast<int>(response);}
    // All inputs are validated before a setter changes the physics scene.
    const SDK::FName bone{};
    if(c->GetCollisionProfileName().ToString()!=profile)c->SetCollisionProfileName(FNameFromUtf8Debug(profile),true);
    if(static_cast<int>(c->GetCollisionObjectType())!=objectType)c->SetCollisionObjectType(static_cast<SDK::ECollisionChannel>(static_cast<int>(objectType)));
    if(static_cast<int>(c->GetCollisionEnabled())!=enabled)c->SetCollisionEnabled(static_cast<SDK::ECollisionEnabled>(static_cast<int>(enabled)));
    for(int i=0;i<32;++i)if(static_cast<int>(c->GetCollisionResponseToChannel(static_cast<SDK::ECollisionChannel>(i)))!=channels[i])c->SetCollisionResponseToChannel(static_cast<SDK::ECollisionChannel>(i),static_cast<SDK::ECollisionResponse>(channels[i]));
    if(c->IsGravityEnabled()!=gravity)c->SetEnableGravity(gravity);
    if((c->BodyInstance.bUseCCD!=0)!=ccd)c->SetUseCCD(ccd,bone);
    if(c->GetLinearDamping()!=linear)c->SetLinearDamping(static_cast<float>(linear));
    if(c->GetAngularDamping()!=angular)c->SetAngularDamping(static_cast<float>(angular));
    if(c->GetMassScale(bone)!=massScale)c->SetMassScale(bone,static_cast<float>(massScale));
    if((c->BodyInstance.bOverrideMass!=0)!=overrideMass||c->BodyInstance.MassInKgOverride!=mass)c->SetMassOverrideInKg(bone,static_cast<float>(mass),overrideMass);
    return true;
}

struct EditorMobilityScope final {
    struct Saved {reflection::WeakReference identity;SDK::EComponentMobility mobility;};
    std::vector<Saved> saved;
    static SDK::USceneComponent* Resolve(reflection::WeakReference weak) {
        auto* object=reflection::ResolveWeakReference(weak,SDK::UObject::GObjects?SDK::UObject::GObjects->Num():0,ObjectItemByIndex);
        return object && !(object->Flags & SDK::EObjectFlags::BeginDestroyed) && !(object->Flags & SDK::EObjectFlags::FinishDestroyed) && object->IsA(SDK::USceneComponent::StaticClass())?static_cast<SDK::USceneComponent*>(object):nullptr;
    }
    explicit EditorMobilityScope(SDK::USceneComponent* component) {
        if(component->Mobility==SDK::EComponentMobility::Movable)return;
        std::vector<SDK::USceneComponent*> nodes{component};std::unordered_set<SDK::USceneComponent*> seen{component};
        for(std::size_t i=0;i<nodes.size();++i){const auto& children=nodes[i]->AttachChildren;if(children.Num()<0||children.Num()>256)throw std::runtime_error("amse_component_tree_limit_256");for(int j=0;j<children.Num();++j)if(children[j]&&seen.insert(children[j]).second){nodes.push_back(children[j]);if(nodes.size()>256)throw std::runtime_error("amse_component_tree_limit_256");}}
        for(auto* c:nodes){auto soft=SDK::UKismetSystemLibrary::Conv_ObjectToSoftObjectReference(c);reflection::WeakReference weak{soft.WeakPtr.ObjectIndex,soft.WeakPtr.ObjectSerialNumber};soft.ObjectID.SubPathString.Free();if(Resolve(weak)!=c)throw std::runtime_error("amse_component_expired");saved.push_back({weak,c->Mobility});}
        for(auto it=saved.rbegin();it!=saved.rend();++it)if(auto* c=Resolve(it->identity))c->SetMobility(SDK::EComponentMobility::Movable);
    }
    ~EditorMobilityScope(){for(const auto& entry:saved)if(auto* c=Resolve(entry.identity))if(c->Mobility==SDK::EComponentMobility::Movable)c->SetMobility(entry.mobility);}
};
bool WriteEditorPropertyValue(SDK::UObject* object, SDK::FProperty* property,
    int arrayIndex, const std::string& text) {
    if (!object || !property || !PropertyWritable(property, nullptr, true)) return false;
    if(EditorBodyInstanceProperty(property))return arrayIndex==0 && object->IsA(SDK::UPrimitiveComponent::StaticClass()) && WriteEditorBodyInstance(static_cast<SDK::UPrimitiveComponent*>(object),text);
    const auto name=property->Name.ToString(), type=PropertyTypeName(property);
    bool boolean=false; double numeric=0;
    if(type=="BoolProperty" && !ParseBoolValue(text,&boolean))return false;
    if(type=="EnumProperty" || IsNumericPropertyType(type)) {
        alignas(16) std::uint8_t checked[16]{};
        if(property->ElementSize>16 || !WriteNumericValue(property,checked,text) || !ParseDoubleValue(text,&numeric))return false;
        SDK::UEnum* e=type=="EnumProperty"?static_cast<SDK::FEnumProperty*>(property)->Enum:
            type=="ByteProperty"?static_cast<SDK::FByteProperty*>(property)->Enum:nullptr;
        if(e){bool found=false;for(int i=0;i<std::min(e->Names.Num(),4096);++i)if(e->Names[i].Second==numeric){found=true;break;}if(!found)return false;}
    }
    if(arrayIndex==0 && object->IsA(SDK::AActor::StaticClass()) && type=="BoolProperty" && name=="bTearOff") {
        auto* actor=static_cast<SDK::AActor*>(object);
        if(boolean) { actor->TearOff(); return true; }
        actor->bTearOff=0; return true;
    }
    if(arrayIndex==0 && object->IsA(SDK::UPrimitiveComponent::StaticClass())) {
        auto* c=static_cast<SDK::UPrimitiveComponent*>(object);
        if(type=="BoolProperty") {
            if(name=="CastShadow"){c->SetCastShadow(boolean);return true;}
            if(name=="bOnlyOwnerSee"){c->SetOnlyOwnerSee(boolean);return true;}
            if(name=="bOwnerNoSee"){c->SetOwnerNoSee(boolean);return true;}
            if(name=="bReceivesDecals"){c->SetReceivesDecals(boolean);return true;}
            if(name=="bRenderInMainPass"){c->SetRenderInMainPass(boolean);return true;}
            if(name=="bRenderCustomDepth"){c->SetRenderCustomDepth(boolean);return true;}
            if(name=="bGenerateOverlapEvents"){c->SetGenerateOverlapEvents(boolean);return true;}
        }
        if(type=="IntProperty" && name=="CustomDepthStencilValue"){if(numeric<0||numeric>255)return false;c->SetCustomDepthStencilValue(static_cast<int>(numeric));return true;}
        if(type=="IntProperty" && name=="TranslucencySortPriority"){c->SetTranslucentSortPriority(static_cast<int>(numeric));return true;}
        if(type=="FloatProperty" && name=="BoundsScale"){if(numeric<=0)return false;c->SetBoundsScale(static_cast<float>(numeric));return true;}
        if(type=="FloatProperty" && name=="LDMaxDrawDistance"){if(numeric<0)return false;c->SetCullDistance(static_cast<float>(numeric));return true;}
        if(type=="ArrayProperty" && name=="OverrideMaterials") {
            const auto raw=TrimAscii(text);const auto items=SplitJsonArrayRaw(raw,256);
            if(items.empty()&&raw!="[]")return false;
            std::vector<SDK::UMaterialInterface*> materials;
            for(const auto& item:items){auto* m=JsonRawIsNull(item)?nullptr:ResolveLoadedObjectReference(item,SDK::UMaterialInterface::StaticClass(),false);if(!m&&!JsonRawIsNull(item))return false;materials.push_back(static_cast<SDK::UMaterialInterface*>(m));}
            const auto old=c->GetNumMaterials();
            for(std::size_t i=0;i<materials.size();++i)c->SetMaterial(static_cast<int>(i),materials[i]);
            for(int i=static_cast<int>(materials.size());i<std::min(old,256);++i)c->SetMaterial(i,nullptr);
            return WritePropertyValue(object,property,arrayIndex,text,true);
        }
    }
    if(arrayIndex==0 && (type=="ObjectProperty"||type=="ObjectPropertyBase")) {
        const auto* p=static_cast<SDK::FObjectPropertyBase*>(property);
        auto* ref=JsonRawIsNull(text)?nullptr:ResolveLoadedObjectReference(text,p->PropertyClass,false);
        if(!ref&&!JsonRawIsNull(text))return false;
        if(name=="StaticMesh"&&object->IsA(SDK::UStaticMeshComponent::StaticClass()))
            {auto* c=static_cast<SDK::UStaticMeshComponent*>(object);if(c->StaticMesh==ref)return true;EditorMobilityScope movable(c);return c->SetStaticMesh(static_cast<SDK::UStaticMesh*>(ref));}
        if(name=="SkeletalMesh"&&object->IsA(SDK::USkinnedMeshComponent::StaticClass())){static_cast<SDK::USkinnedMeshComponent*>(object)->SetSkeletalMesh(static_cast<SDK::USkeletalMesh*>(ref),true);return true;}
        if(name=="DecalMaterial"&&object->IsA(SDK::UDecalComponent::StaticClass())){static_cast<SDK::UDecalComponent*>(object)->SetDecalMaterial(static_cast<SDK::UMaterialInterface*>(ref));return true;}
        if(name=="Sound"&&object->IsA(SDK::UAudioComponent::StaticClass())){static_cast<SDK::UAudioComponent*>(object)->SetSound(static_cast<SDK::USoundBase*>(ref));return true;}
        if(name=="LightFunctionMaterial"&&object->IsA(SDK::ULightComponent::StaticClass())){static_cast<SDK::ULightComponent*>(object)->SetLightFunctionMaterial(static_cast<SDK::UMaterialInterface*>(ref));return true;}
    }
    if(arrayIndex==0 && object->IsA(SDK::ULightComponent::StaticClass())) {
        auto* c=static_cast<SDK::ULightComponent*>(object);
        if(type=="BoolProperty" && name=="CastShadows"){c->SetCastShadows(boolean);return true;}
        if(type=="BoolProperty" && name=="bUseTemperature"){c->SetUseTemperature(boolean);return true;}
        if(type=="StructProperty" && name=="LightColor" &&
            static_cast<SDK::FStructProperty*>(property)->Struct &&
            static_cast<SDK::FStructProperty*>(property)->Struct->GetName()=="Color" && property->ElementSize==sizeof(SDK::FColor)) {
            SDK::FColor color{};
            if(!WritePersistentStructuredValue(property,reinterpret_cast<std::uint8_t*>(&color),text))return false;
            c->SetLightColor(SDK::FLinearColor{color.R/255.f,color.G/255.f,color.B/255.f,color.A/255.f},true);
            return true;
        }
        if(type=="FloatProperty") {
            const auto v=static_cast<float>(numeric);
            if(name=="Intensity"){c->SetIntensity(v);return true;}
            if(name=="IndirectLightingIntensity"){c->SetIndirectLightingIntensity(v);return true;}
            if(name=="VolumetricScatteringIntensity"){c->SetVolumetricScatteringIntensity(v);return true;}
            if(name=="Temperature"){if(v<1)return false;c->SetTemperature(v);return true;}
            if(name=="LightFunctionFadeDistance"){c->SetLightFunctionFadeDistance(v);return true;}
            if(name=="LightFunctionDisabledBrightness"){c->SetLightFunctionDisabledBrightness(v);return true;}
            if(name=="BloomScale"){c->SetBloomScale(v);return true;}
            if(name=="BloomThreshold"){c->SetBloomThreshold(v);return true;}
            if(name=="BloomMaxBrightness"){c->SetBloomMaxBrightness(v);return true;}
        }
    }
    if(arrayIndex==0 && object->IsA(SDK::UCameraComponent::StaticClass())) {
        auto* c=static_cast<SDK::UCameraComponent*>(object);
        if(type=="BoolProperty" && name=="bConstrainAspectRatio"){c->SetConstraintAspectRatio(boolean);return true;}
        if(type=="ByteProperty" && name=="ProjectionMode"){if(numeric<0||numeric>1)return false;c->SetProjectionMode(static_cast<SDK::ECameraProjectionMode>(static_cast<int>(numeric)));return true;}
    }
    if(arrayIndex==0 && object->IsA(SDK::ULocalLightComponent::StaticClass()) && type=="EnumProperty" && name=="IntensityUnits") {
        static_cast<SDK::ULocalLightComponent*>(object)->SetIntensityUnits(static_cast<SDK::ELightUnits>(static_cast<int>(numeric)));return true;
    }
    if(arrayIndex==0 && object->IsA(SDK::UPointLightComponent::StaticClass()) && type=="FloatProperty" && name=="LightFalloffExponent") {
        if(numeric<0)return false;static_cast<SDK::UPointLightComponent*>(object)->SetLightFalloffExponent(static_cast<float>(numeric));return true;
    }
    if(arrayIndex==0 && type=="FloatProperty") {
        const auto v=static_cast<float>(numeric);
        if(object->IsA(SDK::ULocalLightComponent::StaticClass())&&name=="AttenuationRadius"){if(v<0)return false;static_cast<SDK::ULocalLightComponent*>(object)->SetAttenuationRadius(v);return true;}
        if(object->IsA(SDK::USpotLightComponent::StaticClass())){auto* c=static_cast<SDK::USpotLightComponent*>(object);if(name=="InnerConeAngle"){if(v<0||v>=90)return false;c->SetInnerConeAngle(v);return true;}if(name=="OuterConeAngle"){if(v<0||v>=90)return false;c->SetOuterConeAngle(v);return true;}}
        if(object->IsA(SDK::UCameraComponent::StaticClass())) {
            auto* c=static_cast<SDK::UCameraComponent*>(object);
            if(name=="FieldOfView"){if(v<=0||v>=180)return false;c->SetFieldOfView(v);return true;}
            if(name=="AspectRatio"){if(v<=0)return false;c->SetAspectRatio(v);return true;}
            if(name=="OrthoWidth"){if(v<=0)return false;c->SetOrthoWidth(v);return true;}
            if(name=="OrthoNearClipPlane"){c->SetOrthoNearClipPlane(v);return true;}
            if(name=="OrthoFarClipPlane"){c->SetOrthoFarClipPlane(v);return true;}
        }
        if(object->IsA(SDK::UAudioComponent::StaticClass())){auto* c=static_cast<SDK::UAudioComponent*>(object);if(name=="VolumeMultiplier"){if(v<0)return false;c->SetVolumeMultiplier(v);return true;}if(name=="PitchMultiplier"){if(v<=0)return false;c->SetPitchMultiplier(v);return true;}}
    }
    if(!WritePropertyValue(object,property,arrayIndex,text,true))return false;
    // Reflected rendering flags without a public setter still need a render
    // state invalidation; both visibility changes occur within this game tick.
    if(object->IsA(SDK::USceneComponent::StaticClass())) {
        auto* c=static_cast<SDK::USceneComponent*>(object);const bool visible=c->IsVisible();
        c->SetVisibility(!visible,false);c->SetVisibility(visible,false);
    }
    return true;
}
