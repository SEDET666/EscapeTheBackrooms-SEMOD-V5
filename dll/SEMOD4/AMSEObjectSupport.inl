// Weak component identity and temporary mobility for AMSE transform restoration.
struct AMSEObjectId final {
    int index = -1;
    int serial = 0;
};



int AMSESerial(int index) {
    auto* objects = SDK::UObject::GObjects.GetTypedPtr();
    if (!objects || index < 0 || index >= objects->Num()) return 0;
    auto** chunks = objects->GetDecrytedObjPtr();
    const int chunk = index / SDK::TUObjectArray::ElementsPerChunk;
    if (!chunks || chunk >= objects->NumChunks || !chunks[chunk]) return 0;
    // UE 4.27 FUObjectItem: UObject*, Flags, ClusterRootIndex, SerialNumber.
    // Dumper8 labels these last fields Pad_8; don't use its FWeakObjectPtr::Get,
    // which ignores ObjectSerialNumber and can return a recycled object.
    int serial = 0;
    std::memcpy(&serial, reinterpret_cast<const char*>(&chunks[chunk][index %
        SDK::TUObjectArray::ElementsPerChunk]) + 16, sizeof(serial));
    return serial;
}

AMSEObjectId AMSEId(SDK::UObject* object) {
    if (!object) return {};
    int serial = AMSESerial(object->Index);
    if (!serial) {
        // UE allocates serials lazily when the FIRST weak reference is made.
        // Reading zero without allocating one cannot detect slot reuse.
        auto reference = SDK::UKismetSystemLibrary::Conv_ObjectToSoftObjectReference(object);
        serial = reference.WeakPtr.ObjectSerialNumber;
        reference.ObjectID.SubPathString.Free();
    }
    return {object->Index, serial};
}

SDK::UObject* AMSEResolve(AMSEObjectId id) {
    if (id.index < 0 || id.serial <= 0 || AMSESerial(id.index) != id.serial) return nullptr;
    auto* object = SDK::UObject::GObjects->GetByIndex(id.index);
    // A slot/serial remains valid during BeginDestroy. Do not invoke component
    // setters while its resources are being torn down, even if its owner lives.
    if (!object || object->Index != id.index ||
        (object->Flags & SDK::EObjectFlags::BeginDestroyed) ||
        (object->Flags & SDK::EObjectFlags::FinishDestroyed)) return nullptr;
    return object;
}

std::vector<SDK::USceneComponent*> AMSEComponentTree(SDK::USceneComponent* root) {
    std::vector<SDK::USceneComponent*> nodes{root};std::unordered_set<SDK::USceneComponent*> seen{root};
    for(std::size_t i=0;i<nodes.size();++i) {
        const auto& children=nodes[i]->AttachChildren;
        if(children.Num()<0 || children.Num()>256)throw std::runtime_error("amse_component_tree_limit_256");
        for(int j=0;j<children.Num();++j)if(children[j]&&seen.insert(children[j]).second){nodes.push_back(children[j]);if(nodes.size()>256)throw std::runtime_error("amse_component_tree_limit_256");}
    }
    return nodes;
}
struct AMSEMobilityScope final {
    std::vector<std::pair<AMSEObjectId,SDK::EComponentMobility>> saved;
    explicit AMSEMobilityScope(SDK::USceneComponent* root) {
        if(!root || root->Mobility==SDK::EComponentMobility::Movable)return;
        auto nodes=AMSEComponentTree(root);for(auto* c:nodes)saved.emplace_back(AMSEId(c),c->Mobility);
        for(auto it=saved.rbegin();it!=saved.rend();++it){auto* object=AMSEResolve(it->first);if(object&&object->IsA(SDK::USceneComponent::StaticClass()))static_cast<SDK::USceneComponent*>(object)->SetMobility(SDK::EComponentMobility::Movable);}
    }
    ~AMSEMobilityScope(){for(const auto& entry:saved){auto* object=AMSEResolve(entry.first);if(!object||!object->IsA(SDK::USceneComponent::StaticClass()))continue;auto* c=static_cast<SDK::USceneComponent*>(object);if(native::IsLiveActor(c->GetOwner(),ExecutionWorld())&&c->Mobility==SDK::EComponentMobility::Movable)c->SetMobility(entry.second);}}
};
