// Restore AMSE J records through the validated native property writer.
bool AMSEReservedReflectedProperty(const AMSEReflectedPropertySnapshot& value) {
    // These fields own object/component lifetime or have an existing canonical
    // AMSE state path. Direct writes could leave UE registration, physics or
    // attachment state stale. Their dedicated AMSE records restore those fields.
    static const std::unordered_set<std::string> names{
        "RootComponent","OwnedComponents","InstanceComponents","BlueprintCreatedComponents",
        "Owner","Instigator","Tags","bHidden","bReplicates","bReplicateMovement",
        "bCanBeDamaged","InitialLifeSpan","CustomTimeDilation","NetCullDistanceSquared",
        "NetUpdateFrequency","MinNetUpdateFrequency","NetPriority","InputPriority",
        "NetDormancy","SpawnCollisionHandlingMethod","RelativeLocation","RelativeRotation",
        "RelativeScale3D","AttachParent","AttachChildren","AttachSocketName",
        "ClientAttachedChildren","ComponentToWorld","bAbsoluteLocation","bAbsoluteRotation",
        "bAbsoluteScale","bVisible","bHiddenInGame","Mobility","ComponentTags",
        "bAutoActivate","bIsActive","bReplicates","PrimaryComponentTick","PrimaryActorTick"};
    return names.count(value.name)!=0;
}

bool ApplyAMSEReflectedProperty(SDK::UWorld* world, SDK::AActor* actor,
    const AMSEReflectedPropertySnapshot& value) {
    if(!world || !actor || !native::IsLiveActor(actor,world) ||
        value.name.empty() || value.type.empty() || value.ownerFullName.empty() ||
        value.name.size()>1024 || value.value.size()>(512u<<10) || value.arrayIndex<0 ||
        value.arrayIndex>65535 || AMSEReservedReflectedProperty(value)) return false;
    SDK::UObject* target=actor;
    if(!value.componentName.empty()) target=ResolveAMSESelfObject(actor,value.componentName);
    if(!target || !target->Class || (target->Flags & SDK::EObjectFlags::BeginDestroyed) ||
        (target->Flags & SDK::EObjectFlags::FinishDestroyed)) return false;
    std::string text=value.value;
    if(value.type=="ObjectProperty" || value.type=="ObjectPropertyBase" || value.type=="InterfaceProperty") {
        if(!text.empty() && text!="null" && text!="None") {
            if(text.front()=='\"')text=ReadString("{\"value\":"+text+"}","value");
            auto* reference=ResolveAMSEObjectReference(world,actor,text);
            if(!reference)return false;
            text=reference->GetFullName();
        }
    }
    const std::string request="{\"params\":{\"class_index\":"+std::to_string(target->Class->Index)+
        ",\"class_full_name\":\""+JsonEscape(target->Class->GetFullName())+"\",\"object_index\":"+
        std::to_string(target->Index)+",\"object_full_name\":\""+JsonEscape(target->GetFullName())+
        "\",\"owner_full_name\":\""+JsonEscape(value.ownerFullName)+"\",\"property_name\":\""+
        JsonEscape(value.name)+"\",\"array_index\":"+std::to_string(value.arrayIndex)+
        ",\"expected_type\":\""+JsonEscape(value.type)+"\",\"expected_display_type\":\""+
        JsonEscape(ReadString(value.schema,"display_type"))+"\",\"value\":\""+JsonEscape(text)+"\"}}";
    return DebugFunctionRegistry::Instance().WriteAMSEProperty(request).ok;
}
