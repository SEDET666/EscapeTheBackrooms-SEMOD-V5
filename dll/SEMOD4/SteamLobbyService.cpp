#include "SteamLobbyService.h"

#include "Console.h"
#include "steam_api.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace semod::steam_lobby {
namespace {

std::mutex gMutex;
std::unordered_map<std::uint64_t, HostNameCallback> gLobbyCallbacks;
std::unordered_map<std::uint64_t, HostNameCallback> gPersonaCallbacks;
LobbyListCallback gLobbyListCallback;
JoinLobbyCallback gJoinLobbyCallback;
int gLobbyListLimit = 999;

class CallbackRouter final {
public:
    CallbackRouter() = default;
    STEAM_CALLBACK(CallbackRouter, OnLobbyDataUpdate, LobbyDataUpdate_t);
    STEAM_CALLBACK(CallbackRouter, OnPersonaStateChange, PersonaStateChange_t);
    void OnLobbyMatchList(LobbyMatchList_t* event, bool ioFailure);
    void OnLobbyEntered(LobbyEnter_t* event, bool ioFailure);

    CCallResult<CallbackRouter, LobbyMatchList_t> lobbyListResult;
    CCallResult<CallbackRouter, LobbyEnter_t> lobbyEnterResult;
};

CallbackRouter& Router() {
    static CallbackRouter router;
    return router;
}

std::string PersonaName(std::uint64_t steamId) {
    if (!SteamFriends() || steamId == 0) return {};
    const char* raw = SteamFriends()->GetFriendPersonaName(CSteamID(steamId));
    if (!raw || !*raw || std::strcmp(raw, "[unknown]") == 0) return {};
    return raw;
}

std::string FirstLobbyDataValue(ISteamMatchmaking* matchmaking, CSteamID lobby) {
    if (!matchmaking) return {};
    static constexpr const char* kPreferredKeys[] = {
        "SESSION_NAME", "SessionName", "SERVER_NAME", "ServerName",
        "LOBBY_NAME", "LobbyName", "name", "Name", "OWNINGUSERNAME",
    };
    for (const char* key : kPreferredKeys) {
        const char* value = matchmaking->GetLobbyData(lobby, key);
        if (value && *value) return value;
    }
    const int count = matchmaking->GetLobbyDataCount(lobby);
    for (int i = 0; i < count; ++i) {
        char key[256]{};
        char value[1024]{};
        if (matchmaking->GetLobbyDataByIndex(
                lobby, i, key, static_cast<int>(sizeof(key)),
                value, static_cast<int>(sizeof(value))) &&
            value[0] != '\0') {
            return value;
        }
    }
    return {};
}

std::string LobbyDataFirst(
    ISteamMatchmaking* matchmaking,
    CSteamID lobby,
    std::initializer_list<const char*> keys) {
    if (!matchmaking) return {};
    for (const char* key : keys) {
        const char* value = matchmaking->GetLobbyData(lobby, key);
        if (value && *value) return value;
    }
    return {};
}

bool ParseLobbyBool(const std::string& value, bool fallback) {
    if (value.empty()) return fallback;
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") return true;
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") return false;
    return fallback;
}

std::int64_t ParseLobbyInt64(const std::string& value, std::int64_t fallback) {
    if (value.empty()) return fallback;
    char* end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(value.c_str(), &end, 10);
    if (errno != 0 || end == value.c_str()) return fallback;
    return static_cast<std::int64_t>(parsed);
}

int ParseLobbyInt(const std::string& value, int fallback) {
    const auto parsed = ParseLobbyInt64(value, fallback);
    if (parsed < std::numeric_limits<int>::min() ||
        parsed > std::numeric_limits<int>::max()) {
        return fallback;
    }
    return static_cast<int>(parsed);
}

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool Utf8ToUtf16LeBytes(std::string_view text, std::vector<std::uint8_t>* out) {
    if (!out) return false;
    out->clear();
    out->reserve(text.size() * 2);
    const auto appendUnit = [out](std::uint16_t value) {
        out->push_back(static_cast<std::uint8_t>(value & 0xffu));
        out->push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
    };
    for (std::size_t i = 0; i < text.size();) {
        const std::uint8_t first = static_cast<std::uint8_t>(text[i]);
        std::uint32_t codepoint = 0;
        std::size_t count = 0;
        if (first < 0x80u) { codepoint = first; count = 1; }
        else if ((first & 0xe0u) == 0xc0u) { codepoint = first & 0x1fu; count = 2; }
        else if ((first & 0xf0u) == 0xe0u) { codepoint = first & 0x0fu; count = 3; }
        else if ((first & 0xf8u) == 0xf0u) { codepoint = first & 0x07u; count = 4; }
        else return false;
        if (i + count > text.size()) return false;
        for (std::size_t j = 1; j < count; ++j) {
            const std::uint8_t next = static_cast<std::uint8_t>(text[i + j]);
            if ((next & 0xc0u) != 0x80u) return false;
            codepoint = (codepoint << 6u) | (next & 0x3fu);
        }
        if ((count == 2 && codepoint < 0x80u) ||
            (count == 3 && codepoint < 0x800u) ||
            (count == 4 && codepoint < 0x10000u) ||
            codepoint > 0x10ffffu ||
            (codepoint >= 0xd800u && codepoint <= 0xdfffu)) {
            return false;
        }
        if (codepoint <= 0xffffu) {
            appendUnit(static_cast<std::uint16_t>(codepoint));
        } else {
            codepoint -= 0x10000u;
            appendUnit(static_cast<std::uint16_t>(0xd800u + (codepoint >> 10u)));
            appendUnit(static_cast<std::uint16_t>(0xdc00u + (codepoint & 0x3ffu)));
        }
        i += count;
    }
    return true;
}

std::string Base64Encode(const std::vector<std::uint8_t>& bytes) {
    if (bytes.empty()) return {};
    std::string out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < bytes.size(); i += 3u) {
        const std::uint32_t a = bytes[i];
        const std::uint32_t b = i + 1u < bytes.size() ? bytes[i + 1u] : 0u;
        const std::uint32_t c = i + 2u < bytes.size() ? bytes[i + 2u] : 0u;
        const std::uint32_t word = (a << 16u) | (b << 8u) | c;
        out.push_back(kBase64Alphabet[(word >> 18u) & 0x3fu]);
        out.push_back(kBase64Alphabet[(word >> 12u) & 0x3fu]);
        out.push_back(i + 1u < bytes.size() ? kBase64Alphabet[(word >> 6u) & 0x3fu] : '=');
        out.push_back(i + 2u < bytes.size() ? kBase64Alphabet[word & 0x3fu] : '=');
    }
    return out;
}

