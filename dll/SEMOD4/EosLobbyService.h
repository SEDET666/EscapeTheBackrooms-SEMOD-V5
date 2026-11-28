#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace semod::eos_lobby {

// Public snapshot copied out of the EOS owner thread. No EOS handles escape
// this API, so callers may safely read it from the game/IPC thread.
struct ServerInfo final {
    // Opaque identity for one result in the latest EOS search. Do not use
    // LobbyId as the container key: some ETB/EOS result batches can expose
    // repeated LobbyId text while still returning distinct LobbyDetails
    // handles. The result key keeps every callback entry addressable.
    std::string resultKey;
    std::string lobbyId;
    std::string lobbyName;
    std::string eosSessionId;
    std::string baseSessionId;
    std::string lobbyCode;
    std::string platform;
    std::string baseSessionType;
    std::string connection;
    std::string ownerName;
    std::string ownerId;
    std::string address;
    std::int64_t currentPlayers = 0;
    std::int64_t maxPlayers = 0;       // ETB-facing NUMPUBLICCONNECTIONS.
    std::uint32_t realMaxMembers = 0;  // EOS hard member limit actually used.
    std::int32_t pingMs = -1;
    std::int32_t buildId = 0;
    bool crossplay = false;
    bool privateLobby = false;
    bool joinAllowed = false;
    bool extra = false;
    bool managed = false;
};

struct ManagedLobbyInfo final {
    std::string lobbyId;
    std::string lobbyName;
    std::string lobbyCode;
    std::int64_t maxPlayers = 0;
    std::uint32_t realMaxMembers = 0;
    std::int64_t currentPlayers = 0;
    std::string state;
    // Diagnostics for the one-to-many alias mapping. Every managed helper
    // lobby should expose the same current game-owned session/PUID/address.
    std::string mappedSessionId;
    std::string mappedOwnerProductUserId;
    std::string mappedAddress;
};

struct Snapshot final {
    std::uint64_t revision = 0;
    bool initialized = false;
    bool authenticated = false;
    bool searching = false;
    bool joining = false;
    bool proxyRunning = false;
    std::string localProductUserId;
    std::string error;
    std::string transport;
    std::uint32_t reservedLobbySlots = 0; // managed + accepted pending creates
    std::uint32_t rawSearchResultCount = 0;
    std::uint32_t copiedSearchResultCount = 0;
    std::uint32_t parsedSearchResultCount = 0;
    std::uint32_t searchMaxResults = 200;
    std::string searchLobbyName;
    std::int64_t searchMinMaxPlayers = 0;
    std::int64_t searchMaxMaxPlayers = 0;
    std::vector<ServerInfo> servers;
    std::vector<ManagedLobbyInfo> managedLobbies;
};


// Immutable, plain-data snapshot of the game-owned online session. NativeRuntime
// captures this on the UE game thread before asking the dedicated EOS worker to
// create public alias lobbies. No UObject/FString/FUniqueNetId crosses threads.
struct GameLobbyMapping final {
    std::string sessionId;
    std::string ownerProductUserId;
    std::string ownerName;
    std::string address;
    std::string platform = "Windows";
    std::string baseSessionType = "EOS";
    std::string sessionTemplateName = "GameSession";
    std::int32_t buildId = 0;
};

struct LobbySearchOptions final {
    std::uint32_t maxResults = 200;
    // Exact ETB room-name match against SERVERNAMEBASE64. Empty disables it.
    std::string lobbyName;
    // SDK-side NUMPUBLICCONNECTIONS bounds. 0 means unbounded.
    std::int64_t minMaxPlayers = 0;
    std::int64_t maxMaxPlayers = 0;
};

class Service final {
public:
    static Service& Instance() noexcept;

    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    // Lazy-start the dedicated EOS owner thread. This does not touch UE
    // objects and never blocks the game thread on EOS callbacks.
    bool EnsureStarted() noexcept;
    void Shutdown() noexcept;

    bool Search(const LobbySearchOptions& options) noexcept;
    bool Search(std::uint32_t maxResults = 200) noexcept;

    // Must be called from NativeRuntime after it snapshots the currently active
    // game session. CreateLobbies copies this mapping into each queued command.
    void SetGameLobbyMapping(const GameLobbyMapping& mapping) noexcept;

    bool CreateLobbies(const std::string& lobbyName,
                       std::int64_t displayMaxPlayers,
                       std::uint32_t count) noexcept;
    bool UpdateLobby(const std::string& lobbyId,
                     const std::optional<std::string>& lobbyName,
                     const std::optional<std::int64_t>& displayMaxPlayers) noexcept;
    bool UpdateAll(const std::optional<std::string>& lobbyName,
                   const std::optional<std::int64_t>& displayMaxPlayers) noexcept;
    bool DestroyLobby(const std::string& lobbyId) noexcept;
    bool DestroyAll() noexcept;

    Snapshot GetSnapshot() const;


private:
    Service() noexcept;
    ~Service() noexcept;

    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace semod::eos_lobby
