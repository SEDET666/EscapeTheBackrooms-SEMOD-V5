#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace semod::steam_lobby {

using HostNameCallback = std::function<void(const std::string&)>;

struct LobbyInfo final {
    std::uint64_t lobbyId = 0;
    std::uint64_t ownerSteamId = 0;
    std::string ownerName;
    std::string lobbyName;
    int memberCount = 0;
    int memberLimit = 0;
    std::int64_t publishedMaxPlayers = 0;
    std::string baseSessionType = "Steam";
    std::string platform = "Windows";
    std::string connection = "P2P";
    std::string address;          // Human-readable lobby/game address.
    std::string connectAddress;   // UE SteamNetDriver/IP travel target.
    std::uint64_t gameServerSteamId = 0;
    std::uint32_t gameServerIp = 0;
    std::uint16_t gameServerPort = 0;
    int pingMs = -1;
    int buildId = 0;
    bool crossplay = true;
    bool privateLobby = false;
    bool joinAllowed = true;
    bool extra = false;
};

using LobbyListCallback = std::function<void(std::vector<LobbyInfo>)>;
using JoinLobbyCallback = std::function<void(bool, std::string, LobbyInfo)>;

struct LobbySearchOptions final {
    int maxResults = 999;
    // Escape The Backrooms advertises the visible room name as the public
    // SERVERNAMEBASE64 session/lobby metadata value. Name filtering is an
    // exact SDK-side metadata match; an empty string disables it.
    std::string lobbyName;
    // Bounds apply to the advertised NUMPUBLICCONNECTIONS metadata. 0 means
    // unbounded. Values are normalized by RequestLobbyList.
    int minMaxPlayers = 0;
    int maxMaxPlayers = 0;
};

// Uses the Steam API already initialized by the game. No SteamAPI_Init call is
// made by the DLL and no background thread touches UE objects.
bool Available() noexcept;
// Validate a SteamID as a Lobby ID without requiring the caller to know Steam's
// bit layout. This keeps Steam lobby identifiers isolated from the independent
// EOS SDK backend.
bool IsLobbyId(std::uint64_t lobbyId) noexcept;
// Read the currently cached metadata for a known lobby.  RequestLobbyData is
// also issued so a later Tick can fill missing persona/name data, but this
// function itself is non-blocking and never starts a second search.
bool GetLobbyInfo(std::uint64_t lobbyId, LobbyInfo* info) noexcept;
void Tick() noexcept;
void Reset() noexcept;
void RequestLobbyHostName(std::uint64_t lobbyId, HostNameCallback callback) noexcept;
void RequestLobbyList(const LobbySearchOptions& options, LobbyListCallback callback) noexcept;
// Compatibility overload for legacy callers that only specify the SDK result cap.
void RequestLobbyList(int maxResults, LobbyListCallback callback) noexcept;
void JoinLobby(std::uint64_t lobbyId, JoinLobbyCallback callback) noexcept;

} // namespace semod::steam_lobby
