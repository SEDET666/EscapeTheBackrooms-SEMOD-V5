#include "AdmissionHook.h"
#include "AdmissionPolicy.h"
#include "AdmissionDispatch.h"
#include "AdmissionTargetResolver.h"
#include "Console.h"
#include "EngineStringCopy.h"
#include "WorldResolver.h"
#include "MinHook.h"
#include "Engine_classes.hpp"
#include "EngineMemory.hpp"
#include "GameThreadDispatcher.h"
#include <atomic>
#include <memory>
#include <mutex>

namespace semod::admission {
namespace {
using PreLogin=void(__fastcall*)(SDK::AGameModeBase*,const SDK::FString&,const SDK::FString&,const SDK::FUniqueNetIdRepl&,SDK::FString&);
using Login=SDK::APlayerController*(__fastcall*)(SDK::AGameModeBase*,SDK::UPlayer*,SDK::ENetRole,const SDK::FString&,const SDK::FString&,const SDK::FUniqueNetIdRepl&,SDK::FString&);
PreLogin gPre=nullptr;Login gLogin=nullptr;
void* gPreTarget=nullptr;void* gLoginTarget=nullptr;
std::mutex gInstallMutex,gMutex;
std::atomic<bool> gReady{false};
std::atomic<unsigned> gInFlight{0};
std::atomic<std::shared_ptr<const Policy>> gPolicy{std::make_shared<const Policy>()};
Gate gGate;
std::unordered_set<std::string> gAutoBans;
std::atomic<bool> gHasAutoBans{false};
thread_local unsigned gDepth=0;
struct Depth {Depth(){gInFlight.fetch_add(1);++gDepth;}~Depth(){--gDepth;gInFlight.fetch_sub(1);}};

bool Executable(const void* address) noexcept {
    MEMORY_BASIC_INFORMATION m{};
    if(!address||VirtualQuery(address,&m,sizeof(m))!=sizeof(m)||m.State!=MEM_COMMIT||m.Type!=MEM_IMAGE||(m.Protect&(PAGE_GUARD|PAGE_NOACCESS)))return false;
    const auto protection=m.Protect&0xff;
    return m.AllocationBase==GetModuleHandleW(nullptr)&&(protection==PAGE_EXECUTE_READ||protection==PAGE_EXECUTE_READWRITE||protection==PAGE_EXECUTE_WRITECOPY);
}
// UE4.27 CoreOnline.h: wrapper vptr (0), TSharedPtr.UniqueNetId (8).
// FUniqueNetId slots: Compare, dtor, GetType, GetBytes, GetSize, IsValid,
// ToString, ToDebugString. The shipped PreLogin also calls IsValid at +0x28.
// This invokes native identity methods, not a hookable Blueprint query or URL.
bool IdentityText(const SDK::FUniqueNetIdRepl& id,RawOwnedString* out) noexcept {
    __try {
        void* unique=nullptr;std::memcpy(&unique,reinterpret_cast<const std::uint8_t*>(&id)+8,8);
        if(!unique||!StringBufferAccess(unique,8,false))return false;
        auto** vtable=*reinterpret_cast<void***>(unique);
        if(!StringBufferAccess(vtable,7*8,false)||!Executable(vtable[5])||!Executable(vtable[6]))return false;
        if(!reinterpret_cast<bool(__fastcall*)(void*)>(vtable[5])(unique))return false;
        reinterpret_cast<RawOwnedString*(__fastcall*)(void*,RawOwnedString*)>(vtable[6])(unique,out);
        return out->NumElements>1&&out->NumElements<=1024&&out->MaxElements>=out->NumElements&&out->MaxElements<=4096&&StringBufferAccess(out->Data,std::size_t(out->NumElements)*2,false)&&out->Data[out->NumElements-1]==0;
    } __except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
std::string SteamId(const SDK::FUniqueNetIdRepl& id) {
    RawOwnedString text{};
    const bool valid=IdentityText(id,&text);
    std::string raw;
    if(valid){raw.reserve(text.NumElements);for(int i=0;i<text.NumElements-1;++i){if(text.Data[i]>127){raw.clear();break;}raw.push_back(static_cast<char>(text.Data[i]));}}
    if(text.Data&&text.MaxElements>0&&text.MaxElements<=4096&&StringBufferAccess(text.Data,std::size_t(text.MaxElements)*2,true))UC::FMemory::Free(text.Data);
    return CanonicalSteamId(raw);
}
bool IsHostIdentity(SDK::UWorld* world,std::string_view candidate) {
    if(candidate.empty())return false;
    if(world&&world->OwningGameInstance){
        auto* players=&world->OwningGameInstance->LocalPlayers;
        if(players->Num()>=0&&players->Num()<=256){
            for(auto* local:*players){
                auto* state=local&&local->PlayerController?local->PlayerController->PlayerState:nullptr;
                if(state){
                    const auto localId=SteamId(state->UniqueId);
                    if(IsLocalIdentity(candidate,localId))return true;
                }
            }
        }
    }
    const auto hostSteamId=CurrentHostSteamId();
    return IsLocalIdentity(candidate,hostSteamId);
}
void Deny(SDK::FString& error,Decision decision) {
    const bool blocked=decision==Decision::Blacklisted;
    const wchar_t* message=blocked?L"You are not allowed to join this room.":decision==Decision::Full?L"This room is full.":decision==Decision::IdentityUnavailable?L"Your player identity could not be verified.":L"Room admission is temporarily unavailable.";
    // Error is the engine-owned, mutable FString passed by UWorld. Follow
    // FString allocation semantics using the verified engine allocator; do
    // not return an empty error on a failed defensive string-copy check.
    auto& destination=*reinterpret_cast<RawOwnedString*>(&error);
    const auto count=static_cast<std::int32_t>(wcslen(message)+1);
    if(destination.MaxElements<count) {
        destination.Data=static_cast<wchar_t*>(UC::FMemory::Realloc(destination.Data,std::size_t(count)*2,0));
        destination.MaxElements=count; // UE allocator handles OOM itself.
    }
    std::memcpy(destination.Data,message,std::size_t(count)*2);
    destination.NumElements=count;
}
SDK::UWorld* AuthorityWorld(SDK::AGameModeBase* mode) {
    auto* world=semod::world::ActorWorld(mode);
    return world&&world->AuthorityGameMode==mode&&world->NetDriver&&!world->NetDriver->ServerConnection?world:nullptr;
}
struct Snapshot {std::vector<Seat> live;std::vector<std::uintptr_t> states;std::uintptr_t connection=0;bool valid=false;};
Snapshot Capture(SDK::UWorld* world,const SDK::FUniqueNetIdRepl& id,SDK::UPlayer* player) {
    Snapshot out;
    auto* state=world->GameState;
    if(!state||state->PlayerArray.Num()<0||state->PlayerArray.Num()>4096)return out;
    for(auto* ps:state->PlayerArray)if(ps&&!ps->bActorIsBeingDestroyed&&!ps->bIsInactive)out.states.push_back(reinterpret_cast<std::uintptr_t>(ps));
    // Include the listen host even during the short bootstrap interval before
    // its PlayerState is added. A dedicated server has no LocalPlayers.
    if(auto* instance=world->OwningGameInstance){
        if(instance->LocalPlayers.Num()<0||instance->LocalPlayers.Num()>256)return out;
        for(auto* local:instance->LocalPlayers)if(local){
            auto* ps=local->PlayerController?local->PlayerController->PlayerState:nullptr;
            const auto key=ps?reinterpret_cast<std::uintptr_t>(ps):reinterpret_cast<std::uintptr_t>(local);
            out.states.push_back(key);
        }
    }
    std::sort(out.states.begin(),out.states.end());out.states.erase(std::unique(out.states.begin(),out.states.end()),out.states.end());
    auto* driver=world->NetDriver;
    if(driver->ClientConnections.Num()<0||driver->ClientConnections.Num()>4096)return out;
    const auto add=[&](SDK::UNetConnection* c){
        if(!c)return;
        out.live.push_back({reinterpret_cast<std::uintptr_t>(c),c->PlayerController?reinterpret_cast<std::uintptr_t>(c->PlayerController->PlayerState):0});
        if(&c->PlayerId==&id||c==player)out.connection=reinterpret_cast<std::uintptr_t>(c);
    };
    for(auto* c:driver->ClientConnections){
        if(!c)continue;add(c);
        if(c->Children.Num()<0||c->Children.Num()>256)return out;
        for(auto* child:c->Children)add(child);
    }
    out.valid=true;return out;
}
struct Context {std::shared_ptr<const Policy> policy;SDK::UWorld* world=nullptr;Snapshot snapshot;std::string id;Decision decision=Decision::Allow;bool active=false;};
Context Evaluate(SDK::AGameModeBase* mode,const SDK::FUniqueNetIdRepl& id,SDK::UPlayer* player=nullptr) {
    Context c;c.policy=gPolicy.load(std::memory_order_acquire);
    if(!gReady.load(std::memory_order_acquire)||(!c.policy->locked&&c.policy->blocked.empty()&&!gHasAutoBans.load(std::memory_order_acquire)))return c;
    if(!GameThreadDispatcher::Instance().IsGameThread()){c.active=true;c.decision=Decision::StateUnavailable;return c;}
    c.world=AuthorityWorld(mode);if(!c.world)return c;
    c.id=SteamId(id);
    // The host's own Steam account is never subject to join filters, even if
    // it was manually entered in the blacklist or the room is already full.
    if(IsHostIdentity(c.world,c.id))return c;
    // Login is also used for the host's ULocalPlayer. It is not a new network
    // admission and must never be rejected by the room cap or its own ban.
    if(player&&player->IsA(SDK::ULocalPlayer::StaticClass()))return c;
    c.active=true;
    if(!c.id.empty()&&c.policy->blocked.contains(c.id)){
        c.decision=Decision::Blacklisted;return c;
    }
    if(c.id.empty()&&!c.policy->blocked.empty()){
        c.decision=Decision::IdentityUnavailable;return c;
    }
    {
        std::lock_guard lock(gMutex);
        if(!c.id.empty()&&gAutoBans.contains(c.id)){
            c.decision=Decision::Blacklisted;return c;
        }
        if(c.id.empty()&&!gAutoBans.empty()){
            c.decision=Decision::IdentityUnavailable;return c;
        }
    }

    c.snapshot=Capture(c.world,id,player);
    std::lock_guard lock(gMutex);
    gGate.Reconcile(reinterpret_cast<std::uintptr_t>(c.world),c.snapshot.live,c.snapshot.states);
    if(!c.id.empty()&&gAutoBans.contains(c.id))c.decision=Decision::Blacklisted;
    else if(c.id.empty()&&!gAutoBans.empty())c.decision=Decision::IdentityUnavailable;
    else c.decision=gGate.Check(*c.policy,c.id,c.snapshot.connection,c.snapshot.states.size(),c.snapshot.valid);
    if(gDepth>8)c.decision=Decision::StateUnavailable;
    if(c.decision==Decision::Full&&c.policy->autoBlacklist&&!c.id.empty()){gAutoBans.insert(c.id);gHasAutoBans.store(true,std::memory_order_release);}
    if(c.decision==Decision::Allow)gGate.Reserve(c.snapshot.connection,c.id);
    return c;
}
void Finish(const Context& c,SDK::APlayerController* controller,bool success) {
    if(!c.active)return;
    std::lock_guard lock(gMutex);
    gGate.Finish(c.snapshot.connection,controller?reinterpret_cast<std::uintptr_t>(controller->PlayerState):0,success);
}
void __fastcall OnPreLogin(SDK::AGameModeBase* mode,const SDK::FString& options,const SDK::FString& address,const SDK::FUniqueNetIdRepl& id,SDK::FString& error) {
    Depth depth;
    DispatchPre([&]{return Evaluate(mode,id);},[&]{gPre(mode,options,address,id,error);},
        [&](Decision d){Deny(error,d);},[&](const Context& c,bool success){Finish(c,nullptr,success);},[&]{return error.Num()>1;});
}
SDK::APlayerController* __fastcall OnLogin(SDK::AGameModeBase* mode,SDK::UPlayer* player,SDK::ENetRole role,const SDK::FString& portal,const SDK::FString& options,const SDK::FUniqueNetIdRepl& id,SDK::FString& error) {
    Depth depth;
    return DispatchLogin([&]{return Evaluate(mode,id,player);},[&]{return gLogin(mode,player,role,portal,options,id,error);},
        [&](Decision d){Deny(error,d);},[&](const Context& c,SDK::APlayerController* pc,bool success){Finish(c,pc,success);},[&]{return error.Num()>1;});
}
} // namespace

bool Install(std::string* error) noexcept {
    std::lock_guard lock(gInstallMutex);
    if(gReady.load(std::memory_order_acquire))return true;
    const auto fail=[&](const char* reason){if(error)*error=reason;return false;};
    if(!UC::EngineMemory::ValidateLoadedImage())return fail("admission_game_image_mismatch");
    auto* base=reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    const auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    const auto targets=ResolveTargets({base,nt->OptionalHeader.SizeOfImage},reinterpret_cast<std::uintptr_t>(base));
    if(!targets)return fail("admission_native_login_targets_not_found");
    auto status=MH_Initialize();
    if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)return fail("admission_minhook_init_failed");
    gPreTarget=base+targets.preLogin;gLoginTarget=base+targets.login;
    if(MH_CreateHook(gPreTarget,reinterpret_cast<void*>(&OnPreLogin),reinterpret_cast<void**>(&gPre))!=MH_OK){gPreTarget=gLoginTarget=nullptr;return fail("admission_prelogin_hook_create_failed");}
    if(MH_CreateHook(gLoginTarget,reinterpret_cast<void*>(&OnLogin),reinterpret_cast<void**>(&gLogin))!=MH_OK){MH_RemoveHook(gPreTarget);gPreTarget=gLoginTarget=nullptr;return fail("admission_login_hook_create_failed");}
    if(MH_QueueEnableHook(gPreTarget)!=MH_OK||MH_QueueEnableHook(gLoginTarget)!=MH_OK||MH_ApplyQueued()!=MH_OK){MH_DisableHook(gPreTarget);MH_DisableHook(gLoginTarget);MH_RemoveHook(gPreTarget);MH_RemoveHook(gLoginTarget);gPreTarget=gLoginTarget=nullptr;return fail("admission_hook_enable_failed");}
    gReady.store(true,std::memory_order_release);
    LogInfo("Admission hooks ready: native PreLogin RVA=0x%08X, Login RVA=0x%08X; rejection before WelcomePlayer/player creation.",targets.preLogin,targets.login);
    return true;
}
bool Ready() noexcept{return gReady.load(std::memory_order_acquire);}
void Publish(const std::vector<std::string>& blocked,bool locked,int limit,bool autoBlacklist) {
    auto p=std::make_shared<Policy>();p->locked=locked;p->limit=std::clamp(limit,1,255);p->autoBlacklist=autoBlacklist;
    for(const auto& value:blocked)if(auto id=CanonicalSteamId(value);!id.empty())p->blocked.insert(std::move(id));
    gPolicy.store(std::move(p),std::memory_order_release);
}
std::vector<std::string> PendingAutoBans(){std::lock_guard lock(gMutex);return {gAutoBans.begin(),gAutoBans.end()};}
void AcknowledgeAutoBan(const std::string& id){std::lock_guard lock(gMutex);gAutoBans.erase(id);gHasAutoBans.store(!gAutoBans.empty(),std::memory_order_release);}
void Shutdown() noexcept {
    gReady.store(false,std::memory_order_release);
    
    if(!gPreTarget&&!gLoginTarget)return;
    // Native admission runs on the engine game thread. Detach on that same
    // thread, outside any nested admission, before destroying trampolines.
    GameTaskResult result;std::string error;
    const bool removed=GameThreadDispatcher::Instance().Invoke([]()->GameTaskResult{
        std::lock_guard install(gInstallMutex);
        if(gDepth||gInFlight.load())return {false,{},"admission_still_in_flight"};
        if(gPreTarget&&MH_DisableHook(gPreTarget)!=MH_OK)return {false,{},"admission_disable_failed"};
        if(gLoginTarget&&MH_DisableHook(gLoginTarget)!=MH_OK)return {false,{},"admission_disable_failed"};
        if(gPreTarget)MH_RemoveHook(gPreTarget);
        if(gLoginTarget)MH_RemoveHook(gLoginTarget);
        gPreTarget=gLoginTarget=nullptr;
        return {true,"{}",{}};
    },&result,1500,&error,"admission.shutdown")&&result.ok;
    if(!removed){
        // No ticking world / nested engine call: retain disabled trampolines
        // and this inert module rather than unmapping an in-flight callback.
        std::lock_guard install(gInstallMutex);
        if(gPreTarget)MH_DisableHook(gPreTarget);
        if(gLoginTarget)MH_DisableHook(gLoginTarget);
        HMODULE pinned=nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&Shutdown),&pinned);
        LogWarning("Admission detach could not reach a quiescent game thread; inert module retained: %s",error.empty()?result.error.c_str():error.c_str());
    }
    std::lock_guard lock(gMutex);gGate.Reset();gAutoBans.clear();gHasAutoBans.store(false,std::memory_order_release);
}
} // namespace semod::admission
