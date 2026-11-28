#include "AdmissionHook.h"
#include "steam_api.h"

namespace semod::admission {
std::string CurrentHostSteamId() noexcept {
    ISteamUser* user=SteamUser();
    if(!user)return {};
    const CSteamID id=user->GetSteamID();
    return id.IsValid()?std::to_string(id.ConvertToUint64()):std::string{};
}
}