std::string EncodeRoomNameForSteamFilter(const std::string& utf8Name) {
    if (utf8Name.empty()) return {};
    std::vector<std::uint8_t> utf16Bytes;
    if (!Utf8ToUtf16LeBytes(utf8Name, &utf16Bytes)) return {};
    return Base64Encode(utf16Bytes);
}


std::uint64_t ParseSteamIdCandidate(const std::string& value) {
    if (value.empty()) return 0;
    for (std::size_t start = 0; start < value.size(); ++start) {
        if (!std::isdigit(static_cast<unsigned char>(value[start]))) continue;
        std::size_t end = start;
        while (end < value.size() &&
               std::isdigit(static_cast<unsigned char>(value[end]))) {
            ++end;
        }
        const std::size_t length = end - start;
        if (length >= 16 && length <= 20) {
            try {
                const std::uint64_t raw = std::stoull(value.substr(start, length));
                const CSteamID id(raw);
                if (id.IsValid() && id.BIndividualAccount()) return raw;
            } catch (...) {
            }
        }
        start = end;
    }
    return 0;
}

std::string HostOrderIpv4(std::uint32_t ip) {
    if (ip == 0) return {};
    return std::to_string((ip >> 24u) & 0xffu) + "." +
        std::to_string((ip >> 16u) & 0xffu) + "." +
        std::to_string((ip >> 8u) & 0xffu) + "." +
        std::to_string(ip & 0xffu);
}

