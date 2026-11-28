#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace semod::admission {
// Match the SteamID convention already used by NativeInvoker::SteamId.
inline std::string CanonicalSteamId(std::string_view text) {
    const auto first=text.find_first_not_of(" \t\r\n");
    if(first==text.npos)return {};
    text.remove_prefix(first);
    if(text.size()<17)return {};
    for(std::size_t i=0;i<17;++i)if(text[i]<'0'||text[i]>'9')return {};
    // Never treat a prefix of a longer decimal ID as the same account.
    if(text.size()>17 && text[17]>='0' && text[17]<='9')return {};
    return std::string(text.substr(0,17));
}
inline bool IsLocalIdentity(std::string_view candidate,std::string_view local) {
    const auto canonicalCandidate=CanonicalSteamId(candidate);
    const auto canonicalLocal=CanonicalSteamId(local);
    return !canonicalCandidate.empty()&&!canonicalLocal.empty()&&canonicalCandidate==canonicalLocal;
}
struct Policy {
    std::unordered_set<std::string> blocked;
    bool locked=false,autoBlacklist=false;
    int limit=16;
};
enum class Decision { Allow, Blacklisted, Full, IdentityUnavailable, StateUnavailable };
struct Seat {std::uintptr_t connection=0,state=0;};
struct Ticket {std::uintptr_t connection=0,state=0;std::string id;};
// Only called synchronously on the engine's admission thread, under its owner
// mutex. No UObject addresses are ever dereferenced by this policy.
class Gate {
    std::uintptr_t world_=0;
    std::vector<Ticket> pending_;
public:
    void Reconcile(std::uintptr_t world,const std::vector<Seat>& live,const std::vector<std::uintptr_t>& states) {
        if(world_!=world){world_=world;pending_.clear();}
        std::erase_if(pending_,[&](const Ticket& t){
            if(t.state && std::find(states.begin(),states.end(),t.state)!=states.end())return true;
            const auto it=std::find_if(live.begin(),live.end(),[&](const Seat& s){return s.connection==t.connection;});
            // Login may have installed the PlayerState before its outer call
            // returns. Count that member once, including reentrant admission.
            return it==live.end() || (it->state && std::find(states.begin(),states.end(),it->state)!=states.end());
        });
    }
    Decision Check(const Policy& p,std::string_view id,std::uintptr_t connection,std::size_t players,bool valid) const {
        if(!id.empty() && p.blocked.contains(std::string(id)))return Decision::Blacklisted;
        if(id.empty() && !p.blocked.empty())return Decision::IdentityUnavailable;
        if(!p.locked)return Decision::Allow;
        if(!valid||!connection)return Decision::StateUnavailable;
        const auto others=std::count_if(pending_.begin(),pending_.end(),[&](const Ticket& t){return t.connection!=connection;});
        return players+static_cast<std::size_t>(others)>=static_cast<std::size_t>(std::clamp(p.limit,1,255))?Decision::Full:Decision::Allow;
    }
    void Reserve(std::uintptr_t connection,std::string id) {
        if(!connection)return;
        if(auto it=std::find_if(pending_.begin(),pending_.end(),[&](const Ticket& t){return t.connection==connection;});it!=pending_.end()){it->id=std::move(id);return;}
        pending_.push_back({connection,0,std::move(id)});
    }
    void Finish(std::uintptr_t connection,std::uintptr_t state,bool success) {
        auto it=std::find_if(pending_.begin(),pending_.end(),[&](const Ticket& t){return t.connection==connection;});
        if(it==pending_.end())return;
        if(success)it->state=state;else pending_.erase(it);
    }
    void Reset(){world_=0;pending_.clear();}
    std::size_t Pending() const{return pending_.size();}
};
} // namespace semod::admission
