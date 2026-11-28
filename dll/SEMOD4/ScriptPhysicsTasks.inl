// A pair of engine-registered UActorComponent primary ticks, with fixed
// TG_PrePhysics / TG_PostPhysics groups. No UI timer, ProcessEvent tick anchor,
// pattern scan or user-supplied native address is used as a phase source.
namespace {
static_assert(sizeof(SDK::FTickFunction)==0x28 && sizeof(SDK::FActorComponentTickFunction)==0x30);
static_assert(offsetof(SDK::UActorComponent,PrimaryComponentTick)==0x30);
// UE4.27.2 EngineBaseTypes.h FInternalData prefix (Win64/MSVC).
// Flags=0, actual groups=1/2, visited=4, queued=8, TaskPointer=0x10.
struct PhysicsSchedule427 {
    unsigned char flags=0,start=0,end=0,pad=0;
    std::uint32_t visited=0,queued=0,padC=0;void* pending=nullptr;
};
static_assert(sizeof(PhysicsSchedule427)==0x18 && offsetof(PhysicsSchedule427,queued)==8 && offsetof(PhysicsSchedule427,pending)==0x10);
struct PhysicsScheduleSnapshot {
    PhysicsSchedule427 data{};void* internal=nullptr;void* target=nullptr;
    unsigned char configured=0,end=0,flags=0,state=0;float interval=0;bool valid=false;
};
bool PhysicsReadable(const void* pointer,std::size_t bytes){
    MEMORY_BASIC_INFORMATION page{};
    if(!pointer || !VirtualQuery(pointer,&page,sizeof(page)) || page.State!=MEM_COMMIT || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
    const auto first=reinterpret_cast<std::uintptr_t>(pointer),end=reinterpret_cast<std::uintptr_t>(page.BaseAddress)+page.RegionSize;
    return first<=end && bytes<=end-first;
}
bool PhysicsReadSchedule(const void* tick,PhysicsScheduleSnapshot* result) noexcept {
    __try {
        if(!result || !PhysicsReadable(tick,0x30))return false;
        PhysicsScheduleSnapshot row{};auto* bytes=static_cast<const unsigned char*>(tick);
        row.configured=bytes[8];row.end=bytes[9];row.flags=bytes[0xA];row.state=bytes[0xB];
        std::memcpy(&row.interval,bytes+0xC,4);std::memcpy(&row.internal,bytes+0x20,8);std::memcpy(&row.target,bytes+0x28,8);
        *result=row;
        if(!row.internal || reinterpret_cast<std::uintptr_t>(row.internal)%8 || !PhysicsReadable(row.internal,sizeof(row.data)))return false;
        std::memcpy(&row.data,row.internal,sizeof(row.data));row.valid=true;*result=row;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
struct PhysicsScriptTask {
    std::string id,owner,error,lastOutput="null",ownerLease;
    std::shared_ptr<ScriptHookProgram> program,cleanup;
    std::vector<std::string> cleanupLeases;bool cleaned=false,cleaning=false;
    reflection::WeakReference actor,ticks[2];std::uint64_t generation=0,frames=0;
    void** originalVtables[2]{};std::array<void*,5> tables[2]{};
    std::uint32_t operations=64,used=0,budgetUs=500;
    enum State {Registering,Waiting,Running,Stopped} state=Registering;
    bool active=true,inside=false,preReserved=false,observed=false,activated=false,removeRequested=false,disposed=false,stopping=false;
    bool seen[2]{},diagnosed[2]{};unsigned tickDepth=0;std::uint32_t observedFrame=0,activationFrame=0,preFrame=0,lastFrame[2]{};
    void* internal[2]{};PhysicsScheduleSnapshot schedule[2]{};int lastPhase=-1;
    std::deque<std::string> messages;
};
std::unordered_map<std::string,std::shared_ptr<PhysicsScriptTask>> gPhysicsScriptTasks;
std::unordered_map<void*,std::pair<PhysicsScriptTask*,int>> gPhysicsTickBindings;
std::unordered_set<std::string> gPhysicsDeferredOwners;
std::unordered_map<std::string,std::string> gPhysicsDeferredLeases;
std::atomic<bool> gPhysicsWrongThread{false};
const char* PhysicsStateName(const PhysicsScriptTask& task){
    switch(task.state){case PhysicsScriptTask::Registering:return "registering";case PhysicsScriptTask::Waiting:return "waiting_first_complete_frame";case PhysicsScriptTask::Running:return "running";default:return "stopped";}
}
std::string PhysicsScheduleJson(const PhysicsScriptTask& task){
    std::ostringstream out;
    out<<"\"state\":\""<<PhysicsStateName(task)<<"\",\"registration_frame\":";
    if(task.observed)out<<task.observedFrame;else out<<"null";
    out<<",\"activation_frame\":";if(task.activated)out<<task.activationFrame;else out<<"null";
    out<<",\"pre_frame\":";if(task.preReserved)out<<task.preFrame;else out<<"null";
    out<<",\"cleanup_pending\":"<<(!task.active&&!task.disposed?"true":"false")<<",\"world_generation\":\""<<task.generation<<"\",\"schedule\":[";
    for(int phase=0;phase<2;++phase){if(phase)out<<',';const auto& row=task.schedule[phase];
        out<<"{\"phase\":\""<<(phase?"post_physics":"pre_physics")<<"\",\"internal_valid\":"<<(row.valid?"true":"false")
           <<",\"configured_tick_group\":"<<unsigned(row.configured)<<",\"configured_end_tick_group\":"<<unsigned(row.end)
           <<",\"actual_start\":"<<unsigned(row.data.start)<<",\"actual_end\":"<<unsigned(row.data.end)<<",\"queue_frame\":"<<row.data.queued
           <<",\"visited_frame\":"<<row.data.visited<<",\"registered\":"<<((row.data.flags&1)?"true":"false")<<'}';}
    return out.str()+"]";
}
void PhysicsDiagnostic(PhysicsScriptTask& task,const char* reason){
    const auto details=PhysicsScheduleJson(task);
    LogInfo("[SECOMMAND Physics] task=%s owner=%s phase=%d frames=%llu reason=%s %s",task.id.c_str(),task.owner.c_str(),task.lastPhase,static_cast<unsigned long long>(task.frames),reason,details.c_str());
}
std::atomic<unsigned> gPhysicsRuntimeCount{0};
std::unordered_map<std::string,std::string> gRuntimeFailures;
std::unordered_map<std::string,std::uint64_t> gRuntimeFailureGenerations;
// A hard aggregate CPU bound for ALL registered tasks, in addition to each
// callback's watchdog and the original weighted calls_per_second timeline.
// This is a safety ceiling, not another user-selectable execution rate.
struct PhysicsAggregateBudget {
    static constexpr std::int64_t WindowNs=16000000,MaximumNs=6000000;
    std::int64_t windowStart=0,used=0;
    std::int64_t Remaining(std::int64_t now){
        if(!windowStart || now<windowStart || now-windowStart>=WindowNs){windowStart=now;used=0;}
        return std::max<std::int64_t>(0,MaximumNs-used);
    }
    void Charge(std::int64_t elapsed){used=std::min(MaximumNs,used+std::max<std::int64_t>(0,elapsed));}
};
PhysicsAggregateBudget gPhysicsAggregateBudget;
std::int64_t PhysicsClockNs(){return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
std::string RuntimeFailure(const std::string& owner){auto it=gRuntimeFailures.find(owner);return it==gRuntimeFailures.end()?std::string{}:it->second;}
std::string PhysicsCleanupOperation(void* state,const std::string& request){
    auto& task=*static_cast<PhysicsScriptTask*>(state);
    if(!task.cleaning || ++task.used>64)return ResourceReply(Fail("physics_cleanup_operation_budget"));
    if(ExtractJsonString(request,"operation")!="restore")return ResourceReply(Fail("physics_cleanup_only_restore_allowed"));
    const auto id=ResourceId(ExtractJsonRawValue(request,"target"));
    if(std::find(task.cleanupLeases.begin(),task.cleanupLeases.end(),id)==task.cleanupLeases.end())return ResourceReply(Fail("physics_cleanup_lease_not_declared"));
    const auto found=gScriptResources.find(id);
    if(found==gScriptResources.end() || found->second.owner!=task.owner)return ResourceReply(Fail("physics_cleanup_lease_not_owned"));
    return ResourceReply(ResourceRestore(found->second)?Ok():Fail("physics_cleanup_restore_layout_changed"));
}
bool PhysicsEngineImage(const void* address,std::size_t size,bool executable=false){
    MEMORY_BASIC_INFORMATION page{};
    if(!address || !VirtualQuery(address,&page,sizeof(page)) || page.State!=MEM_COMMIT || page.Type!=MEM_IMAGE ||
       page.AllocationBase!=GetModuleHandleW(nullptr) || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
    const auto first=reinterpret_cast<std::uintptr_t>(address),end=reinterpret_cast<std::uintptr_t>(page.BaseAddress)+page.RegionSize;
    if(first>end || size>end-first)return false;
    return !executable || (page.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY));
}
void PhysicsTaskStop(PhysicsScriptTask& task,const std::string& reason={}) {
    task.active=false;task.state=PhysicsScriptTask::Stopped;
    if(!reason.empty() && task.error.empty()){task.error=reason;PhysicsDiagnostic(task,reason.c_str());}
    if(task.stopping)return;
    task.stopping=true;struct StopGuard{PhysicsScriptTask& task;~StopGuard(){task.stopping=false;}}stopGuard{task};
    if(!task.cleaned && !task.inside){
        task.cleaned=true;task.cleaning=true;task.used=0;
        ++gScriptRuntimeCallDepth;
        struct Guard{PhysicsScriptTask& task;~Guard(){task.cleaning=false;--gScriptRuntimeCallDepth;}}guard{task};
        // A separate compiled runtime survives interruption of the frame program.
        // Its native lane can ONLY restore host-captured journals. Licence loss
        // skips JS execution; the mandatory host restore below still runs.
        if(task.cleanup && task.cleanup->ReadyForInvoke()){
            std::string output;
            try{task.cleanup->Invoke("{\"reason\":\""+JsonEscape(task.error)+"\"}",PhysicsCleanupOperation,&task,&output,1000000);
                if(!task.cleanup->ReadyForInvoke() || output.empty())task.error+="; physics_cleanup_callback_failed";
            }catch(...){task.error+="; physics_cleanup_callback_failed";}
        }
        ResourceRestoreDependents(task.owner,task.ownerLease);
        for(auto it=task.cleanupLeases.rbegin();it!=task.cleanupLeases.rend();++it){
            auto found=gScriptResources.find(*it);
            if(found!=gScriptResources.end() && found->second.owner==task.owner){
                try{if(!ResourceRestore(found->second))task.error+="; physics_cleanup_restore_layout_changed";}
                catch(...){task.error+="; physics_cleanup_restore_failed";}
            }
        }
    }
    // Keep tick components, their InternalData and the replacement vtables
    // alive until BOTH queued graph tasks have completed UE's DoTask postamble.
    // Disabling a tick retains its InternalData (TickTaskManager.cpp:1876).
    bool pending=task.tickDepth!=0;
    for(int phase=0;phase<2;++phase){
        auto* object=ResourceRetirementWeak(task.ticks[phase]);if(!object)continue;
        auto* component=static_cast<SDK::UActorComponent*>(object);
        if(task.generation==GameThreadDispatcher::Instance().WorldGeneration() &&
           world::CurrentGameWorld() && ResourceWeak(task.ticks[phase])==object)
            component->SetComponentTickEnabled(false);
        PhysicsScheduleSnapshot row{};
        if(PhysicsReadSchedule(&component->PrimaryComponentTick,&row))pending|=row.data.pending!=nullptr;
        else if(row.internal)pending=true; // unknown layout: never free a live scheduler target
    }
    if(!pending){
        for(int phase=0;phase<2;++phase){
            auto* object=ResourceRetirementWeak(task.ticks[phase]);
            if(object){auto* component=static_cast<SDK::UActorComponent*>(object);auto* tick=&component->PrimaryComponentTick;
                gPhysicsTickBindings.erase(tick);
                if(*reinterpret_cast<void***>(tick)==task.tables[phase].data()+1)*reinterpret_cast<void***>(tick)=task.originalVtables[phase];
                if(task.generation==GameThreadDispatcher::Instance().WorldGeneration() &&
                   world::CurrentGameWorld() && ResourceWeak(task.ticks[phase])==object)
                    component->K2_DestroyComponent(static_cast<SDK::AActor*>(ResourceWeak(task.actor)));
            }
            task.ticks[phase]={};
        }
        std::erase_if(gPhysicsTickBindings,[&](const auto& e){return e.second.first==&task;});task.disposed=true;
    }
    task.preReserved=false;task.messages.clear();
}
bool PhysicsDeferOwnerRelease(const std::string& owner){
    bool pending=false;
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner){PhysicsTaskStop(*task);pending|=!task->disposed;}
    if(pending)gPhysicsDeferredOwners.insert(owner);
    return pending;
}
bool PhysicsDeferLeaseRelease(const std::string& owner,const std::string& lease){
    bool pending=false;
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner && task->ownerLease==lease){PhysicsTaskStop(*task);pending|=!task->disposed;}
    if(pending)gPhysicsDeferredLeases[lease]=owner;
    return pending;
}
void PhysicsDrainStopped(){
    for(auto& [_,task]:gPhysicsScriptTasks)if(!task->active)PhysicsTaskStop(*task);
    std::erase_if(gPhysicsScriptTasks,[](const auto& e){return e.second->removeRequested&&e.second->disposed;});
    std::vector<std::string> ready;
    for(auto& owner:gPhysicsDeferredOwners){bool pending=false;for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner&&!task->disposed)pending=true;if(!pending)ready.push_back(owner);}
    for(auto& owner:ready){gPhysicsDeferredOwners.erase(owner);ReleaseResourceOwner(owner);}
    std::vector<std::string> leases;
    for(auto& [lease,owner]:gPhysicsDeferredLeases){bool pending=false;for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner&&task->ownerLease==lease&&!task->disposed)pending=true;if(!pending)leases.push_back(lease);}
    for(auto& id:leases){ReleaseResourceActor(gPhysicsDeferredLeases.at(id),id);gPhysicsDeferredLeases.erase(id);}
    gRuntimeResourceCount.store(static_cast<unsigned>(gScriptResources.size()),std::memory_order_release);
    gPhysicsRuntimeCount.store(static_cast<unsigned>(gPhysicsScriptTasks.size()),std::memory_order_release);
}
void RetireFailedRuntimeHooks(const std::string& owner);
void RuntimeFailOwner(const std::string& owner,const std::string& reason){
    if(gRuntimeFailures.contains(owner))return;
    auto epoch=GameThreadDispatcher::Instance().WorldGeneration();
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner)epoch=std::min(epoch,task->generation);
    for(auto& [_,lease]:gScriptResources)if(lease.owner==owner)epoch=std::min(epoch,lease.generation);
    gRuntimeFailureGenerations[owner]=epoch;gRuntimeFailures[owner]=reason;
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner)PhysicsTaskStop(*task,reason);
    RetireFailedRuntimeHooks(owner);ReleaseResourceOwner(owner);
}
std::string PhysicsTaskOperation(void* state,const std::string& request){
    auto& task=*static_cast<PhysicsScriptTask*>(state);
    if(!task.active || !task.inside)return ResourceReply(Fail("physics_task_not_active"));
    if(ExtractJsonString(request,"operation")=="batch"){
        const auto rows=SplitJsonArrayRaw(ExtractJsonRawValue(ExtractJsonRawValue(request,"arguments"),"operations"),65);
        if(rows.empty() || rows.size()>64 || task.used+1+rows.size()>task.operations){task.active=false;task.error="physics_batch_operation_budget";return ResourceReply(Fail(task.error));}
        ++task.used;std::string output="\"results\":[";bool first=true;
        for(auto& row:rows){
            if(!ScriptHookProgram::WithinNativeBudget()){task.active=false;task.error="physics_batch_time_budget";return ResourceReply(Fail("physics_batch_time_budget"));}
            if(ExtractJsonString(row,"operation")=="batch"){task.active=false;task.error="physics_nested_batch_forbidden";return ResourceReply(Fail(task.error));}
            ++task.used;auto result=RuntimeResourceOperation(task.owner,row,true);
            if(!result.ok){task.active=false;task.error=result.error;return ResourceReply(result);}
            if(!first)output+=',';first=false;output+=result.dataJson;
        }
        return ResourceReply(Ok(output+"]"));
    }
    if(++task.used>task.operations){task.active=false;task.error="physics_operation_budget";return ResourceReply(Fail(task.error));}
    if(task.generation!=GameThreadDispatcher::Instance().WorldGeneration())return ResourceReply(Fail("physics_world_changed"));
    try{auto result=RuntimeResourceOperation(task.owner,request,true);
        if(!result.ok && result.error=="resource_native_access_fault"){task.active=false;task.error=result.error;}
        return ResourceReply(result);}
    catch(const std::exception& e){return ResourceReply(Fail(e.what()));}catch(...){return ResourceReply(Fail("physics_operation_exception"));}
}
void PhysicsTaskTickUnsafe(void* tick,float delta,int,int,const void*) {
    const auto found=gPhysicsTickBindings.find(tick);if(found==gPhysicsTickBindings.end())return;
    const auto [taskPtr,phase]=found->second;auto& task=*taskPtr;
    if(!task.active)return;
    if(task.inside){PhysicsTaskStop(task,"physics_tick_reentered");return;}
    task.lastPhase=phase;
    auto* component=ResourceWeak(task.ticks[phase]);auto* actor=ResourceWeak(task.actor);
    if(!component || &static_cast<SDK::UActorComponent*>(component)->PrimaryComponentTick!=tick ||
       task.generation!=GameThreadDispatcher::Instance().WorldGeneration() || !actor ||
       !world::IsLiveActorInWorld(static_cast<SDK::AActor*>(actor),world::CurrentGameWorld(),SDK::AActor::StaticClass())){
        PhysicsTaskStop(task,"physics_world_or_weak_identity_changed");return;
    }
    
    if(!std::isfinite(delta) || delta<0 || delta>1){PhysicsTaskStop(task,"physics_delta_invalid");return;}
    auto& snapshot=task.schedule[phase];
    if(!PhysicsReadSchedule(tick,&snapshot)){PhysicsTaskStop(task,"physics_internal_data_unavailable_or_layout_invalid");return;}
    const auto expected=phase?4u:0u;
    if(snapshot.target!=component || !(snapshot.data.flags&1) || snapshot.data.start>=8 || snapshot.data.end>=8 ||
       snapshot.data.start>snapshot.data.end || snapshot.data.visited!=snapshot.data.queued ||
       snapshot.configured!=expected || snapshot.end!=expected || snapshot.interval!=0 || (snapshot.flags&0x30) || !(snapshot.flags&2)){
        PhysicsTaskStop(task,"physics_tick_layout_registration_or_configuration_invalid");return;
    }
    if(task.internal[phase] && task.internal[phase]!=snapshot.internal){PhysicsTaskStop(task,"physics_tick_reregistered");return;}
    task.internal[phase]=snapshot.internal;
    const auto frame=snapshot.data.queued;
    if(!task.observed){task.observed=true;task.observedFrame=frame;}
    if(task.state==PhysicsScriptTask::Registering || task.state==PhysicsScriptTask::Waiting){
        const auto elapsed=std::uint32_t(frame-task.observedFrame);
        if(elapsed>=0x80000000u){PhysicsTaskStop(task,"physics_queue_frame_regressed");return;}
        if(elapsed>8){PhysicsTaskStop(task,"physics_activation_frame_limit_exceeded");return;}
        if(task.state==PhysicsScriptTask::Registering || elapsed==0 || phase || snapshot.data.start!=expected || snapshot.data.end!=expected){
            if(!task.diagnosed[phase]){task.diagnosed[phase]=true;PhysicsDiagnostic(task,"waiting_first_complete_physics_frame");}
            return;
        }
        task.state=PhysicsScriptTask::Running;task.activated=true;task.activationFrame=frame;PhysicsDiagnostic(task,"physics_activated");
    }
    if(snapshot.data.start!=expected || snapshot.data.end!=expected){PhysicsTaskStop(task,"physics_actual_tick_group_mismatch");return;}
    if(task.seen[phase] && frame==task.lastFrame[phase]){PhysicsTaskStop(task,phase?"physics_duplicate_post":"physics_duplicate_pre");return;}
    if(task.seen[phase] && std::uint32_t(frame-task.lastFrame[phase])>=0x80000000u){PhysicsTaskStop(task,"physics_queue_frame_regressed");return;}
    if(!phase){
        if(task.preReserved){PhysicsTaskStop(task,"physics_previous_frame_post_missing");return;}
        if(!GameThreadDispatcher::Instance().TryAcquireScriptExecution(task.owner,task.operations*2,true)){
            PhysicsTaskStop(task,"physics_original_dispatch_budget_unavailable");return;
        }
        task.preReserved=true;task.preFrame=frame;
    }else{
        if(!task.preReserved){PhysicsTaskStop(task,"physics_post_without_pre");return;}
        if(task.preFrame!=frame){PhysicsTaskStop(task,"physics_post_pre_frame_mismatch");return;}
        task.preReserved=false;
    }
    task.seen[phase]=true;task.lastFrame[phase]=frame;
    const auto started=PhysicsClockNs(),remaining=gPhysicsAggregateBudget.Remaining(started);
    if(remaining<50000){PhysicsTaskStop(task,"physics_aggregate_cpu_budget_exceeded");return;}
    struct ChargeBudget{std::int64_t started;~ChargeBudget(){gPhysicsAggregateBudget.Charge(PhysicsClockNs()-started);}}charge{started};
    task.inside=true;task.used=0;
    struct Guard{PhysicsScriptTask& task;~Guard(){task.inside=false;if(!task.active)PhysicsTaskStop(task);}}guard{task};
    std::ostringstream event;event.precision(17);event<<"{\"phase\":\""<<(phase?"post_physics":"pre_physics")<<"\",\"delta_seconds\":"<<delta
        <<",\"queue_frame\":"<<frame<<",\"time_seconds\":"<<(GetTickCount64()/1000.0)<<",\"frame\":"<<task.frames<<",\"world_generation\":\""<<task.generation<<"\",\"messages\":[";
    std::size_t count=0;while(!task.messages.empty() && count<8){if(count++)event<<',';event<<task.messages.front();task.messages.pop_front();}event<<"]}";
    std::string output;task.program->Invoke(event.str(),PhysicsTaskOperation,&task,&output,std::min<std::int64_t>(remaining,task.budgetUs*1000LL));
    if(!task.program->ReadyForInvoke() || output.empty()){PhysicsTaskStop(task,"physics_callback_failed_or_budget_exceeded");return;}
    if(!task.active)return;task.lastOutput=std::move(output);if(phase)++task.frames;
}
void PhysicsTaskTickCaught(void* tick,float delta,int tickType,int thread,const void* completion) {
    auto before=gPhysicsTickBindings.find(tick);if(before==gPhysicsTickBindings.end())return;
    auto entry=gPhysicsScriptTasks.find(before->second.first->id);if(entry==gPhysicsScriptTasks.end())return;
    auto task=entry->second;++task->tickDepth;
    struct Depth{PhysicsScriptTask& task;~Depth(){--task.tickDepth;}}depth{*task};
    try{PhysicsTaskTickUnsafe(tick,delta,tickType,thread,completion);}catch(...){PhysicsTaskStop(*task,"physics_native_exception");}
    if(!task->active && !task->error.empty())RuntimeFailOwner(task->owner,task->error);
}
void PhysicsTaskTick(void* tick,float delta,int tickType,int thread,const void* completion) noexcept {
    if(!GameThreadDispatcher::Instance().IsGameThread()){gPhysicsWrongThread.store(true,std::memory_order_release);return;}
    __try{PhysicsTaskTickCaught(tick,delta,tickType,thread,completion);}
    __except(EXCEPTION_EXECUTE_HANDLER){
        // Do not dereference a potentially invalid object after an engine fault.
        // Cold maintenance stops the task before another callback.
        auto it=gPhysicsTickBindings.find(tick);if(it!=gPhysicsTickBindings.end()){
            auto& task=*it->second.first;task.active=false;task.state=PhysicsScriptTask::Stopped;task.inside=false;task.tickDepth=0;task.error="physics_native_fault";
        }
    }
}
bool PhysicsCreateTick(PhysicsScriptTask& task,SDK::AActor* actor,int phase){
    SDK::FTransform identity{};identity.Rotation.W=1;identity.Scale3D={1,1,1};
    auto* component=actor->AddComponentByClass(SDK::TSubclassOf<SDK::UActorComponent>(SDK::UActorComponent::StaticClass()),true,identity,true);
    if(!component)return false;
    if(!ResourceMakeWeak(component,&task.ticks[phase])){component->K2_DestroyComponent(actor);return false;}
    auto& tick=component->PrimaryComponentTick;auto** table=*reinterpret_cast<void***>(&tick);
    if(!PhysicsEngineImage(table-1,5*sizeof(void*))){component->K2_DestroyComponent(actor);task.ticks[phase]={};return false;}
    for(int i=0;i<4;++i)if(!PhysicsEngineImage(table[i],1,true)){component->K2_DestroyComponent(actor);task.ticks[phase]={};return false;}
    task.originalVtables[phase]=table;for(int i=0;i<5;++i)task.tables[phase][i]=table[i-1];
    // MSVC ABI, pinned to the supplied 4.27.2 FTickFunction virtual declaration:
    // scalar-deleting destructor, ExecuteTick, DiagnosticMessage, DiagnosticContext.
    task.tables[phase][2]=reinterpret_cast<void*>(&PhysicsTaskTick);
    tick.TickGroup=phase?SDK::ETickingGroup::TG_PostPhysics:SDK::ETickingGroup::TG_PrePhysics;tick.EndTickGroup=tick.TickGroup;
    tick.bCanEverTick=true;tick.bStartWithTickEnabled=true;tick.bAllowTickOnDedicatedServer=true;tick.bTickEvenWhenPaused=false;tick.TickInterval=0;
    // Hidden bHighPriority (bit4) and bRunOnAnyThread (bit5) are verified against
    // EngineBaseTypes.h; clear both to force this task onto the game thread.
    reinterpret_cast<unsigned char*>(&tick)[0xA]&=~0x30;
    *reinterpret_cast<void***>(&tick)=task.tables[phase].data()+1;
    gPhysicsTickBindings[&tick]={&task,phase};
    actor->FinishAddComponent(component,true,identity);
    if(!task.active)return false;
    component->SetComponentTickEnabled(true);
    PhysicsScheduleSnapshot row{};
    if(!PhysicsReadSchedule(&tick,&row) || !(row.data.flags&1) || row.target!=component)return false;
    if(task.internal[phase] && task.internal[phase]!=row.internal)return false;
    task.internal[phase]=row.internal;return true;
}
void ReleasePhysicsOwner(const std::string& owner){
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner){task->removeRequested=true;PhysicsTaskStop(*task);}
    std::erase_if(gPhysicsScriptTasks,[&](const auto& e){return e.second->owner==owner&&e.second->disposed;});
    // Scope closure also removes its tombstone. Never evict an unrelated live
    // failed owner: doing so could reactivate callbacks from an old snapshot.
    gRuntimeFailures.erase(owner);gRuntimeFailureGenerations.erase(owner);
    gPhysicsRuntimeCount.store(static_cast<unsigned>(gPhysicsScriptTasks.size()),std::memory_order_release);
}
GameTaskResult RuntimeResetWorld(const std::string& owner){
    const auto current=GameThreadDispatcher::Instance().WorldGeneration();bool stale=false;
    auto failure=gRuntimeFailureGenerations.find(owner);
    if(failure!=gRuntimeFailureGenerations.end()){if(failure->second==current)return Fail("runtime_reset_requires_new_world");stale=true;}
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->owner==owner){if(task->generation==current)return Fail("runtime_current_world_tasks_exist");stale=true;}
    for(auto& [_,lease]:gScriptResources)if(lease.owner==owner){if(lease.generation==current)return Fail("runtime_current_world_resources_exist");stale=true;}
    if(stale){ReleasePhysicsOwner(owner);ReleaseResourceOwner(owner);}
    return Ok("\"world_generation\":\""+std::to_string(current)+"\"");
}
void MaintainScriptRuntime(){
    PhysicsDrainStopped();
    std::unordered_map<std::string,std::string> failures;
    
    if(gPhysicsWrongThread.exchange(false,std::memory_order_acq_rel))for(auto& [_,task]:gPhysicsScriptTasks)failures.emplace(task->owner,"physics_game_thread_required");
    const auto generation=GameThreadDispatcher::Instance().WorldGeneration();
    for(auto& [_,task]:gPhysicsScriptTasks)if(!task->removeRequested && (!task->active || task->generation!=generation || !ResourceWeak(task->actor)))
        failures.emplace(task->owner,task->error.empty()?"physics_owner_or_world_expired":task->error);
    // A removed/disabled registration may never deliver another ExecuteTick.
    // Cold validation detects its lifetime/configuration fault without using
    // wall-clock time as evidence of a new engine frame (pauses stay valid).
    for(auto& [_,task]:gPhysicsScriptTasks)if(task->active && task->state!=PhysicsScriptTask::Registering){
        for(int phase=0;phase<2;++phase){
            auto* component=static_cast<SDK::UActorComponent*>(ResourceWeak(task->ticks[phase]));
            auto& row=task->schedule[phase];const auto expected=phase?4u:0u;
            if(!component || !PhysicsReadSchedule(&component->PrimaryComponentTick,&row)){
                failures.emplace(task->owner,"physics_internal_data_unavailable_or_layout_invalid");break;
            }
            if(row.target!=component || !(row.data.flags&1) || row.configured!=expected || row.end!=expected || row.interval!=0 || (row.flags&0x30) || !(row.flags&2)){
                failures.emplace(task->owner,"physics_tick_layout_registration_or_configuration_invalid");break;
            }
            if(task->internal[phase] && task->internal[phase]!=row.internal){failures.emplace(task->owner,"physics_tick_reregistered");break;}
        }
    }
    for(auto& [_,lease]:gScriptResources)if(lease.generation!=generation || (lease.kind!=ScriptResourceLease::Borrowed && (!ResourceWeak(lease.actor) || !ResourceWeak(lease.object))))
        failures.emplace(lease.owner,"resource_owner_or_world_expired");
    // Do not mutate either collection while discovering failures. A stopped
    // owner restores borrowed objects before components/actors are destroyed.
    for(auto& [owner,reason]:failures)RuntimeFailOwner(owner,reason);
    PhysicsDrainStopped();
}
}