void FillLobbyInfo(ISteamMatchmaking* matchmaking, CSteamID lobby, LobbyInfo& info) {
    // Steam documents GetLobbyOwner() as member-only. During RequestLobbyList
    // we therefore use ETB lobby metadata as the search-stage owner fallback;
    // once JoinLobby succeeds GetLobbyOwner() becomes authoritative below.
    const CSteamID owner = matchmaking->GetLobbyOwner(lobby);
    info.lobbyId = lobby.ConvertToUint64();
    info.ownerSteamId = owner.IsValid() ? owner.ConvertToUint64() : 0;
    if (info.ownerSteamId == 0) {
        info.ownerSteamId = ParseSteamIdCandidate(LobbyDataFirst(matchmaking, lobby,
            {"OWNER_STEAM_ID", "OwnerSteamID", "HOST_STEAM_ID",
             "OWNINGUSERID", "OwningUserId", "OWNERID", "OwnerID"}));
    }
    info.ownerName = LobbyDataFirst(matchmaking, lobby,
        {"OWNINGUSERNAME", "OwningUserName", "OWNERNAME", "OwnerName",
         "HOSTNAME", "HostName"});
    const std::string persona = PersonaName(info.ownerSteamId);
    if (!persona.empty()) info.ownerName = persona;
    info.lobbyName = FirstLobbyDataValue(matchmaking, lobby);
    info.memberCount = matchmaking->GetNumLobbyMembers(lobby);
    info.memberLimit = matchmaking->GetLobbyMemberLimit(lobby);
    info.baseSessionType = LobbyDataFirst(matchmaking, lobby,
        {"BASESESSIONTYPE", "BaseSessionType"});
    if (info.baseSessionType.empty()) info.baseSessionType = "Steam";
    info.platform = LobbyDataFirst(matchmaking, lobby, {"PLATFORM", "Platform"});
    if (info.platform.empty()) info.platform = "Windows";
    info.connection = LobbyDataFirst(matchmaking, lobby,
        {"CONNECTION", "Connection", "CONNECTIONTYPE"});
    if (info.connection.empty()) info.connection = "P2P";
    info.publishedMaxPlayers = ParseLobbyInt64(
        LobbyDataFirst(matchmaking, lobby,
            {"NUMPUBLICCONNECTIONS", "NumPublicConnections", "MAXPLAYERS", "MaxPlayers"}),
        info.memberLimit > 0 ? info.memberLimit : 0);
    info.pingMs = ParseLobbyInt(
        LobbyDataFirst(matchmaking, lobby, {"PING", "Ping", "PINGMS", "PingMs"}), -1);
    info.buildId = ParseLobbyInt(
        LobbyDataFirst(matchmaking, lobby,
            {"BUILDUNIQUEID", "BuildUniqueId", "BUILDID", "BuildID"}), 0);
    if (info.buildId == 0 && SteamApps()) info.buildId = SteamApps()->GetAppBuildId();
    info.crossplay = ParseLobbyBool(
        LobbyDataFirst(matchmaking, lobby, {"CANCROSSPLAY", "Crossplay", "CROSSPLAY"}), true);
    info.privateLobby = ParseLobbyBool(
        LobbyDataFirst(matchmaking, lobby, {"PRIVATE", "Private"}), false);
    info.joinAllowed = ParseLobbyBool(
        LobbyDataFirst(matchmaking, lobby, {"CAN_JOIN", "CanJoin", "JOINALLOWED"}), true);
    info.extra = ParseLobbyBool(
        LobbyDataFirst(matchmaking, lobby, {"EXTRA", "Extra"}), false);

    std::uint32_t gameIp = 0;
    std::uint16_t gamePort = 0;
    CSteamID gameServer;
    if (matchmaking->GetLobbyGameServer(lobby, &gameIp, &gamePort, &gameServer)) {
        info.gameServerIp = gameIp;
        info.gameServerPort = gamePort;
        if (gameServer.IsValid()) info.gameServerSteamId = gameServer.ConvertToUint64();
    }

    const std::uint64_t steamTarget = info.gameServerSteamId != 0
        ? info.gameServerSteamId : info.ownerSteamId;
    const std::uint16_t displayPort = info.gameServerPort != 0 ? info.gameServerPort : 7777;
    if (steamTarget != 0) {
        info.address = std::to_string(steamTarget) + ":" + std::to_string(displayPort);
        // ETB already contains the stock `open steam.<SteamID64>` path. Reuse
        // that exact SteamNetDriver address after the real Steam JoinLobby
        // succeeds instead of reconstructing a Blueprint SessionResult.
        info.connectAddress = "steam." + std::to_string(steamTarget);
    } else if (gameIp != 0 && gamePort != 0) {
        info.address = HostOrderIpv4(gameIp) + ":" + std::to_string(gamePort);
        info.connectAddress = info.address;
    }
}

