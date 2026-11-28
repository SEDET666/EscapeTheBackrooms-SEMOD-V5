#pragma once

namespace semod {

constexpr bool CanEnforceAutomaticBlacklist(
    bool localPlayer, bool gameplayAuthority,
    bool liveController, bool livePlayerState) noexcept {
    return !localPlayer && gameplayAuthority && liveController && livePlayerState;
}

} // namespace semod