bool DebugFunctionRegistry::HasRuntimeTasks() const noexcept{return gPhysicsRuntimeCount.load(std::memory_order_acquire)!=0 || gRuntimeResourceCount.load(std::memory_order_acquire)!=0;}
GameTaskResult DebugFunctionRegistry::StopScriptRuntime() noexcept {
    if(!GameThreadDispatcher::Instance().IsGameThread())return Fail("runtime_cleanup_game_thread_required");
    try{
        std::unordered_set<std::string> owners;
        for(auto& [_,task]:gPhysicsScriptTasks)owners.insert(task->owner);
        for(auto& [_,lease]:gScriptResources)owners.insert(lease.owner);
        for(auto& owner:owners){ReleasePhysicsOwner(owner);ReleaseResourceOwner(owner);}
        PhysicsDrainStopped();
        if(!gPhysicsScriptTasks.empty() || !gPhysicsDeferredOwners.empty())return Fail("physics_cleanup_waiting_engine_tasks");
        gRuntimeFailures.clear();gRuntimeFailureGenerations.clear();
        return Ok();
    }catch(...){return Fail("runtime_shutdown_cleanup_failed");}
}
GameTaskResult DebugFunctionRegistry::PhysicsTask(const std::string& command,const std::string& request,std::shared_ptr<ScriptHookProgram> prepared,std::shared_ptr<ScriptHookProgram> cleanup) noexcept {
    try{
        if(!GameThreadDispatcher::Instance().IsGameThread())return Fail("physics_game_thread_required");
        const auto owner=ExtractJsonString(request,"_secmd_owner");
        if(owner.empty() || owner.size()>128 || IsScriptOwnerCancelled(owner))return Fail("physics_owner_required");
        if(command=="secommand.physics.register"){
            if(gRuntimeFailures.contains(owner))return Fail("runtime_owner_failed:"+gRuntimeFailures.at(owner));
            if(!prepared || !prepared->ReadyForInvoke())return Fail("physics_precompiled_callback_required");
            auto config=ExtractJsonRawValue(request,"config");auto* lease=ResourceLease(owner,ResourceId(ExtractJsonRawValue(config,"owner")));
            if(!lease)return Fail("physics_owner_lease_invalid");
            auto* actor=static_cast<SDK::AActor*>(ResourceWeak(lease->actor));
            if(!SDK::UKismetSystemLibrary::IsServer(world::CurrentGameWorld()))return Fail("physics_host_authority_required");
            if(gPhysicsScriptTasks.size()>=32)return Fail("physics_task_capacity");
            auto task=std::make_shared<PhysicsScriptTask>();task->id=FoundationToken();task->owner=owner;task->program=std::move(prepared);
            task->ownerLease=lease->id;task->actor=lease->actor;task->generation=lease->generation;task->cleanup=std::move(cleanup);
            const auto cleanupRaw=ExtractJsonRawValue(config,"cleanup_leases");
            if(!cleanupRaw.empty()){
                const auto entries=SplitJsonArrayRaw(cleanupRaw,65);if(entries.size()>64)return Fail("physics_cleanup_lease_capacity");
                for(auto& entry:entries){auto id=ResourceId(entry);if(!ResourceLease(owner,id))return Fail("physics_cleanup_lease_not_owned");task->cleanupLeases.push_back(std::move(id));}
            }
            const auto units=ResourceNumber(config,"operations_per_phase",64,1,256),budget=ResourceNumber(config,"budget_us",500,50,4000);
            if(std::floor(units)!=units || std::floor(budget)!=budget)return Fail("physics_integer_budget_required");
            task->operations=static_cast<std::uint32_t>(units);task->budgetUs=static_cast<std::uint32_t>(budget);
            auto id=task->id;gPhysicsScriptTasks.emplace(id,task);
            try{if(!PhysicsCreateTick(*task,actor,0) || !PhysicsCreateTick(*task,actor,1)){
                task->removeRequested=true;PhysicsTaskStop(*task);PhysicsDrainStopped();return Fail("physics_engine_tick_setup_failed");}}
            catch(...){task->removeRequested=true;PhysicsTaskStop(*task);PhysicsDrainStopped();throw;}
            task->state=PhysicsScriptTask::Waiting;gPhysicsRuntimeCount.store(static_cast<unsigned>(gPhysicsScriptTasks.size()),std::memory_order_release);return Ok("\"id\":\""+id+"\"");
        }
        const auto id=ExtractJsonString(request,"id");auto found=gPhysicsScriptTasks.find(id);
        if(found==gPhysicsScriptTasks.end() || found->second->owner!=owner)return Fail("physics_task_not_owned");
        auto& task=*found->second;
        if(command=="secommand.physics.stop"){task.removeRequested=true;PhysicsTaskStop(task);if(task.disposed)gPhysicsScriptTasks.erase(found);gPhysicsRuntimeCount.store(static_cast<unsigned>(gPhysicsScriptTasks.size()),std::memory_order_release);return Ok();}
        if(command=="secommand.physics.message"){
            auto message=ExtractJsonRawValue(request,"message");
            if(!task.active || message.empty() || message.size()>2048 || task.messages.size()>=32)return Fail("physics_message_capacity_or_task_stopped");
            task.messages.push_back(std::move(message));return Ok();
        }
        if(command=="secommand.physics.read")return Ok("\"active\":"+std::string(task.active?"true":"false")+",\"frames\":"+std::to_string(task.frames)+
            ",\"error\":\""+JsonEscape(task.error)+"\",\"snapshot\":"+task.lastOutput+","+PhysicsScheduleJson(task));
        return Fail("physics_command_unknown");
    }catch(const std::exception& e){return Fail(e.what());}catch(...){return Fail("physics_task_failed");}
}