void CompletePersona(std::uint64_t steamId, const std::string& name) {
    HostNameCallback callback;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gPersonaCallbacks.find(steamId);
        if (it == gPersonaCallbacks.end()) return;
        callback = std::move(it->second);
        gPersonaCallbacks.erase(it);
    }
    if (callback) callback(name);
}

void RequestPersona(std::uint64_t steamId, HostNameCallback callback) {
    ISteamFriends* friends = SteamFriends();
    if (!friends || steamId == 0) {
        if (callback) callback({});
        return;
    }
    const CSteamID id(steamId);
    if (!id.IsValid()) {
        if (callback) callback({});
        return;
    }
    const std::string cached = PersonaName(steamId);
    if (!cached.empty()) {
        if (callback) callback(cached);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gPersonaCallbacks[steamId] = std::move(callback);
    }
    friends->RequestUserInformation(id, true);
}

void CallbackRouter::OnLobbyDataUpdate(LobbyDataUpdate_t* event) {
    if (!event) return;
    const std::uint64_t lobbyId = event->m_ulSteamIDLobby;
    HostNameCallback callback;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gLobbyCallbacks.find(lobbyId);
        if (it == gLobbyCallbacks.end()) return;
        callback = std::move(it->second);
        gLobbyCallbacks.erase(it);
    }
    if (!event->m_bSuccess || !SteamMatchmaking()) {
        if (callback) callback({});
        return;
    }
    const CSteamID owner = SteamMatchmaking()->GetLobbyOwner(CSteamID(lobbyId));
    RequestPersona(owner.ConvertToUint64(), std::move(callback));
}

void CallbackRouter::OnPersonaStateChange(PersonaStateChange_t* event) {
    if (!event) return;
    const std::uint64_t steamId = event->m_ulSteamID;
    CompletePersona(steamId, PersonaName(steamId));
}

void CallbackRouter::OnLobbyMatchList(LobbyMatchList_t* event, bool ioFailure) {
    LobbyListCallback callback;
    int limit = 999;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        callback = std::move(gLobbyListCallback);
        gLobbyListCallback = {};
        limit = gLobbyListLimit;
    }
    std::vector<LobbyInfo> result;
    ISteamMatchmaking* matchmaking = SteamMatchmaking();
    if (!ioFailure && event && matchmaking) {
        const int count = std::min<int>(
            static_cast<int>(event->m_nLobbiesMatching), std::max(0, limit));
        result.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            const CSteamID lobby = matchmaking->GetLobbyByIndex(i);
            if (!lobby.IsValid() || !lobby.IsLobby()) continue;
            matchmaking->RequestLobbyData(lobby);
            LobbyInfo info;
            FillLobbyInfo(matchmaking, lobby, info);
            result.push_back(std::move(info));
        }
    }
    if (callback) callback(std::move(result));
}

void CallbackRouter::OnLobbyEntered(LobbyEnter_t* event, bool ioFailure) {
    JoinLobbyCallback callback;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        callback = std::move(gJoinLobbyCallback);
        gJoinLobbyCallback = {};
    }
    const bool ok = !ioFailure && event &&
        event->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess;
    std::string error;
    LobbyInfo info;
    if (!ok) {
        error = ioFailure ? "steam_io_failure" : "steam_lobby_enter_rejected";
        if (event) error += ":" + std::to_string(event->m_EChatRoomEnterResponse);
    } else if (!SteamMatchmaking()) {
        error = "steam_lobby_api_unavailable";
    } else {
        const CSteamID lobby(event->m_ulSteamIDLobby);
        FillLobbyInfo(SteamMatchmaking(), lobby, info);
        if (info.connectAddress.empty()) error = "steam_lobby_connect_address_missing";
    }
    if (callback) callback(ok && error.empty(), std::move(error), std::move(info));
}

} // namespace

bool Available() noexcept {
    return SteamMatchmaking() != nullptr && SteamFriends() != nullptr;
}

bool IsLobbyId(std::uint64_t lobbyId) noexcept {
    if (lobbyId == 0) return false;
    const CSteamID id(lobbyId);
    return id.IsValid() && id.IsLobby();
}

bool GetLobbyInfo(std::uint64_t lobbyId, LobbyInfo* info) noexcept {
    if (!info) return false;
    *info = LobbyInfo{};
    if (!Available() || !IsLobbyId(lobbyId)) return false;
    ISteamMatchmaking* matchmaking = SteamMatchmaking();
    if (!matchmaking) return false;
    const CSteamID lobby(lobbyId);

    // Direct Steam browser transport. RequestLobbyData refreshes metadata for
    // this Steam lobby only; no AdvancedSessions/FancyJoinSession bridge exists.
    matchmaking->RequestLobbyData(lobby);
    FillLobbyInfo(matchmaking, lobby, *info);
    return true;
}

void Tick() noexcept {
    (void)Router();
    if (Available()) SteamAPI_RunCallbacks();
}

void Reset() noexcept {
    std::lock_guard<std::mutex> lock(gMutex);
    gLobbyCallbacks.clear();
    gPersonaCallbacks.clear();
    gLobbyListCallback = {};
    gJoinLobbyCallback = {};
}

void RequestLobbyHostName(
    std::uint64_t lobbyId,
    HostNameCallback callback) noexcept {
    (void)Router();
    if (!Available() || lobbyId == 0) {
        if (callback) callback({});
        return;
    }
    const CSteamID lobby(lobbyId);
    if (!lobby.IsValid() || !lobby.IsLobby()) {
        if (callback) callback({});
        return;
    }
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gLobbyCallbacks[lobbyId] = std::move(callback);
    }
    if (!SteamMatchmaking()->RequestLobbyData(lobby)) {
        HostNameCallback failed;
        {
            std::lock_guard<std::mutex> lock(gMutex);
            auto it = gLobbyCallbacks.find(lobbyId);
            if (it != gLobbyCallbacks.end()) {
                failed = std::move(it->second);
                gLobbyCallbacks.erase(it);
            }
        }
        if (failed) failed({});
    }
}

void RequestLobbyList(const LobbySearchOptions& requested, LobbyListCallback callback) noexcept {
    CallbackRouter& router = Router();
    if (!Available()) {
        if (callback) callback({});
        return;
    }

    LobbySearchOptions options = requested;
    options.maxResults = std::clamp(options.maxResults, 1, 9999);
    options.minMaxPlayers = std::clamp(options.minMaxPlayers, 0, 2100000000);
    options.maxMaxPlayers = std::clamp(options.maxMaxPlayers, 0, 2100000000);
    if (options.minMaxPlayers > 0 && options.maxMaxPlayers > 0 &&
        options.minMaxPlayers > options.maxMaxPlayers) {
        std::swap(options.minMaxPlayers, options.maxMaxPlayers);
    }

    {
        std::lock_guard<std::mutex> lock(gMutex);
        gLobbyListCallback = std::move(callback);
        gLobbyListLimit = options.maxResults;
    }

    ISteamMatchmaking* matchmaking = SteamMatchmaking();
    // Steam clears every request filter when RequestLobbyList() is called, so
    // every filter must be installed immediately before this exact API request.
    matchmaking->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
    matchmaking->AddRequestLobbyListResultCountFilter(options.maxResults);

    if (!options.lobbyName.empty()) {
        // ETB advertises its visible room name as UTF-16LE Base64 in the public
        // SERVERNAMEBASE64 lobby metadata. Steam has no substring lobby-string
        // comparison, therefore the native Steam filter is intentionally exact.
        const std::string encodedName = EncodeRoomNameForSteamFilter(options.lobbyName);
        if (!encodedName.empty()) {
            matchmaking->AddRequestLobbyListStringFilter(
                "SERVERNAMEBASE64", encodedName.c_str(), k_ELobbyComparisonEqual);
        } else {
            LobbyListCallback failed;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                failed = std::move(gLobbyListCallback);
                gLobbyListCallback = {};
            }
            LogWarning("Steam lobby search rejected invalid UTF-8 room-name filter.");
            if (failed) failed({});
            return;
        }
    }

    if (options.minMaxPlayers > 0) {
        matchmaking->AddRequestLobbyListNumericalFilter(
            "NUMPUBLICCONNECTIONS", options.minMaxPlayers,
            k_ELobbyComparisonEqualToOrGreaterThan);
    }
    if (options.maxMaxPlayers > 0) {
        matchmaking->AddRequestLobbyListNumericalFilter(
            "NUMPUBLICCONNECTIONS", options.maxMaxPlayers,
            k_ELobbyComparisonEqualToOrLessThan);
    }

    LogInfo(
        "Steam RequestLobbyList native filters: max_results=%d name_exact=%s min_max_players=%d max_max_players=%d.",
        options.maxResults, options.lobbyName.empty() ? "<none>" : options.lobbyName.c_str(),
        options.minMaxPlayers, options.maxMaxPlayers);

    const SteamAPICall_t call = matchmaking->RequestLobbyList();
    if (call == k_uAPICallInvalid) {
        LobbyListCallback failed;
        {
            std::lock_guard<std::mutex> lock(gMutex);
            failed = std::move(gLobbyListCallback);
            gLobbyListCallback = {};
        }
        if (failed) failed({});
        return;
    }
    router.lobbyListResult.Set(call, &router, &CallbackRouter::OnLobbyMatchList);
}

void RequestLobbyList(int maxResults, LobbyListCallback callback) noexcept {
    LobbySearchOptions options;
    options.maxResults = maxResults;
    RequestLobbyList(options, std::move(callback));
}

void JoinLobby(std::uint64_t lobbyId, JoinLobbyCallback callback) noexcept {
    CallbackRouter& router = Router();
    if (!Available() || lobbyId == 0) {
        if (callback) callback(false, "steam_lobby_unavailable", LobbyInfo{});
        return;
    }
    const CSteamID lobby(lobbyId);
    if (!lobby.IsValid() || !lobby.IsLobby()) {
        if (callback) callback(false, "invalid_lobby_id", LobbyInfo{});
        return;
    }
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gJoinLobbyCallback = std::move(callback);
    }
    const SteamAPICall_t call = SteamMatchmaking()->JoinLobby(lobby);
    if (call == k_uAPICallInvalid) {
        JoinLobbyCallback failed;
        {
            std::lock_guard<std::mutex> lock(gMutex);
            failed = std::move(gJoinLobbyCallback);
            gJoinLobbyCallback = {};
        }
        if (failed) failed(false, "join_lobby_call_invalid", LobbyInfo{});
        return;
    }
    router.lobbyEnterResult.Set(call, &router, &CallbackRouter::OnLobbyEntered);
}

} // namespace semod::steam_lobby
