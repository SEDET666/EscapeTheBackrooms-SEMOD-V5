// WinSock2 must be included before any header that can pull in <Windows.h>.
// Console.h includes <Windows.h>; including it first lets Windows SDK expose
// legacy WinSock1 declarations from <winsock.h>, which then collide with
// <winsock2.h> (sockaddr/hostent/fd_set/WSA* redefinitions).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "EosLobbyService.h"
#include "EosDeviceIdProfileHook.h"
#include "Console.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "eos_sdk.h"
#include "eos_connect.h"
#include "eos_lobby.h"
#include "eos_p2p.h"

#pragma comment(lib, "ws2_32.lib")

namespace semod::eos_lobby {
namespace {

// Values are taken from the user-supplied EOS-P2P-Proxy reference project so
// SEMOD publishes/searches in the same ETB deployment/bucket. They deliberately
// stay private to the native binary and are never returned through IPC/UI.
constexpr wchar_t kPrivateSdkDllName[] = L"SEMOD_EOSSDK-Win64-Shipping.dll";
constexpr char kDeviceIdProfile[] = "semod_v4_aux";
constexpr char kProductName[] = "SEMOD V4";
constexpr char kProductVersion[] = "4.0";
constexpr char kEncryptionKey[] = "1111111111111111111111111111111111111111111111111111111111111111";
constexpr char kProductId[] = "3a404fe9e05842daa6f1ffe425b575e6";
constexpr char kSandboxId[] = "44a3ba7904bc415d88b51ee29392b732";
constexpr char kDeploymentId[] = "389a9b1b609146239fbf8a8d1275edc7";
#if __has_include("EosClient.local.h")
#include "EosClient.local.h"
#else
constexpr char kClientId[] = "";
constexpr char kClientSecret[] = "";
#endif
constexpr char kDeviceModel[] = "SEMOD V4 Windows";
constexpr char kDisplayName[] = "SEMOD V4";
constexpr char kSocketName[] = "GameNetDriver";
constexpr char kBucketId[] = "EscapeTheBackrooms_1.0.0";
constexpr std::uint8_t kDefaultChannel = 26;
constexpr std::uint16_t kLocalGamePort = 7777;
constexpr std::uint32_t kBuildUniqueId = 34603008;
constexpr std::int64_t kMaxDisplayPlayers = 2100000000LL;
constexpr std::size_t kMaxForwardPacket = EOS_P2P_MAX_PACKET_SIZE;
constexpr std::size_t kMaxEosPacketsPerTick = 256;
constexpr std::size_t kMaxLocalPacketsPerTick = 512;
constexpr std::size_t kMaxPacketsPerRoutePerTick = 64;

std::uint64_t MonotonicMicros() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string TrimAscii(std::string value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), result.data(), count) <= 0) {
        return {};
    }
    return result;
}

std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<std::size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), result.data(), count,
        nullptr, nullptr) <= 0) {
        return {};
    }
    return result;
}

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string Base64Encode(const std::uint8_t* data, std::size_t size) {
    if (!data || size == 0) return {};
    std::string out;
    out.reserve(((size + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t a = data[i];
        const std::uint32_t b = i + 1 < size ? data[i + 1] : 0;
        const std::uint32_t c = i + 2 < size ? data[i + 2] : 0;
        const std::uint32_t word = (a << 16u) | (b << 8u) | c;
        out.push_back(kBase64Alphabet[(word >> 18u) & 0x3fu]);
        out.push_back(kBase64Alphabet[(word >> 12u) & 0x3fu]);
        out.push_back(i + 1 < size ? kBase64Alphabet[(word >> 6u) & 0x3fu] : '=');
        out.push_back(i + 2 < size ? kBase64Alphabet[word & 0x3fu] : '=');
    }
    return out;
}

int Base64Value(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

std::vector<std::uint8_t> Base64Decode(const std::string& text) {
    std::vector<std::uint8_t> out;
    int val = 0;
    int bits = -8;
    for (char ch : text) {
        if (ch == '=') break;
        const int decoded = Base64Value(ch);
        if (decoded < 0) continue;
        val = (val << 6) | decoded;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<std::uint8_t>((val >> bits) & 0xff));
            bits -= 8;
        }
    }
    return out;
}

std::string EncodeRoomName(const std::string& utf8Name) {
    const std::wstring wide = Utf8ToWide(utf8Name);
    if (wide.empty() && !utf8Name.empty()) return {};
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(wide.data());
    return Base64Encode(bytes, wide.size() * sizeof(wchar_t));
}

std::string DecodeRoomName(const std::string& encoded) {
    const std::vector<std::uint8_t> bytes = Base64Decode(encoded);
    if (bytes.empty() || bytes.size() % sizeof(wchar_t) != 0) return {};
    std::wstring wide(bytes.size() / sizeof(wchar_t), L'\0');
    std::memcpy(wide.data(), bytes.data(), bytes.size());
    return WideToUtf8(wide);
}

std::string GenerateLobbyCode() {
    static constexpr char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";
    thread_local std::mt19937 generator{
        static_cast<unsigned int>(MonotonicMicros() ^ GetCurrentThreadId())};
    std::uniform_int_distribution<std::size_t> distribution(0, sizeof(alphabet) - 2);
    std::string code;
    code.reserve(5);
    for (int i = 0; i < 5; ++i) code.push_back(alphabet[distribution(generator)]);
    return code;
}

bool ParseBoolText(const std::string& value, bool fallback = false) {
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    return fallback;
}

std::int64_t ClampDisplayMax(std::int64_t value) noexcept {
    return std::clamp<std::int64_t>(value, 1, kMaxDisplayPlayers);
}

std::uint32_t RealLobbyMax(std::int64_t displayMax) noexcept {
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(
        displayMax, 1, EOS_LOBBY_MAX_LOBBY_MEMBERS));
}

bool IsWouldBlock(int error) noexcept {
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
}

bool SetNonBlocking(SOCKET socket) noexcept {
    u_long mode = 1;
    return ioctlsocket(socket, FIONBIO, &mode) == 0;
}

bool SamePuid(EOS_ProductUserId left, EOS_ProductUserId right) noexcept {
    return left != nullptr && right != nullptr && left == right;
}

std::filesystem::path CurrentModuleDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&CurrentModuleDirectory),
            &module) || !module) {
        return {};
    }
    std::array<wchar_t, 32768> buffer{};
    const DWORD count = GetModuleFileNameW(
        module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (count == 0 || count >= buffer.size()) return {};
    return std::filesystem::path(std::wstring(buffer.data(), count)).parent_path();
}

} // namespace

struct Service::Impl final {
    using FnInitialize = decltype(&EOS_Initialize);
    using FnShutdown = decltype(&EOS_Shutdown);
    using FnPlatformCreate = decltype(&EOS_Platform_Create);
    using FnPlatformRelease = decltype(&EOS_Platform_Release);
    using FnPlatformTick = decltype(&EOS_Platform_Tick);
    using FnGetConnect = decltype(&EOS_Platform_GetConnectInterface);
    using FnGetLobby = decltype(&EOS_Platform_GetLobbyInterface);
    using FnGetP2P = decltype(&EOS_Platform_GetP2PInterface);
    using FnCreateDeviceId = decltype(&EOS_Connect_CreateDeviceId);
    using FnConnectLogin = decltype(&EOS_Connect_Login);
    using FnCreateUser = decltype(&EOS_Connect_CreateUser);
    using FnProductUserIdToString = decltype(&EOS_ProductUserId_ToString);
    using FnProductUserIdFromString = decltype(&EOS_ProductUserId_FromString);
    using FnProductUserIdIsValid = decltype(&EOS_ProductUserId_IsValid);
    using FnResultToString = decltype(&EOS_EResult_ToString);

    using FnCreateLobby = decltype(&EOS_Lobby_CreateLobby);
    using FnDestroyLobby = decltype(&EOS_Lobby_DestroyLobby);
    using FnCopyLobbyDetails = decltype(&EOS_Lobby_CopyLobbyDetailsHandle);
    using FnCreateModification = decltype(&EOS_Lobby_UpdateLobbyModification);
    using FnSetMaxMembers = decltype(&EOS_LobbyModification_SetMaxMembers);
    using FnAddAttribute = decltype(&EOS_LobbyModification_AddAttribute);
    using FnUpdateLobby = decltype(&EOS_Lobby_UpdateLobby);
    using FnReleaseModification = decltype(&EOS_LobbyModification_Release);
    using FnCreateLobbySearch = decltype(&EOS_Lobby_CreateLobbySearch);
    using FnSearchSetParameter = decltype(&EOS_LobbySearch_SetParameter);
    using FnSearchFind = decltype(&EOS_LobbySearch_Find);
    using FnSearchGetCount = decltype(&EOS_LobbySearch_GetSearchResultCount);
    using FnSearchCopyResult = decltype(&EOS_LobbySearch_CopySearchResultByIndex);
    using FnSearchRelease = decltype(&EOS_LobbySearch_Release);
    using FnDetailsCopyInfo = decltype(&EOS_LobbyDetails_CopyInfo);
    using FnDetailsInfoRelease = decltype(&EOS_LobbyDetails_Info_Release);
    using FnDetailsGetAttributeCount = decltype(&EOS_LobbyDetails_GetAttributeCount);
    using FnDetailsCopyAttributeByIndex = decltype(&EOS_LobbyDetails_CopyAttributeByIndex);
    using FnDetailsGetMemberCount = decltype(&EOS_LobbyDetails_GetMemberCount);
    using FnLobbyAttributeRelease = decltype(&EOS_Lobby_Attribute_Release);
    using FnLobbyDetailsRelease = decltype(&EOS_LobbyDetails_Release);
    using FnLeaveLobby = decltype(&EOS_Lobby_LeaveLobby);

    using FnSetPortRange = decltype(&EOS_P2P_SetPortRange);
    using FnGetNextPacketSize = decltype(&EOS_P2P_GetNextReceivedPacketSize);
    using FnReceivePacket = decltype(&EOS_P2P_ReceivePacket);
    using FnSendPacket = decltype(&EOS_P2P_SendPacket);
    using FnAddConnectionRequest = decltype(&EOS_P2P_AddNotifyPeerConnectionRequest);
    using FnRemoveConnectionRequest = decltype(&EOS_P2P_RemoveNotifyPeerConnectionRequest);
    using FnAcceptConnection = decltype(&EOS_P2P_AcceptConnection);

    struct ManagedLobby final {
        std::string name;
        std::string code;
        std::int64_t displayMax = 16;
        std::uint32_t realMax = 16;
        std::int64_t currentPlayers = 0;
        std::string state = "creating";
        // One-to-many mapping: every SEMOD auxiliary lobby retains the exact
        // game-owned EOS session identity it currently aliases.  This is
        // updated again when the host recreates/switches its real GameSession.
        GameLobbyMapping gameMapping;
    };

    struct SearchHandle final {
        EOS_HLobbyDetails details = nullptr;
        ServerInfo info;
    };

    struct HostRoute final {
        std::string puid;
        EOS_ProductUserId remote = nullptr;
        SOCKET socket = INVALID_SOCKET;
        sockaddr_in lastLocalSource{};
        bool haveLocalSource = false;
    };

    enum class CommandKind {
        Search,
        Create,
        UpdateOne,
        UpdateAll,
        RemapOne,
        RemapAll,
        DestroyOne,
        DestroyAll,
    };

    struct Command final {
        CommandKind kind = CommandKind::Search;
        std::string lobbyId;
        std::string name;
        std::optional<std::string> optionalName;
        std::optional<std::int64_t> optionalMax;
        std::int64_t displayMax = 16;
        std::uint32_t count = 1;
        std::uint32_t maxResults = EOS_LOBBY_MAX_SEARCH_RESULTS;
        std::string searchLobbyName;
        std::int64_t searchMinMaxPlayers = 0;
        std::int64_t searchMaxMaxPlayers = 0;
        GameLobbyMapping gameMapping;
    };

    struct CreateContext final {
        Impl* self = nullptr;
        std::string name;
        std::int64_t displayMax = 16;
        std::uint32_t realMax = 16;
        GameLobbyMapping gameMapping;
    };

    struct UpdateContext final {
        Impl* self = nullptr;
        std::string lobbyId;
        std::optional<std::string> name;
        std::optional<std::int64_t> displayMax;
        bool applyGameMapping = false;
        GameLobbyMapping gameMapping;
        bool destroyOnFailure = false;
    };

    struct DestroyContext final {
        Impl* self = nullptr;
        std::string lobbyId;
        bool preserveError = false;
    };


    HMODULE sdkModule = nullptr;
    bool sdkLoadedByUs = false;
    bool ownsEosInitialization = false;
    bool winsockInitialized = false;
    EosDeviceIdProfileHook deviceIdProfileHook;

    FnInitialize fnInitialize = nullptr;
    FnShutdown fnShutdown = nullptr;
    FnPlatformCreate fnPlatformCreate = nullptr;
    FnPlatformRelease fnPlatformRelease = nullptr;
    FnPlatformTick fnPlatformTick = nullptr;
    FnGetConnect fnGetConnect = nullptr;
    FnGetLobby fnGetLobby = nullptr;
    FnGetP2P fnGetP2P = nullptr;
    FnCreateDeviceId fnCreateDeviceId = nullptr;
    FnConnectLogin fnConnectLogin = nullptr;
    FnCreateUser fnCreateUser = nullptr;
    FnProductUserIdToString fnProductUserIdToString = nullptr;
    FnProductUserIdFromString fnProductUserIdFromString = nullptr;
    FnProductUserIdIsValid fnProductUserIdIsValid = nullptr;
    FnResultToString fnResultToString = nullptr;

    FnCreateLobby fnCreateLobby = nullptr;
    FnDestroyLobby fnDestroyLobby = nullptr;
    FnCopyLobbyDetails fnCopyLobbyDetails = nullptr;
    FnCreateModification fnCreateModification = nullptr;
    FnSetMaxMembers fnSetMaxMembers = nullptr;
    FnAddAttribute fnAddAttribute = nullptr;
    FnUpdateLobby fnUpdateLobby = nullptr;
    FnReleaseModification fnReleaseModification = nullptr;
    FnCreateLobbySearch fnCreateLobbySearch = nullptr;
    FnSearchSetParameter fnSearchSetParameter = nullptr;
    FnSearchFind fnSearchFind = nullptr;
    FnSearchGetCount fnSearchGetCount = nullptr;
    FnSearchCopyResult fnSearchCopyResult = nullptr;
    FnSearchRelease fnSearchRelease = nullptr;
    FnDetailsCopyInfo fnDetailsCopyInfo = nullptr;
    FnDetailsInfoRelease fnDetailsInfoRelease = nullptr;
    FnDetailsGetAttributeCount fnDetailsGetAttributeCount = nullptr;
    FnDetailsCopyAttributeByIndex fnDetailsCopyAttributeByIndex = nullptr;
    FnDetailsGetMemberCount fnDetailsGetMemberCount = nullptr;
    FnLobbyAttributeRelease fnLobbyAttributeRelease = nullptr;
    FnLobbyDetailsRelease fnLobbyDetailsRelease = nullptr;
    FnLeaveLobby fnLeaveLobby = nullptr;

    FnSetPortRange fnSetPortRange = nullptr;
    FnGetNextPacketSize fnGetNextPacketSize = nullptr;
    FnReceivePacket fnReceivePacket = nullptr;
    FnSendPacket fnSendPacket = nullptr;
    FnAddConnectionRequest fnAddConnectionRequest = nullptr;
    FnRemoveConnectionRequest fnRemoveConnectionRequest = nullptr;
    FnAcceptConnection fnAcceptConnection = nullptr;

    EOS_HPlatform platform = nullptr;
    EOS_HConnect connect = nullptr;
    EOS_HLobby lobby = nullptr;
    EOS_HP2P p2p = nullptr;
    EOS_ProductUserId localUserId = nullptr;
    EOS_NotificationId connectionRequestNotify = EOS_INVALID_NOTIFICATIONID;
    EOS_P2P_SocketId socketId{};

    std::atomic<bool> stop{false};
    std::atomic<bool> started{false};
    std::atomic<bool> initializationFailed{false};
    // API-thread admission flags. These become true as soon as a request is
    // accepted, before the EOS owner thread is authenticated/able to start it.
    // They prevent repeated UI clicks from queueing duplicate searches/joins.
    std::atomic<bool> searchRequestPending{false};
    // Counts managed lobbies plus accepted create requests that have not yet
    // completed. Reserving slots at API-accept time prevents rapid repeated
    // clicks from queueing more than EOS_LOBBY_MAX_LOBBIES before callbacks
    // have had a chance to publish managed entries.
    std::atomic<std::uint32_t> reservedLobbySlots{0};
    std::thread worker;
    // Serializes std::thread ownership across lazy restart and DLL shutdown.
    // A finished std::thread remains joinable until joined; assigning a new
    // thread into it would call std::terminate.
    std::mutex lifecycleMutex;
    std::condition_variable lifecycleCv;
    bool lifecycleJoinInProgress = false;
    mutable std::mutex snapshotMutex;
    Snapshot snapshot;

    std::mutex commandMutex;
    std::condition_variable commandCv;
    std::deque<Command> commands;

    // Written by the UE game thread and copied into create commands. EOS owner
    // thread only sees plain std::string/integer values, never UE objects.
    std::mutex gameMappingMutex;
    GameLobbyMapping gameLobbyMapping;

    std::unordered_map<std::string, ManagedLobby> managed;
    // Keyed by an opaque per-search result token, never by LobbyId. EOS can
    // return multiple valid LobbyDetails handles whose CopyInfo LobbyId text
    // collides; keying by LobbyId used to overwrite 196/197 parsed results.
    std::unordered_map<std::string, SearchHandle> searchHandles;
    std::uint64_t searchGeneration = 0;
    EOS_HLobbySearch activeSearch = nullptr;
    bool searchInFlight = false;
    bool lobbyOperationInFlight = false;

    std::unordered_map<std::string, HostRoute> hostRoutes;
    sockaddr_in localGameTarget{};

    bool loginRequestInFlight = false;
    std::uint64_t lastManagedLobbyRefreshMicros = 0;
    std::uint32_t rawSearchResultCount = 0;
    std::uint32_t copiedSearchResultCount = 0;
    std::uint32_t parsedSearchResultCount = 0;
    std::string activeSearchLobbyName;
    std::int64_t activeSearchMinMaxPlayers = 0;
    std::int64_t activeSearchMaxMaxPlayers = 0;
    std::uint32_t activeSearchMaxResults = EOS_LOBBY_MAX_SEARCH_RESULTS;

    Impl() {
        socketId.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
        strncpy_s(socketId.SocketName, sizeof(socketId.SocketName),
            kSocketName, sizeof(socketId.SocketName) - 1);
        localGameTarget.sin_family = AF_INET;
        localGameTarget.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        localGameTarget.sin_port = htons(kLocalGamePort);
        snapshot.transport = "EOS SDK discovery/managed lobbies; gameplay join uses UE open EOS:{PUID}:GameNetDriver:26";
    }

    ~Impl() { StopAndJoin(); }

    template <typename Fn>
    bool Resolve(Fn& output, const char* name, bool required = true) {
        output = sdkModule ? reinterpret_cast<Fn>(GetProcAddress(sdkModule, name)) : nullptr;
        if (!output && required) {
            SetError(std::string("EOS export missing: ") + name);
            return false;
        }
        return true;
    }

    std::string ResultName(EOS_EResult result) const {
        if (!fnResultToString) return std::to_string(static_cast<int>(result));
        const char* raw = fnResultToString(result);
        return raw ? raw : std::to_string(static_cast<int>(result));
    }

    void SetError(const std::string& error) {
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            snapshot.error = error;
            ++snapshot.revision;
        }
        LogWarning("EOS lobby service: %s", error.c_str());
    }

    void ReleaseReservedLobbySlots(std::uint32_t count = 1) noexcept {
        if (count == 0) return;
        std::uint32_t current = reservedLobbySlots.load(std::memory_order_acquire);
        for (;;) {
            const std::uint32_t desired = current > count ? current - count : 0u;
            if (reservedLobbySlots.compare_exchange_weak(
                    current, desired,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }

    void DropQueuedCommandsAfterInitializationFailure() noexcept {
        {
            std::lock_guard<std::mutex> lock(commandMutex);
            commands.clear();
        }
        // No lobby can have been created before platform/login initialization.
        // Return every API-accept-time reservation so a later retry is not
        // permanently stuck at the 16-lobby limit.
        reservedLobbySlots.store(0, std::memory_order_release);
        searchRequestPending.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            snapshot.searching = false;
            snapshot.joining = false;
            ++snapshot.revision;
        }
    }

    void ClearError() {
        std::lock_guard<std::mutex> lock(snapshotMutex);
        if (!snapshot.error.empty()) {
            snapshot.error.clear();
            ++snapshot.revision;
        }
    }

    std::string PuidToString(EOS_ProductUserId id) const {
        if (!id || !fnProductUserIdToString) return {};
        char buffer[EOS_PRODUCTUSERID_MAX_LENGTH + 1]{};
        int32_t length = static_cast<int32_t>(sizeof(buffer));
        if (fnProductUserIdToString(id, buffer, &length) != EOS_EResult::EOS_Success) {
            return {};
        }
        return std::string(buffer);
    }

    auto FindSearchHandleByLobbyId(const std::string& lobbyId) {
        return std::find_if(searchHandles.begin(), searchHandles.end(),
            [&lobbyId](const auto& entry) {
                return entry.second.info.lobbyId == lobbyId;
            });
    }

    auto FindSearchHandleByLobbyId(const std::string& lobbyId) const {
        return std::find_if(searchHandles.begin(), searchHandles.end(),
            [&lobbyId](const auto& entry) {
                return entry.second.info.lobbyId == lobbyId;
            });
    }

    std::string MakeSearchResultKey(std::uint32_t index) const {
        return "eos-search-" + std::to_string(searchGeneration) + "-" +
            std::to_string(index);
    }

    std::string MakeManagedResultKey(const std::string& lobbyId) const {
        return "eos-managed-" + lobbyId;
    }

    void PublishSnapshot() {
        Snapshot next;
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            next = snapshot;
        }
        next.initialized = platform != nullptr;
        next.authenticated = localUserId != nullptr;
        next.searching = searchInFlight || searchRequestPending.load(std::memory_order_acquire);
        next.joining = false;
        next.proxyRunning = !managed.empty();
        next.localProductUserId = PuidToString(localUserId);
        next.reservedLobbySlots = reservedLobbySlots.load(std::memory_order_acquire);
        next.rawSearchResultCount = rawSearchResultCount;
        next.copiedSearchResultCount = copiedSearchResultCount;
        next.parsedSearchResultCount = parsedSearchResultCount;
        next.servers.clear();
        next.managedLobbies.clear();
        next.servers.reserve(searchHandles.size());
        next.managedLobbies.reserve(managed.size());
        for (const auto& entry : searchHandles) next.servers.push_back(entry.second.info);
        std::sort(next.servers.begin(), next.servers.end(),
            [](const ServerInfo& left, const ServerInfo& right) {
                if (left.managed != right.managed) return left.managed > right.managed;
                if (left.lobbyName != right.lobbyName) return left.lobbyName < right.lobbyName;
                if (left.lobbyId != right.lobbyId) return left.lobbyId < right.lobbyId;
                return left.resultKey < right.resultKey;
            });
        for (const auto& pair : managed) {
            ManagedLobbyInfo item;
            item.lobbyId = pair.first;
            item.lobbyName = pair.second.name;
            item.lobbyCode = pair.second.code;
            item.maxPlayers = pair.second.displayMax;
            item.realMaxMembers = pair.second.realMax;
            item.state = pair.second.state;
            item.currentPlayers = pair.second.currentPlayers;
            item.mappedSessionId = pair.second.gameMapping.sessionId;
            item.mappedOwnerProductUserId = pair.second.gameMapping.ownerProductUserId;
            item.mappedAddress = pair.second.gameMapping.address;
            const auto found = FindSearchHandleByLobbyId(pair.first);
            if (found != searchHandles.end()) item.currentPlayers = found->second.info.currentPlayers;
            next.managedLobbies.push_back(std::move(item));
        }
        std::sort(next.managedLobbies.begin(), next.managedLobbies.end(),
            [](const ManagedLobbyInfo& left, const ManagedLobbyInfo& right) {
                return left.lobbyId < right.lobbyId;
            });
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            next.revision = snapshot.revision + 1;
            snapshot = std::move(next);
        }
    }

    bool LoadSdkAndResolve() {
        // Never bind SEMOD's header ABI to the game's already-loaded EOS SDK.
        // EscapeTheBackrooms may ship a different EOS SDK build; calling that
        // module through structs from the user-supplied proxy SDK can corrupt
        // the stack on the first Platform/Lobby call. SEMOD therefore ships
        // the matching runtime under a private filename and loads only that
        // exact module from beside SEMOD4.dll.
        const std::filesystem::path moduleDir = CurrentModuleDirectory();
        if (moduleDir.empty()) {
            SetError("SEMOD4 module directory unavailable");
            return false;
        }
        const std::filesystem::path privateSdkPath =
            moduleDir / kPrivateSdkDllName;
        sdkModule = LoadLibraryExW(
            privateSdkPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        sdkLoadedByUs = sdkModule != nullptr;
        if (!sdkModule) {
            SetError("private SEMOD EOS SDK not found: " +
                WideToUtf8(privateSdkPath.wstring()) +
                " (win32=" + std::to_string(GetLastError()) + ")");
            return false;
        }

        // Namespace only this private module's WinCred imports. This prevents
        // auxiliary DeviceID persistence from touching the game's own EOS
        // credential target while keeping the EOS DeviceID flow itself intact.
        std::string profileError;
        if (!deviceIdProfileHook.Install(
                sdkModule, kDeviceIdProfile, profileError)) {
            SetError("private EOS DeviceID profile isolation failed: " + profileError);
            FreeLibrary(sdkModule);
            sdkModule = nullptr;
            sdkLoadedByUs = false;
            return false;
        }
#define EOS_RESOLVE_REQUIRED(member, symbol) if (!Resolve(member, symbol, true)) return false
#define EOS_RESOLVE_OPTIONAL(member, symbol) (void)Resolve(member, symbol, false)
        EOS_RESOLVE_REQUIRED(fnInitialize, "EOS_Initialize");
        EOS_RESOLVE_REQUIRED(fnShutdown, "EOS_Shutdown");
        EOS_RESOLVE_REQUIRED(fnPlatformCreate, "EOS_Platform_Create");
        EOS_RESOLVE_REQUIRED(fnPlatformRelease, "EOS_Platform_Release");
        EOS_RESOLVE_REQUIRED(fnPlatformTick, "EOS_Platform_Tick");
        EOS_RESOLVE_REQUIRED(fnGetConnect, "EOS_Platform_GetConnectInterface");
        EOS_RESOLVE_REQUIRED(fnGetLobby, "EOS_Platform_GetLobbyInterface");
        EOS_RESOLVE_REQUIRED(fnGetP2P, "EOS_Platform_GetP2PInterface");
        EOS_RESOLVE_REQUIRED(fnCreateDeviceId, "EOS_Connect_CreateDeviceId");
        EOS_RESOLVE_REQUIRED(fnConnectLogin, "EOS_Connect_Login");
        EOS_RESOLVE_REQUIRED(fnCreateUser, "EOS_Connect_CreateUser");
        EOS_RESOLVE_REQUIRED(fnProductUserIdToString, "EOS_ProductUserId_ToString");
        EOS_RESOLVE_REQUIRED(fnProductUserIdFromString, "EOS_ProductUserId_FromString");
        EOS_RESOLVE_REQUIRED(fnProductUserIdIsValid, "EOS_ProductUserId_IsValid");
        EOS_RESOLVE_REQUIRED(fnResultToString, "EOS_EResult_ToString");

        EOS_RESOLVE_REQUIRED(fnCreateLobby, "EOS_Lobby_CreateLobby");
        EOS_RESOLVE_REQUIRED(fnDestroyLobby, "EOS_Lobby_DestroyLobby");
        EOS_RESOLVE_REQUIRED(fnCopyLobbyDetails, "EOS_Lobby_CopyLobbyDetailsHandle");
        EOS_RESOLVE_REQUIRED(fnCreateModification, "EOS_Lobby_UpdateLobbyModification");
        EOS_RESOLVE_REQUIRED(fnSetMaxMembers, "EOS_LobbyModification_SetMaxMembers");
        EOS_RESOLVE_REQUIRED(fnAddAttribute, "EOS_LobbyModification_AddAttribute");
        EOS_RESOLVE_REQUIRED(fnUpdateLobby, "EOS_Lobby_UpdateLobby");
        EOS_RESOLVE_REQUIRED(fnReleaseModification, "EOS_LobbyModification_Release");
        EOS_RESOLVE_REQUIRED(fnCreateLobbySearch, "EOS_Lobby_CreateLobbySearch");
        EOS_RESOLVE_REQUIRED(fnSearchSetParameter, "EOS_LobbySearch_SetParameter");
        EOS_RESOLVE_REQUIRED(fnSearchFind, "EOS_LobbySearch_Find");
        EOS_RESOLVE_REQUIRED(fnSearchGetCount, "EOS_LobbySearch_GetSearchResultCount");
        EOS_RESOLVE_REQUIRED(fnSearchCopyResult, "EOS_LobbySearch_CopySearchResultByIndex");
        EOS_RESOLVE_REQUIRED(fnSearchRelease, "EOS_LobbySearch_Release");
        EOS_RESOLVE_REQUIRED(fnDetailsCopyInfo, "EOS_LobbyDetails_CopyInfo");
        EOS_RESOLVE_REQUIRED(fnDetailsInfoRelease, "EOS_LobbyDetails_Info_Release");
        EOS_RESOLVE_REQUIRED(fnDetailsGetAttributeCount, "EOS_LobbyDetails_GetAttributeCount");
        EOS_RESOLVE_REQUIRED(fnDetailsCopyAttributeByIndex, "EOS_LobbyDetails_CopyAttributeByIndex");
        EOS_RESOLVE_REQUIRED(fnDetailsGetMemberCount, "EOS_LobbyDetails_GetMemberCount");
        EOS_RESOLVE_REQUIRED(fnLobbyAttributeRelease, "EOS_Lobby_Attribute_Release");
        EOS_RESOLVE_REQUIRED(fnLobbyDetailsRelease, "EOS_LobbyDetails_Release");
        EOS_RESOLVE_OPTIONAL(fnLeaveLobby, "EOS_Lobby_LeaveLobby");

        EOS_RESOLVE_OPTIONAL(fnSetPortRange, "EOS_P2P_SetPortRange");
        EOS_RESOLVE_REQUIRED(fnGetNextPacketSize, "EOS_P2P_GetNextReceivedPacketSize");
        EOS_RESOLVE_REQUIRED(fnReceivePacket, "EOS_P2P_ReceivePacket");
        EOS_RESOLVE_REQUIRED(fnSendPacket, "EOS_P2P_SendPacket");
        EOS_RESOLVE_REQUIRED(fnAddConnectionRequest, "EOS_P2P_AddNotifyPeerConnectionRequest");
        EOS_RESOLVE_REQUIRED(fnRemoveConnectionRequest, "EOS_P2P_RemoveNotifyPeerConnectionRequest");
        EOS_RESOLVE_REQUIRED(fnAcceptConnection, "EOS_P2P_AcceptConnection");
#undef EOS_RESOLVE_OPTIONAL
#undef EOS_RESOLVE_REQUIRED
        return true;
    }

    bool InitializePlatform() {
        if (kClientId[0] == '\0' || kClientSecret[0] == '\0') {
            SetError("EOS client credentials are not configured for this build");
            return false;
        }

        WSADATA ws{};
        if (WSAStartup(MAKEWORD(2, 2), &ws) != 0) {
            SetError("WSAStartup failed");
            return false;
        }
        winsockInitialized = true;

        if (!LoadSdkAndResolve()) return false;

        EOS_InitializeOptions init{};
        init.ApiVersion = EOS_INITIALIZE_API_LATEST;
        init.ProductName = kProductName;
        init.ProductVersion = kProductVersion;
        const EOS_EResult initResult = fnInitialize(&init);
        if (initResult != EOS_EResult::EOS_Success &&
            initResult != EOS_EResult::EOS_AlreadyConfigured) {
            SetError("EOS_Initialize failed: " + ResultName(initResult));
            return false;
        }
        ownsEosInitialization = initResult == EOS_EResult::EOS_Success;

        EOS_Platform_Options options{};
        options.ApiVersion = EOS_PLATFORM_OPTIONS_API_LATEST;
        options.ProductId = kProductId;
        options.SandboxId = kSandboxId;
        options.DeploymentId = kDeploymentId;
        options.ClientCredentials.ClientId = kClientId;
        options.ClientCredentials.ClientSecret = kClientSecret;
        options.bIsServer = EOS_FALSE;
        options.EncryptionKey = kEncryptionKey;
        options.Flags = EOS_PF_DISABLE_OVERLAY | EOS_PF_DISABLE_SOCIAL_OVERLAY;
        options.TickBudgetInMilliseconds = 1;
        platform = fnPlatformCreate(&options);
        if (!platform) {
            SetError("EOS_Platform_Create returned null");
            return false;
        }
        connect = fnGetConnect(platform);
        lobby = fnGetLobby(platform);
        p2p = fnGetP2P(platform);
        if (!connect || !lobby || !p2p) {
            SetError("EOS platform interfaces unavailable");
            return false;
        }

        // The game commonly owns UDP 7777. Force this auxiliary EOS platform
        // onto an OS-assigned P2P port so it cannot steal the UE NetDriver port.
        if (fnSetPortRange) {
            EOS_P2P_SetPortRangeOptions port{};
            port.ApiVersion = EOS_P2P_SETPORTRANGE_API_LATEST;
            port.Port = 0;
            port.MaxAdditionalPortsToTry = 0;
            EOS_EResult result = fnSetPortRange(p2p, &port);
            if (result != EOS_EResult::EOS_Success) {
                port.Port = 30000;
                port.MaxAdditionalPortsToTry = 32;
                result = fnSetPortRange(p2p, &port);
            }
            if (result != EOS_EResult::EOS_Success) {
                LogWarning("EOS lobby service could not move auxiliary P2P port: %s",
                    ResultName(result).c_str());
            }
        }

        // Register the incoming P2P connection notification only after
        // Connect login succeeds. The EOS options require a valid LocalUserId
        // and the GameNetDriver SocketId; registering here with null fields can
        // silently miss peer requests on some SDK/backend versions.
        BeginDeviceLogin();
        PublishSnapshot();
        LogInfo("EOS lobby service initialized on dedicated owner thread.");
        return true;
    }

    void BeginDeviceLogin() {
        if (!connect || !fnCreateDeviceId || loginRequestInFlight) return;
        EOS_Connect_CreateDeviceIdOptions options{};
        options.ApiVersion = EOS_CONNECT_CREATEDEVICEID_API_LATEST;
        options.DeviceModel = kDeviceModel;
        loginRequestInFlight = true;
        fnCreateDeviceId(connect, &options, this, &Impl::OnCreateDeviceId);
    }

    void BeginConnectLogin() {
        if (!connect || !fnConnectLogin) return;
        EOS_Connect_Credentials credentials{};
        credentials.ApiVersion = EOS_CONNECT_CREDENTIALS_API_LATEST;
        credentials.Token = nullptr;
        credentials.Type = EOS_EExternalCredentialType::EOS_ECT_DEVICEID_ACCESS_TOKEN;
        EOS_Connect_UserLoginInfo loginInfo{};
        loginInfo.ApiVersion = EOS_CONNECT_USERLOGININFO_API_LATEST;
        loginInfo.DisplayName = kDisplayName;
        EOS_Connect_LoginOptions options{};
        options.ApiVersion = EOS_CONNECT_LOGIN_API_LATEST;
        options.Credentials = &credentials;
        options.UserLoginInfo = &loginInfo;
        loginRequestInFlight = true;
        fnConnectLogin(connect, &options, this, &Impl::OnConnectLogin);
    }

    void RegisterP2PConnectionNotify() {
        if (!p2p || !localUserId || !fnAddConnectionRequest) return;
        if (connectionRequestNotify != EOS_INVALID_NOTIFICATIONID) return;
        EOS_P2P_AddNotifyPeerConnectionRequestOptions request{};
        request.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONREQUEST_API_LATEST;
        request.LocalUserId = localUserId;
        request.SocketId = &socketId;
        connectionRequestNotify = fnAddConnectionRequest(
            p2p, &request, this, &Impl::OnIncomingConnectionRequest);
        if (connectionRequestNotify == EOS_INVALID_NOTIFICATIONID) {
            LogWarning("EOS lobby service failed to register P2P connection request notification.");
        }
    }

    static void EOS_CALL OnCreateDeviceId(const EOS_Connect_CreateDeviceIdCallbackInfo* data) {
        if (!data || !data->ClientData) return;
        auto* self = static_cast<Impl*>(data->ClientData);
        self->loginRequestInFlight = false;
        if (data->ResultCode == EOS_EResult::EOS_Success ||
            data->ResultCode == EOS_EResult::EOS_DuplicateNotAllowed) {
            self->BeginConnectLogin();
            return;
        }
        self->SetError("EOS_Connect_CreateDeviceId failed: " + self->ResultName(data->ResultCode));
    }

    static void EOS_CALL OnConnectLogin(const EOS_Connect_LoginCallbackInfo* data) {
        if (!data || !data->ClientData) return;
        auto* self = static_cast<Impl*>(data->ClientData);
        self->loginRequestInFlight = false;
        if (data->ResultCode == EOS_EResult::EOS_Success && data->LocalUserId) {
            self->localUserId = data->LocalUserId;
            self->RegisterP2PConnectionNotify();
            self->ClearError();
            self->PublishSnapshot();
            LogInfo("EOS lobby service login complete: PUID=%s",
                self->PuidToString(data->LocalUserId).c_str());
            return;
        }
        if (data->ResultCode == EOS_EResult::EOS_InvalidUser &&
            data->ContinuanceToken && self->fnCreateUser) {
            EOS_Connect_CreateUserOptions options{};
            options.ApiVersion = EOS_CONNECT_CREATEUSER_API_LATEST;
            options.ContinuanceToken = data->ContinuanceToken;
            self->loginRequestInFlight = true;
            self->fnCreateUser(self->connect, &options, self, &Impl::OnCreateUser);
            return;
        }
        self->SetError("EOS_Connect_Login failed: " + self->ResultName(data->ResultCode));
    }

    static void EOS_CALL OnCreateUser(const EOS_Connect_CreateUserCallbackInfo* data) {
        if (!data || !data->ClientData) return;
        auto* self = static_cast<Impl*>(data->ClientData);
        self->loginRequestInFlight = false;
        if (data->ResultCode == EOS_EResult::EOS_Success && data->LocalUserId) {
            self->localUserId = data->LocalUserId;
            self->RegisterP2PConnectionNotify();
            self->ClearError();
            self->PublishSnapshot();
            LogInfo("EOS lobby service DeviceID user created: PUID=%s",
                self->PuidToString(data->LocalUserId).c_str());
            return;
        }
        self->SetError("EOS_Connect_CreateUser failed: " + self->ResultName(data->ResultCode));
    }

    void Queue(Command command) {
        {
            std::lock_guard<std::mutex> lock(commandMutex);
            commands.push_back(std::move(command));
        }
        commandCv.notify_one();
    }

    void QueueLatestRemap(const GameLobbyMapping& mapping) {
        {
            std::lock_guard<std::mutex> lock(commandMutex);
            // Host lobby recreation can expose a short transition through
            // multiple identities. Keep only the newest not-yet-executed
            // one-to-many remap so 16 aliases cannot accumulate stale remap
            // batches behind EOS callbacks. An already in-flight update may
            // finish, then this newest batch deterministically wins.
            commands.erase(
                std::remove_if(commands.begin(), commands.end(),
                    [](const Command& queued) {
                        return queued.kind == CommandKind::RemapAll ||
                            queued.kind == CommandKind::RemapOne;
                    }),
                commands.end());
            Command command;
            command.kind = CommandKind::RemapAll;
            command.gameMapping = mapping;
            commands.push_back(std::move(command));
        }
        commandCv.notify_one();
    }

    void WorkerMain() {
        if (!InitializePlatform()) {
            {
                // Serialize failure publication with API-thread request
                // admission. A request accepted before this lock is cleared
                // below; a request arriving after it observes the failure and
                // is rejected instead of becoming an orphaned queued command.
                std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
                initializationFailed.store(true, std::memory_order_release);
                DropQueuedCommandsAfterInitializationFailure();
            }
            Cleanup();
            started.store(false, std::memory_order_release);
            return;
        }
        initializationFailed.store(false, std::memory_order_release);
        while (!stop.load(std::memory_order_acquire)) {
            if (fnPlatformTick && platform) fnPlatformTick(platform);
            if (localUserId) {
                ProcessOneCommand();
                RefreshManagedLobbyCounts();
            }
            PumpP2P();

            std::unique_lock<std::mutex> lock(commandMutex);
            const bool highActivity = !hostRoutes.empty();
            commandCv.wait_for(lock, std::chrono::milliseconds(highActivity ? 1 : 5), [this] {
                return stop.load(std::memory_order_acquire) || !commands.empty();
            });
        }
        Cleanup();
        started.store(false, std::memory_order_release);
    }

    void ProcessOneCommand() {
        if (lobbyOperationInFlight || searchInFlight) return;
        Command command;
        {
            std::lock_guard<std::mutex> lock(commandMutex);
            if (commands.empty()) return;
            command = std::move(commands.front());
            commands.pop_front();
        }
        switch (command.kind) {
        case CommandKind::Search: StartSearch(command); break;
        case CommandKind::Create:
            for (std::uint32_t i = 0; i < command.count; ++i) {
                Command one;
                one.kind = CommandKind::Create;
                one.name = command.name;
                one.displayMax = command.displayMax;
                one.gameMapping = command.gameMapping;
                if (i == 0) {
                    StartCreate(one.name, one.displayMax, one.gameMapping);
                } else {
                    std::lock_guard<std::mutex> lock(commandMutex);
                    commands.push_front(std::move(one));
                }
            }
            break;
        case CommandKind::UpdateOne:
            StartUpdate(command.lobbyId, command.optionalName, command.optionalMax);
            break;
        case CommandKind::UpdateAll: {
            std::vector<std::string> ids;
            ids.reserve(managed.size());
            for (const auto& pair : managed) ids.push_back(pair.first);
            if (ids.empty()) break;
            // Preserve deterministic order and queue all but the first.
            std::sort(ids.begin(), ids.end());
            for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                Command one;
                one.kind = CommandKind::UpdateOne;
                one.lobbyId = *it;
                one.optionalName = command.optionalName;
                one.optionalMax = command.optionalMax;
                std::lock_guard<std::mutex> lock(commandMutex);
                commands.push_front(std::move(one));
            }
            break;
        }
        case CommandKind::RemapOne:
            StartRemap(command.lobbyId, command.gameMapping);
            break;
        case CommandKind::RemapAll: {
            std::vector<std::string> ids;
            ids.reserve(managed.size());
            for (const auto& pair : managed) ids.push_back(pair.first);
            std::sort(ids.begin(), ids.end());
            // Queue one update per managed alias.  Each alias remains a distinct
            // EOS lobby, but all of them advertise the same current game-owned
            // session/PUID/address.
            for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                Command one;
                one.kind = CommandKind::RemapOne;
                one.lobbyId = *it;
                one.gameMapping = command.gameMapping;
                std::lock_guard<std::mutex> lock(commandMutex);
                commands.push_front(std::move(one));
            }
            break;
        }
        case CommandKind::DestroyOne: StartDestroy(command.lobbyId); break;
        case CommandKind::DestroyAll: {
            std::vector<std::string> ids;
            for (const auto& pair : managed) ids.push_back(pair.first);
            std::sort(ids.begin(), ids.end());
            for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
                Command one;
                one.kind = CommandKind::DestroyOne;
                one.lobbyId = *it;
                std::lock_guard<std::mutex> lock(commandMutex);
                commands.push_front(std::move(one));
            }
            break;
        }
        }
    }

    void RefreshManagedLobbyCounts() {
        if (!lobby || !localUserId || !fnCopyLobbyDetails || managed.empty()) return;
        const std::uint64_t now = MonotonicMicros();
        constexpr std::uint64_t kRefreshIntervalMicros = 1000000ull;
        if (lastManagedLobbyRefreshMicros != 0 &&
            now - lastManagedLobbyRefreshMicros < kRefreshIntervalMicros) {
            return;
        }
        lastManagedLobbyRefreshMicros = now;

        bool changed = false;
        for (auto& pair : managed) {
            EOS_Lobby_CopyLobbyDetailsHandleOptions options{};
            options.ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLE_API_LATEST;
            options.LobbyId = pair.first.c_str();
            options.LocalUserId = localUserId;
            EOS_HLobbyDetails details = nullptr;
            if (fnCopyLobbyDetails(lobby, &options, &details) != EOS_EResult::EOS_Success ||
                !details) {
                continue;
            }
            EOS_LobbyDetails_GetMemberCountOptions count{};
            count.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERCOUNT_API_LATEST;
            const std::int64_t current = fnDetailsGetMemberCount
                ? static_cast<std::int64_t>(fnDetailsGetMemberCount(details, &count)) : 0;
            if (pair.second.currentPlayers != current) {
                pair.second.currentPlayers = current;
                changed = true;
            }
            fnLobbyDetailsRelease(details);
        }
        if (changed) PublishSnapshot();
    }

    void StartCreate(const std::string& name,
                     std::int64_t displayMax,
                     const GameLobbyMapping& gameMapping) {
        if (managed.size() >= EOS_LOBBY_MAX_LOBBIES) {
            ReleaseReservedLobbySlots();
            SetError("EOS lobby limit reached (16)");
            return;
        }
        auto* context = new (std::nothrow) CreateContext{};
        if (!context) {
            ReleaseReservedLobbySlots();
            SetError("EOS create context allocation failed");
            return;
        }
        context->self = this;
        context->name = TrimAscii(name);
        context->displayMax = ClampDisplayMax(displayMax);
        context->realMax = RealLobbyMax(context->displayMax);
        context->gameMapping = gameMapping;

        EOS_Lobby_CreateLobbyOptions options{};
        options.ApiVersion = EOS_LOBBY_CREATELOBBY_API_LATEST;
        options.LocalUserId = localUserId;
        options.MaxLobbyMembers = context->realMax;
        options.PermissionLevel = EOS_ELobbyPermissionLevel::EOS_LPL_PUBLICADVERTISED;
        options.bPresenceEnabled = EOS_FALSE;
        options.bAllowInvites = EOS_TRUE;
        options.BucketId = kBucketId;
        options.bDisableHostMigration = EOS_FALSE;
        options.bEnableRTCRoom = EOS_FALSE;
        options.LocalRTCOptions = nullptr;
        options.LobbyId = nullptr;
        options.bEnableJoinById = EOS_TRUE;
        options.bRejoinAfterKickRequiresInvite = EOS_FALSE;
        options.AllowedPlatformIds = nullptr;
        options.AllowedPlatformIdsCount = 0;
        options.bCrossplayOptOut = EOS_FALSE;
        lobbyOperationInFlight = true;
        fnCreateLobby(lobby, &options, context, &Impl::OnCreateLobby);
        PublishSnapshot();
    }

    static void EOS_CALL OnCreateLobby(const EOS_Lobby_CreateLobbyCallbackInfo* data) {
        std::unique_ptr<CreateContext> context(data && data->ClientData
            ? static_cast<CreateContext*>(data->ClientData) : nullptr);
        if (!context || !context->self) return;
        Impl* self = context->self;
        if (!data || data->ResultCode != EOS_EResult::EOS_Success || !data->LobbyId) {
            self->lobbyOperationInFlight = false;
            self->ReleaseReservedLobbySlots();
            self->SetError("EOS_Lobby_CreateLobby failed: " +
                self->ResultName(data ? data->ResultCode : EOS_EResult::EOS_UnexpectedError));
            self->PublishSnapshot();
            return;
        }
        const std::string lobbyId = data->LobbyId;
        ManagedLobby item;
        item.name = context->name;
        item.displayMax = context->displayMax;
        item.realMax = context->realMax;
        item.currentPlayers = 1;
        for (std::size_t attempt = 0; attempt < 32; ++attempt) {
            item.code = GenerateLobbyCode();
            const bool duplicate = std::any_of(self->managed.begin(), self->managed.end(),
                [&item](const auto& pair) { return pair.second.code == item.code; });
            if (!duplicate) break;
        }
        item.state = "publishing";
        item.gameMapping = context->gameMapping;
        self->managed[lobbyId] = item;
        self->PublishCreateAttributes(lobbyId, *context);
    }

    bool AddStringAttribute(EOS_HLobbyModification modification,
                            const char* key,
                            const std::string& value) {
        EOS_Lobby_AttributeData data{};
        data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
        data.Key = key;
        data.ValueType = EOS_ELobbyAttributeType::EOS_AT_STRING;
        data.Value.AsUtf8 = value.c_str();
        EOS_LobbyModification_AddAttributeOptions options{};
        options.ApiVersion = EOS_LOBBYMODIFICATION_ADDATTRIBUTE_API_LATEST;
        options.Attribute = &data;
        options.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
        return fnAddAttribute(modification, &options) == EOS_EResult::EOS_Success;
    }

    bool AddIntAttribute(EOS_HLobbyModification modification,
                         const char* key,
                         std::int64_t value) {
        EOS_Lobby_AttributeData data{};
        data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
        data.Key = key;
        data.ValueType = EOS_ELobbyAttributeType::EOS_AT_INT64;
        data.Value.AsInt64 = value;
        EOS_LobbyModification_AddAttributeOptions options{};
        options.ApiVersion = EOS_LOBBYMODIFICATION_ADDATTRIBUTE_API_LATEST;
        options.Attribute = &data;
        options.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
        return fnAddAttribute(modification, &options) == EOS_EResult::EOS_Success;
    }

    bool AddBoolAttribute(EOS_HLobbyModification modification,
                          const char* key,
                          bool value) {
        EOS_Lobby_AttributeData data{};
        data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
        data.Key = key;
        data.ValueType = EOS_ELobbyAttributeType::EOS_AT_BOOLEAN;
        data.Value.AsBool = value ? EOS_TRUE : EOS_FALSE;
        EOS_LobbyModification_AddAttributeOptions options{};
        options.ApiVersion = EOS_LOBBYMODIFICATION_ADDATTRIBUTE_API_LATEST;
        options.Attribute = &data;
        options.Visibility = EOS_ELobbyAttributeVisibility::EOS_LAT_PUBLIC;
        return fnAddAttribute(modification, &options) == EOS_EResult::EOS_Success;
    }

    void DestroyFailedCreate(const std::string& lobbyId, const std::string& error) {
        auto it = managed.find(lobbyId);
        if (it != managed.end()) it->second.state = "cleanup";
        lobbyOperationInFlight = false;
        SetError(error);
        if (it != managed.end()) {
            StartDestroy(lobbyId, true);
        } else {
            ReleaseReservedLobbySlots();
            PublishSnapshot();
        }
    }

    void PublishCreateAttributes(const std::string& lobbyId,
                                 const CreateContext& context) {
        EOS_Lobby_UpdateLobbyModificationOptions modify{};
        modify.ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST;
        modify.LocalUserId = localUserId;
        modify.LobbyId = lobbyId.c_str();
        EOS_HLobbyModification modification = nullptr;
        const EOS_EResult result = fnCreateModification(lobby, &modify, &modification);
        if (result != EOS_EResult::EOS_Success || !modification) {
            DestroyFailedCreate(lobbyId,
                "EOS_Lobby_UpdateLobbyModification(create) failed: " + ResultName(result));
            return;
        }

        // The EOS lobby created by SEMOD is only a public directory/alias entry.
        // It must advertise the host game's CURRENT session identity rather than
        // the auxiliary DeviceID/PUID used by this isolated EOS worker. Otherwise
        // remote clients resolve the SEMOD helper as the gameplay host and cannot
        // enter the real EscapeTheBackrooms lobby.
        const GameLobbyMapping& mapping = context.gameMapping;
        const std::string mappedSessionId = mapping.sessionId.empty() ? lobbyId : mapping.sessionId;
        const std::string auxiliaryOwnerId = PuidToString(localUserId);
        const std::string mappedOwnerId = mapping.ownerProductUserId.empty()
            ? auxiliaryOwnerId : mapping.ownerProductUserId;
        const std::string owningUserId = mappedOwnerId.empty() ? std::string{} : "|" + mappedOwnerId;
        const std::string mappedAddress = !mapping.address.empty()
            ? mapping.address
            : (!mappedOwnerId.empty()
                ? std::string("EOS:") + mappedOwnerId + ":GameNetDriver:26"
                : std::string{});
        const std::string encodedName = EncodeRoomName(context.name);
        const std::string code = managed[lobbyId].code;
        const std::string platformName = mapping.platform.empty() ? "Windows" : mapping.platform;
        const std::string sessionType = mapping.baseSessionType.empty() ? "EOS" : mapping.baseSessionType;
        const std::string templateName = mapping.sessionTemplateName.empty()
            ? "GameSession" : mapping.sessionTemplateName;
        const std::int32_t buildId = mapping.buildId > 0
            ? mapping.buildId : static_cast<std::int32_t>(kBuildUniqueId);
        bool ok = true;
        ok = AddStringAttribute(modification, "OWNINGUSERNAME",
            mapping.ownerName.empty() ? context.name : mapping.ownerName) && ok;
        ok = AddBoolAttribute(modification, "BUSESSTATS", false) && ok;
        ok = AddBoolAttribute(modification, "PRIVATE", false) && ok;
        ok = AddBoolAttribute(modification, "LOBBYSEARCH", true) && ok;
        ok = AddStringAttribute(modification, "PLATFORM", platformName) && ok;
        ok = AddIntAttribute(modification, "NUMPRIVATECONNECTIONS", 0) && ok;
        ok = AddStringAttribute(modification, "BASESESSIONTYPE", sessionType) && ok;
        ok = AddStringAttribute(modification, "EOSSESSIONID", mappedSessionId) && ok;
        if (!owningUserId.empty())
            ok = AddStringAttribute(modification, "OWNINGUSERID", owningUserId) && ok;
        if (!mappedAddress.empty())
            ok = AddStringAttribute(modification, "ADDRESS", mappedAddress) && ok;
        // Keep a SEMOD-owned namespace in addition to ETB's conventional keys.
        // The helper lobby's SDK owner is the auxiliary DeviceID PUID, so these
        // explicit fields are the authoritative one-to-many alias mapping used
        // by SEMOD clients when several public directory lobbies all point at
        // the host's single real game-owned EOS lobby/session.
        ok = AddBoolAttribute(modification, "SEMOD_MAPPED_ALIAS", true) && ok;
        ok = AddStringAttribute(modification, "SEMOD_GAME_SESSION_ID", mappedSessionId) && ok;
        if (!mappedOwnerId.empty())
            ok = AddStringAttribute(modification, "SEMOD_GAME_OWNER_PUID", mappedOwnerId) && ok;
        if (!mappedAddress.empty())
            ok = AddStringAttribute(modification, "SEMOD_GAME_ADDRESS", mappedAddress) && ok;
        ok = AddStringAttribute(modification, "LOBBYCODE", code) && ok;
        ok = AddBoolAttribute(modification, "CANCROSSPLAY", true) && ok;
        ok = AddStringAttribute(modification, "BASESESSIONID", mappedSessionId) && ok;
        ok = AddBoolAttribute(modification, "PRESENCESEARCH", true) && ok;
        ok = AddIntAttribute(modification, "NUMPUBLICCONNECTIONS", context.displayMax) && ok;
        ok = AddStringAttribute(modification, "SESSIONTEMPLATENAME", templateName) && ok;
        ok = AddIntAttribute(modification, "BUILDUNIQUEID", buildId) && ok;
        ok = AddBoolAttribute(modification, "BANTICHEATPROTECTED", false) && ok;
        ok = AddBoolAttribute(modification, "BISDEDICATED", false) && ok;
        ok = AddStringAttribute(modification, "SERVERNAMEBASE64", encodedName) && ok;
        ok = AddBoolAttribute(modification, "CAN_JOIN", true) && ok;
        if (!ok) {
            fnReleaseModification(modification);
            DestroyFailedCreate(lobbyId,
                "one or more ETB EOS lobby attributes could not be published");
            return;
        }

        auto* update = new (std::nothrow) UpdateContext{};
        if (!update) {
            fnReleaseModification(modification);
            DestroyFailedCreate(lobbyId, "EOS create publish context allocation failed");
            return;
        }
        update->self = this;
        update->lobbyId = lobbyId;
        update->name = context.name;
        update->displayMax = context.displayMax;
        update->destroyOnFailure = true;
        EOS_Lobby_UpdateLobbyOptions options{};
        options.ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST;
        options.LobbyModificationHandle = modification;
        fnUpdateLobby(lobby, &options, update, &Impl::OnLobbyUpdated);
        fnReleaseModification(modification);
    }

    void StartRemap(const std::string& lobbyId,
                    const GameLobbyMapping& mapping) {
        auto it = managed.find(lobbyId);
        if (it == managed.end()) return;
        if (mapping.sessionId.empty() || mapping.ownerProductUserId.empty()) {
            SetError("EOS remap rejected: current game session/PUID missing");
            return;
        }

        EOS_Lobby_UpdateLobbyModificationOptions modify{};
        modify.ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST;
        modify.LocalUserId = localUserId;
        modify.LobbyId = lobbyId.c_str();
        EOS_HLobbyModification modification = nullptr;
        const EOS_EResult result = fnCreateModification(lobby, &modify, &modification);
        if (result != EOS_EResult::EOS_Success || !modification) {
            SetError("EOS_Lobby_UpdateLobbyModification(remap) failed: " + ResultName(result));
            return;
        }

        const std::string mappedSessionId = mapping.sessionId;
        const std::string mappedOwnerId = mapping.ownerProductUserId;
        const std::string owningUserId = "|" + mappedOwnerId;
        const std::string mappedAddress = !mapping.address.empty()
            ? mapping.address
            : std::string("EOS:") + mappedOwnerId + ":GameNetDriver:26";
        const std::string platformName = mapping.platform.empty() ? "Windows" : mapping.platform;
        const std::string sessionType = mapping.baseSessionType.empty() ? "EOS" : mapping.baseSessionType;
        const std::string templateName = mapping.sessionTemplateName.empty()
            ? "GameSession" : mapping.sessionTemplateName;
        const std::int32_t buildId = mapping.buildId > 0
            ? mapping.buildId : static_cast<std::int32_t>(kBuildUniqueId);

        bool ok = true;
        ok = AddStringAttribute(modification, "EOSSESSIONID", mappedSessionId) && ok;
        ok = AddStringAttribute(modification, "BASESESSIONID", mappedSessionId) && ok;
        ok = AddStringAttribute(modification, "OWNINGUSERID", owningUserId) && ok;
        ok = AddStringAttribute(modification, "ADDRESS", mappedAddress) && ok;
        ok = AddStringAttribute(modification, "PLATFORM", platformName) && ok;
        ok = AddStringAttribute(modification, "BASESESSIONTYPE", sessionType) && ok;
        ok = AddStringAttribute(modification, "SESSIONTEMPLATENAME", templateName) && ok;
        ok = AddIntAttribute(modification, "BUILDUNIQUEID", buildId) && ok;
        ok = AddBoolAttribute(modification, "CAN_JOIN", true) && ok;
        ok = AddBoolAttribute(modification, "SEMOD_MAPPED_ALIAS", true) && ok;
        ok = AddStringAttribute(modification, "SEMOD_GAME_SESSION_ID", mappedSessionId) && ok;
        ok = AddStringAttribute(modification, "SEMOD_GAME_OWNER_PUID", mappedOwnerId) && ok;
        ok = AddStringAttribute(modification, "SEMOD_GAME_ADDRESS", mappedAddress) && ok;
        if (!mapping.ownerName.empty())
            ok = AddStringAttribute(modification, "OWNINGUSERNAME", mapping.ownerName) && ok;

        if (!ok) {
            fnReleaseModification(modification);
            it->second.state = "mapping_error";
            SetError("EOS alias remap attributes rejected by SDK");
            PublishSnapshot();
            return;
        }

        auto* context = new (std::nothrow) UpdateContext{};
        if (!context) {
            fnReleaseModification(modification);
            SetError("EOS remap context allocation failed");
            return;
        }
        context->self = this;
        context->lobbyId = lobbyId;
        context->applyGameMapping = true;
        context->gameMapping = mapping;
        it->second.state = "remapping";
        lobbyOperationInFlight = true;
        EOS_Lobby_UpdateLobbyOptions options{};
        options.ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST;
        options.LobbyModificationHandle = modification;
        fnUpdateLobby(lobby, &options, context, &Impl::OnLobbyUpdated);
        fnReleaseModification(modification);
        PublishSnapshot();
    }

    void StartUpdate(const std::string& lobbyId,
                     const std::optional<std::string>& name,
                     const std::optional<std::int64_t>& displayMax) {
        auto it = managed.find(lobbyId);
        if (it == managed.end()) {
            SetError("managed EOS lobby not found: " + lobbyId);
            return;
        }
        if (!name && !displayMax) return;

        EOS_Lobby_UpdateLobbyModificationOptions modify{};
        modify.ApiVersion = EOS_LOBBY_UPDATELOBBYMODIFICATION_API_LATEST;
        modify.LocalUserId = localUserId;
        modify.LobbyId = lobbyId.c_str();
        EOS_HLobbyModification modification = nullptr;
        const EOS_EResult result = fnCreateModification(lobby, &modify, &modification);
        if (result != EOS_EResult::EOS_Success || !modification) {
            SetError("EOS_Lobby_UpdateLobbyModification(edit) failed: " + ResultName(result));
            return;
        }
        bool ok = true;
        std::optional<std::string> normalizedName;
        std::optional<std::int64_t> normalizedMax;
        if (name) {
            const std::string trimmed = TrimAscii(*name);
            if (!trimmed.empty()) {
                normalizedName = trimmed;
                ok = AddStringAttribute(modification, "SERVERNAMEBASE64",
                    EncodeRoomName(trimmed)) && ok;
                ok = AddStringAttribute(modification, "OWNINGUSERNAME", trimmed) && ok;
            }
        }
        if (displayMax) {
            normalizedMax = ClampDisplayMax(*displayMax);
            EOS_LobbyModification_SetMaxMembersOptions maxOptions{};
            maxOptions.ApiVersion = EOS_LOBBYMODIFICATION_SETMAXMEMBERS_API_LATEST;
            maxOptions.MaxMembers = RealLobbyMax(*normalizedMax);
            const EOS_EResult maxResult = fnSetMaxMembers(modification, &maxOptions);
            ok = (maxResult == EOS_EResult::EOS_Success ||
                  maxResult == EOS_EResult::EOS_NoChange) && ok;
            ok = AddIntAttribute(modification, "NUMPUBLICCONNECTIONS", *normalizedMax) && ok;
        }
        if (!ok) {
            fnReleaseModification(modification);
            SetError("EOS lobby edit rejected by SDK");
            return;
        }
        auto* context = new (std::nothrow) UpdateContext{};
        if (!context) {
            fnReleaseModification(modification);
            SetError("EOS update context allocation failed");
            return;
        }
        context->self = this;
        context->lobbyId = lobbyId;
        context->name = normalizedName;
        context->displayMax = normalizedMax;
        it->second.state = "updating";
        lobbyOperationInFlight = true;
        EOS_Lobby_UpdateLobbyOptions options{};
        options.ApiVersion = EOS_LOBBY_UPDATELOBBY_API_LATEST;
        options.LobbyModificationHandle = modification;
        fnUpdateLobby(lobby, &options, context, &Impl::OnLobbyUpdated);
        fnReleaseModification(modification);
        PublishSnapshot();
    }

    static void EOS_CALL OnLobbyUpdated(const EOS_Lobby_UpdateLobbyCallbackInfo* data) {
        std::unique_ptr<UpdateContext> context(data && data->ClientData
            ? static_cast<UpdateContext*>(data->ClientData) : nullptr);
        if (!context || !context->self) return;
        Impl* self = context->self;
        self->lobbyOperationInFlight = false;
        if (!data || data->ResultCode != EOS_EResult::EOS_Success) {
            const std::string error = "EOS_Lobby_UpdateLobby failed: " +
                self->ResultName(data ? data->ResultCode : EOS_EResult::EOS_UnexpectedError);
            if (context->destroyOnFailure) {
                self->DestroyFailedCreate(context->lobbyId, error);
            } else {
                auto it = self->managed.find(context->lobbyId);
                if (it != self->managed.end()) it->second.state = "error";
                self->SetError(error);
                self->PublishSnapshot();
            }
            return;
        }
        auto it = self->managed.find(context->lobbyId);
        if (it != self->managed.end()) {
            if (context->name) it->second.name = *context->name;
            if (context->displayMax) {
                it->second.displayMax = *context->displayMax;
                it->second.realMax = RealLobbyMax(*context->displayMax);
            }
            if (context->applyGameMapping) {
                it->second.gameMapping = context->gameMapping;
                LogInfo(
                    "EOS managed alias remapped: lobby=%s game_session=%s owner_puid=%s address=%s.",
                    context->lobbyId.c_str(),
                    context->gameMapping.sessionId.c_str(),
                    context->gameMapping.ownerProductUserId.c_str(),
                    context->gameMapping.address.c_str());
            }
            it->second.state = "ready";
        }
        self->ClearError();
        self->PublishSnapshot();
        // Normal name/max edits refresh discovery immediately. A one-to-many
        // remap can touch up to 16 aliases; do NOT enqueue one full EOS search
        // after every alias or the command queue would become remap/search/
        // remap/search. The next normal UI search will observe the new mapping.
        if (!context->applyGameMapping) {
            Command search;
            search.kind = CommandKind::Search;
            search.maxResults = EOS_LOBBY_MAX_SEARCH_RESULTS;
            self->Queue(std::move(search));
        }
    }

    void StartDestroy(const std::string& lobbyId, bool preserveError = false) {
        auto it = managed.find(lobbyId);
        if (it == managed.end()) return;
        auto* context = new (std::nothrow) DestroyContext{};
        if (!context) {
            SetError("EOS destroy context allocation failed");
            return;
        }
        context->self = this;
        context->lobbyId = lobbyId;
        context->preserveError = preserveError;
        it->second.state = preserveError ? "cleanup" : "destroying";
        lobbyOperationInFlight = true;
        EOS_Lobby_DestroyLobbyOptions options{};
        options.ApiVersion = EOS_LOBBY_DESTROYLOBBY_API_LATEST;
        options.LocalUserId = localUserId;
        options.LobbyId = lobbyId.c_str();
        fnDestroyLobby(lobby, &options, context, &Impl::OnLobbyDestroyed);
        PublishSnapshot();
    }

    static void EOS_CALL OnLobbyDestroyed(const EOS_Lobby_DestroyLobbyCallbackInfo* data) {
        std::unique_ptr<DestroyContext> context(data && data->ClientData
            ? static_cast<DestroyContext*>(data->ClientData) : nullptr);
        if (!context || !context->self) return;
        Impl* self = context->self;
        self->lobbyOperationInFlight = false;
        if (data && (data->ResultCode == EOS_EResult::EOS_Success ||
                     data->ResultCode == EOS_EResult::EOS_NotFound)) {
            self->managed.erase(context->lobbyId);
            self->ReleaseReservedLobbySlots();
            for (auto result = self->searchHandles.begin();
                 result != self->searchHandles.end();) {
                if (result->second.info.lobbyId != context->lobbyId) {
                    ++result;
                    continue;
                }
                if (result->second.details && self->fnLobbyDetailsRelease)
                    self->fnLobbyDetailsRelease(result->second.details);
                result = self->searchHandles.erase(result);
            }
            if (!context->preserveError) self->ClearError();
        } else {
            auto it = self->managed.find(context->lobbyId);
            if (it != self->managed.end()) it->second.state = "error";
            self->SetError("EOS_Lobby_DestroyLobby failed: " +
                self->ResultName(data ? data->ResultCode : EOS_EResult::EOS_UnexpectedError));
        }
        self->PublishSnapshot();
    }

    void ReleaseSearchHandles() {
        for (auto& pair : searchHandles) {
            if (pair.second.details && fnLobbyDetailsRelease)
                fnLobbyDetailsRelease(pair.second.details);
        }
        searchHandles.clear();
    }

    void MergeManagedLobbiesIntoSearchResults() {
        if (!lobby || !localUserId || !fnCopyLobbyDetails) return;
        for (auto& pair : managed) {
            if (FindSearchHandleByLobbyId(pair.first) != searchHandles.end()) continue;

            EOS_Lobby_CopyLobbyDetailsHandleOptions copy{};
            copy.ApiVersion = EOS_LOBBY_COPYLOBBYDETAILSHANDLE_API_LATEST;
            copy.LocalUserId = localUserId;
            copy.LobbyId = pair.first.c_str();
            EOS_HLobbyDetails details = nullptr;
            if (fnCopyLobbyDetails(lobby, &copy, &details) != EOS_EResult::EOS_Success ||
                !details) {
                continue;
            }

            ServerInfo info;
            if (!BuildServerInfo(details, info)) {
                fnLobbyDetailsRelease(details);
                continue;
            }
            info.managed = true;
            info.joinAllowed = false;
            info.resultKey = MakeManagedResultKey(info.lobbyId);
            const std::string managedResultKey = info.resultKey;
            pair.second.currentPlayers = info.currentPlayers;
            searchHandles.emplace(
                managedResultKey, SearchHandle{details, std::move(info)});
        }
    }

    void StartSearch(const Command& command) {
        if (!lobby || !localUserId) {
            searchRequestPending.store(false, std::memory_order_release);
            return;
        }
        if (activeSearch) {
            fnSearchRelease(activeSearch);
            activeSearch = nullptr;
        }

        const std::uint32_t maxResults = std::clamp<std::uint32_t>(
            command.maxResults, 1, EOS_LOBBY_MAX_SEARCH_RESULTS);
        const std::string lobbyName = TrimAscii(command.searchLobbyName);
        std::int64_t minMaxPlayers = std::clamp<std::int64_t>(
            command.searchMinMaxPlayers, 0, 2100000000LL);
        std::int64_t maxMaxPlayers = std::clamp<std::int64_t>(
            command.searchMaxMaxPlayers, 0, 2100000000LL);
        if (minMaxPlayers > 0 && maxMaxPlayers > 0 && minMaxPlayers > maxMaxPlayers)
            std::swap(minMaxPlayers, maxMaxPlayers);

        ++searchGeneration;
        if (searchGeneration == 0) ++searchGeneration;
        rawSearchResultCount = 0;
        copiedSearchResultCount = 0;
        parsedSearchResultCount = 0;
        ReleaseSearchHandles();

        activeSearchMaxResults = maxResults;
        activeSearchLobbyName = lobbyName;
        activeSearchMinMaxPlayers = minMaxPlayers;
        activeSearchMaxMaxPlayers = maxMaxPlayers;

        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            snapshot.searchMaxResults = maxResults;
            snapshot.searchLobbyName = lobbyName;
            snapshot.searchMinMaxPlayers = minMaxPlayers;
            snapshot.searchMaxMaxPlayers = maxMaxPlayers;
            ++snapshot.revision;
        }

        EOS_Lobby_CreateLobbySearchOptions create{};
        create.ApiVersion = EOS_LOBBY_CREATELOBBYSEARCH_API_LATEST;
        // Result count is a real EOS SDK search-handle limit. It is set before
        // EOS_LobbySearch_Find and is not an IPC/UI post-filter.
        create.MaxResults = maxResults;
        EOS_HLobbySearch search = nullptr;
        const EOS_EResult createResult = fnCreateLobbySearch(lobby, &create, &search);
        if (createResult != EOS_EResult::EOS_Success || !search) {
            searchInFlight = false;
            searchRequestPending.store(false, std::memory_order_release);
            SetError("EOS_Lobby_CreateLobbySearch failed: " + ResultName(createResult));
            PublishSnapshot();
            return;
        }

        bool hasNativeCriterion = false;
        auto setIntParameter = [&](const char* key, std::int64_t value,
                                   EOS_EComparisonOp comparison) -> bool {
            EOS_Lobby_AttributeData data{};
            data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
            data.Key = key;
            data.ValueType = EOS_ELobbyAttributeType::EOS_AT_INT64;
            data.Value.AsInt64 = value;
            EOS_LobbySearch_SetParameterOptions parameter{};
            parameter.ApiVersion = EOS_LOBBYSEARCH_SETPARAMETER_API_LATEST;
            parameter.Parameter = &data;
            parameter.ComparisonOp = comparison;
            const EOS_EResult parameterResult = fnSearchSetParameter(search, &parameter);
            if (parameterResult != EOS_EResult::EOS_Success) {
                SetError(std::string("EOS_LobbySearch_SetParameter(") + key + ") failed: " +
                    ResultName(parameterResult));
                return false;
            }
            hasNativeCriterion = true;
            return true;
        };
        auto setStringParameter = [&](const char* key, const std::string& value,
                                      EOS_EComparisonOp comparison) -> bool {
            EOS_Lobby_AttributeData data{};
            data.ApiVersion = EOS_LOBBY_ATTRIBUTEDATA_API_LATEST;
            data.Key = key;
            data.ValueType = EOS_ELobbyAttributeType::EOS_AT_STRING;
            data.Value.AsUtf8 = value.c_str();
            EOS_LobbySearch_SetParameterOptions parameter{};
            parameter.ApiVersion = EOS_LOBBYSEARCH_SETPARAMETER_API_LATEST;
            parameter.Parameter = &data;
            parameter.ComparisonOp = comparison;
            const EOS_EResult parameterResult = fnSearchSetParameter(search, &parameter);
            if (parameterResult != EOS_EResult::EOS_Success) {
                SetError(std::string("EOS_LobbySearch_SetParameter(") + key + ") failed: " +
                    ResultName(parameterResult));
                return false;
            }
            hasNativeCriterion = true;
            return true;
        };

        if (!lobbyName.empty()) {
            const std::string encodedName = EncodeRoomName(lobbyName);
            if (encodedName.empty() ||
                !setStringParameter("SERVERNAMEBASE64", encodedName,
                    EOS_EComparisonOp::EOS_CO_EQUAL)) {
                fnSearchRelease(search);
                searchRequestPending.store(false, std::memory_order_release);
                if (encodedName.empty()) SetError("EOS room-name filter encoding failed");
                PublishSnapshot();
                return;
            }
        }
        if (minMaxPlayers > 0 &&
            !setIntParameter("NUMPUBLICCONNECTIONS", minMaxPlayers,
                EOS_EComparisonOp::EOS_CO_GREATERTHANOREQUAL)) {
            fnSearchRelease(search);
            searchRequestPending.store(false, std::memory_order_release);
            PublishSnapshot();
            return;
        }
        if (maxMaxPlayers > 0 &&
            !setIntParameter("NUMPUBLICCONNECTIONS", maxMaxPlayers,
                EOS_EComparisonOp::EOS_CO_LESSTHANOREQUAL)) {
            fnSearchRelease(search);
            searchRequestPending.store(false, std::memory_order_release);
            PublishSnapshot();
            return;
        }

        // EOS LobbySearch_Find rejects a completely empty search with
        // EOS_InvalidParameters in ETB's SDK build. Keep a broad numeric
        // DISTANCE criterion only when the user supplied no real predicate.
        if (!hasNativeCriterion) {
            if (!setIntParameter("NUMPUBLICCONNECTIONS", 0,
                    EOS_EComparisonOp::EOS_CO_DISTANCE)) {
                fnSearchRelease(search);
                searchRequestPending.store(false, std::memory_order_release);
                PublishSnapshot();
                return;
            }
        }

        activeSearch = search;
        searchInFlight = true;
        ClearError();
        LogInfo(
            "EOS native lobby search: max_results=%u name_exact=%s min_max_players=%lld max_max_players=%lld.",
            maxResults, lobbyName.empty() ? "<none>" : lobbyName.c_str(),
            static_cast<long long>(minMaxPlayers),
            static_cast<long long>(maxMaxPlayers));
        EOS_LobbySearch_FindOptions find{};
        find.ApiVersion = EOS_LOBBYSEARCH_FIND_API_LATEST;
        find.LocalUserId = localUserId;
        fnSearchFind(search, &find, this, &Impl::OnSearchComplete);
        PublishSnapshot();
    }

    static void EOS_CALL OnSearchComplete(const EOS_LobbySearch_FindCallbackInfo* data) {
        if (!data || !data->ClientData) return;
        auto* self = static_cast<Impl*>(data->ClientData);
        EOS_HLobbySearch search = self->activeSearch;
        self->activeSearch = nullptr;
        self->searchInFlight = false;
        self->searchRequestPending.store(false, std::memory_order_release);
        if (!search) return;
        if (data->ResultCode != EOS_EResult::EOS_Success) {
            self->fnSearchRelease(search);
            self->SetError("EOS_LobbySearch_Find failed: " + self->ResultName(data->ResultCode));
            self->PublishSnapshot();
            return;
        }

        self->ReleaseSearchHandles();
        EOS_LobbySearch_GetSearchResultCountOptions countOptions{};
        countOptions.ApiVersion = EOS_LOBBYSEARCH_GETSEARCHRESULTCOUNT_API_LATEST;
        const std::uint32_t count = self->fnSearchGetCount(search, &countOptions);
        self->rawSearchResultCount = count;
        for (std::uint32_t i = 0; i < count; ++i) {
            EOS_LobbySearch_CopySearchResultByIndexOptions copy{};
            copy.ApiVersion = EOS_LOBBYSEARCH_COPYSEARCHRESULTBYINDEX_API_LATEST;
            copy.LobbyIndex = i;
            EOS_HLobbyDetails details = nullptr;
            if (self->fnSearchCopyResult(search, &copy, &details) != EOS_EResult::EOS_Success ||
                !details) {
                continue;
            }
            ++self->copiedSearchResultCount;
            ServerInfo info;
            if (!self->BuildServerInfo(details, info)) {
                self->fnLobbyDetailsRelease(details);
                continue;
            }
            ++self->parsedSearchResultCount;
            auto managedIt = self->managed.find(info.lobbyId);
            info.managed = managedIt != self->managed.end();
            if (managedIt != self->managed.end()) {
                managedIt->second.currentPlayers = info.currentPlayers;
                // Never start an EOS client bridge back into our own auxiliary
                // PUID. The lobby stays visible for diagnostics/management,
                // but only remote clients may join it from this process.
                info.joinAllowed = false;
            }

            // One callback index owns one independent LobbyDetails handle.
            // LobbyId is metadata, not a safe map identity: observed ETB
            // searches can parse hundreds of results while CopyInfo exposes
            // the same LobbyId text for many of them. Preserve every handle.
            info.resultKey = self->MakeSearchResultKey(i);
            const std::string resultKey = info.resultKey;
            auto [inserted, accepted] = self->searchHandles.emplace(
                resultKey, SearchHandle{details, std::move(info)});
            if (!accepted) {
                // Generation + callback index should be unique. Do not leak a
                // details handle if an impossible key collision occurs.
                self->fnLobbyDetailsRelease(details);
            }
        }
        std::vector<std::string> uniqueLobbyIds;
        uniqueLobbyIds.reserve(self->searchHandles.size());
        for (const auto& entry : self->searchHandles) {
            const std::string& lobbyId = entry.second.info.lobbyId;
            if (std::find(uniqueLobbyIds.begin(), uniqueLobbyIds.end(), lobbyId) ==
                uniqueLobbyIds.end()) {
                uniqueLobbyIds.push_back(lobbyId);
            }
        }
        LogInfo(
            "EOS lobby search callback: generation=%llu raw=%u copied=%u parsed=%u retained=%zu unique_lobby_ids=%zu.",
            static_cast<unsigned long long>(self->searchGeneration),
            self->rawSearchResultCount, self->copiedSearchResultCount,
            self->parsedSearchResultCount, self->searchHandles.size(),
            uniqueLobbyIds.size());
        // Keep the search result list SDK-authentic whenever the user supplied
        // actual native predicates. Managed SEMOD lobbies remain available in
        // managed_lobbies, but must not be injected into a filtered SDK result
        // set if EOS itself did not return them. For an unfiltered discovery we
        // preserve the historical merge behavior for locally-owned aliases.
        if (self->activeSearchLobbyName.empty() &&
            self->activeSearchMinMaxPlayers <= 0 &&
            self->activeSearchMaxMaxPlayers <= 0) {
            self->MergeManagedLobbiesIntoSearchResults();
        }
        self->fnSearchRelease(search);
        self->ClearError();
        self->PublishSnapshot();
    }

    bool BuildServerInfo(EOS_HLobbyDetails details, ServerInfo& out) {
        EOS_LobbyDetails_CopyInfoOptions options{};
        options.ApiVersion = EOS_LOBBYDETAILS_COPYINFO_API_LATEST;
        EOS_LobbyDetails_Info* info = nullptr;
        const EOS_EResult result = fnDetailsCopyInfo(details, &options, &info);
        if (result != EOS_EResult::EOS_Success || !info) return false;
        out.lobbyId = info->LobbyId ? info->LobbyId : "";
        out.eosSessionId = out.lobbyId;
        out.baseSessionId = out.lobbyId;
        out.ownerId = PuidToString(info->LobbyOwnerUserId);
        out.address = out.ownerId;
        out.baseSessionType = "EOS";
        out.platform = "Windows";
        out.connection = "P2P";
        out.realMaxMembers = info->MaxMembers;
        out.maxPlayers = info->MaxMembers;
        EOS_LobbyDetails_GetMemberCountOptions memberCountOptions{};
        memberCountOptions.ApiVersion = EOS_LOBBYDETAILS_GETMEMBERCOUNT_API_LATEST;
        const std::uint32_t memberCount = fnDetailsGetMemberCount
            ? fnDetailsGetMemberCount(details, &memberCountOptions) : 0;
        out.currentPlayers = memberCount;
        if (out.currentPlayers == 0 && info->AvailableSlots <= info->MaxMembers)
            out.currentPlayers = static_cast<std::int64_t>(info->MaxMembers - info->AvailableSlots);
        out.crossplay = true;
        out.privateLobby = false;
        out.joinAllowed = true;
        out.buildId = static_cast<std::int32_t>(kBuildUniqueId);
        std::string metadataOwnerId;
        bool semodMappedAlias = false;
        std::string semodGameSessionId;
        std::string semodGameOwnerPuid;
        std::string semodGameAddress;

        EOS_LobbyDetails_GetAttributeCountOptions countOptions{};
        countOptions.ApiVersion = EOS_LOBBYDETAILS_GETATTRIBUTECOUNT_API_LATEST;
        const std::uint32_t attributeCount = fnDetailsGetAttributeCount(details, &countOptions);
        for (std::uint32_t index = 0; index < attributeCount; ++index) {
            EOS_LobbyDetails_CopyAttributeByIndexOptions copy{};
            copy.ApiVersion = EOS_LOBBYDETAILS_COPYATTRIBUTEBYINDEX_API_LATEST;
            copy.AttrIndex = index;
            EOS_Lobby_Attribute* attribute = nullptr;
            if (fnDetailsCopyAttributeByIndex(details, &copy, &attribute) != EOS_EResult::EOS_Success ||
                !attribute || !attribute->Data || !attribute->Data->Key) {
                if (attribute) fnLobbyAttributeRelease(attribute);
                continue;
            }
            const std::string key = attribute->Data->Key;
            const auto type = attribute->Data->ValueType;
            if (type == EOS_ELobbyAttributeType::EOS_AT_STRING && attribute->Data->Value.AsUtf8) {
                const std::string value = attribute->Data->Value.AsUtf8;
                if (key == "SERVERNAMEBASE64" || key == "ServerNameBase64" || key == "ServerNameBase64_s") {
                    const std::string decoded = DecodeRoomName(value);
                    out.lobbyName = decoded.empty() ? value : decoded;
                } else if (key == "LOBBYCODE" || key == "LobbyCode" || key == "LobbyCode_s") {
                    out.lobbyCode = value;
                } else if (key == "BASESESSIONTYPE") {
                    out.baseSessionType = value;
                } else if (key == "EOSSESSIONID") {
                    out.eosSessionId = value;
                } else if (key == "BASESESSIONID") {
                    out.baseSessionId = value;
                } else if (key == "PLATFORM") {
                    out.platform = value;
                } else if (key == "OWNINGUSERNAME") {
                    out.ownerName = value;
                } else if (key == "OWNINGUSERID") {
                    std::string normalized = value;
                    if (!normalized.empty() && normalized.front() == '|') normalized.erase(normalized.begin());
                    metadataOwnerId = normalized;
                } else if (key == "ADDRESS" || key == "Address" || key == "CONNECTSTRING") {
                    if (!value.empty()) out.address = value;
                } else if (key == "SEMOD_GAME_SESSION_ID") {
                    semodGameSessionId = value;
                } else if (key == "SEMOD_GAME_OWNER_PUID") {
                    semodGameOwnerPuid = value;
                } else if (key == "SEMOD_GAME_ADDRESS") {
                    semodGameAddress = value;
                }
            } else if (type == EOS_ELobbyAttributeType::EOS_AT_INT64) {
                const std::int64_t value = attribute->Data->Value.AsInt64;
                if (key == "NUMPUBLICCONNECTIONS") out.maxPlayers = value;
                else if (key == "BUILDUNIQUEID") out.buildId = static_cast<std::int32_t>(value);
                else if (key == "PING" || key == "PINGMS") out.pingMs = static_cast<std::int32_t>(value);
            } else if (type == EOS_ELobbyAttributeType::EOS_AT_BOOLEAN) {
                const bool value = attribute->Data->Value.AsBool == EOS_TRUE;
                if (key == "CANCROSSPLAY") out.crossplay = value;
                else if (key == "PRIVATE") out.privateLobby = value;
                else if (key == "CAN_JOIN") out.joinAllowed = value;
                else if (key == "SEMOD_MAPPED_ALIAS") semodMappedAlias = value;
                else if (key == "EXTRA" || key == "BISDEDICATED") out.extra = value;
            }
            fnLobbyAttributeRelease(attribute);
        }
        // A SEMOD-created lobby is an alias for a different, already-running
        // game session. In that case OWNINGUSERID is intentionally the mapped
        // gameplay host, while LobbyOwnerUserId is only SEMOD's auxiliary PUID.
        // Prefer the mapped owner for P2P routing only when the advertised game
        // session ID proves this is an alias; ordinary third-party lobbies keep
        // the SDK-provided LobbyOwnerUserId as their authoritative owner.
        const bool mappedAlias = semodMappedAlias ||
            (!out.eosSessionId.empty() && out.eosSessionId != out.lobbyId) ||
            (!out.baseSessionId.empty() && out.baseSessionId != out.lobbyId);
        if (semodMappedAlias) {
            // Explicit SEMOD alias metadata wins over the auxiliary lobby's
            // SDK owner. This is what makes N distinct directory lobbies all
            // resolve to one real host GameNetDriver endpoint.
            if (!semodGameSessionId.empty()) {
                out.eosSessionId = semodGameSessionId;
                out.baseSessionId = semodGameSessionId;
            }
            if (!semodGameOwnerPuid.empty()) out.ownerId = semodGameOwnerPuid;
            if (!semodGameAddress.empty()) out.address = semodGameAddress;
        } else if (!metadataOwnerId.empty() && (out.ownerId.empty() || mappedAlias)) {
            out.ownerId = metadataOwnerId;
        }
        if (out.address.empty()) out.address = out.ownerId;
        if (out.lobbyName.empty()) out.lobbyName = out.ownerName;
        if (out.lobbyName.empty()) out.lobbyName = out.lobbyId;
        fnDetailsInfoRelease(info);
        return !out.lobbyId.empty();
    }

    static void EOS_CALL OnIncomingConnectionRequest(
        const EOS_P2P_OnIncomingConnectionRequestInfo* data) {
        if (!data || !data->ClientData || !data->RemoteUserId || !data->SocketId) return;
        auto* self = static_cast<Impl*>(data->ClientData);
        if (!self->localUserId || !self->p2p) return;
        if (std::strncmp(data->SocketId->SocketName, self->socketId.SocketName,
            sizeof(self->socketId.SocketName)) != 0) {
            return;
        }
        EOS_P2P_AcceptConnectionOptions options{};
        options.ApiVersion = EOS_P2P_ACCEPTCONNECTION_API_LATEST;
        options.LocalUserId = self->localUserId;
        options.RemoteUserId = data->RemoteUserId;
        options.SocketId = &self->socketId;
        const EOS_EResult result = self->fnAcceptConnection(self->p2p, &options);
        if (result != EOS_EResult::EOS_Success) {
            LogWarning("EOS P2P accept failed: %s", self->ResultName(result).c_str());
        }
    }

    HostRoute* EnsureHostRoute(EOS_ProductUserId remote) {
        const std::string id = PuidToString(remote);
        if (id.empty()) return nullptr;
        auto it = hostRoutes.find(id);
        if (it != hostRoutes.end()) return &it->second;
        const std::size_t maxRoutes = static_cast<std::size_t>(EOS_LOBBY_MAX_LOBBIES) *
            static_cast<std::size_t>(EOS_LOBBY_MAX_LOBBY_MEMBERS);
        if (hostRoutes.size() >= maxRoutes) return nullptr;
        SOCKET socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socket == INVALID_SOCKET) return nullptr;
        sockaddr_in bindAddress{};
        bindAddress.sin_family = AF_INET;
        bindAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bindAddress.sin_port = 0;
        if (bind(socket, reinterpret_cast<const sockaddr*>(&bindAddress), sizeof(bindAddress)) == SOCKET_ERROR ||
            !SetNonBlocking(socket)) {
            closesocket(socket);
            return nullptr;
        }
        HostRoute route;
        route.puid = id;
        route.remote = remote;
        route.socket = socket;
        auto [inserted, ok] = hostRoutes.emplace(id, std::move(route));
        return ok ? &inserted->second : nullptr;
    }

    EOS_EResult SendP2P(EOS_ProductUserId remote, const void* data, std::uint32_t size) {
        if (!remote || !data || size == 0 || !p2p || !localUserId || !fnSendPacket)
            return EOS_EResult::EOS_InvalidParameters;
        EOS_P2P_SendPacketOptions options{};
        options.ApiVersion = EOS_P2P_SENDPACKET_API_LATEST;
        options.LocalUserId = localUserId;
        options.RemoteUserId = remote;
        options.SocketId = &socketId;
        options.Channel = kDefaultChannel;
        options.DataLengthBytes = size;
        options.Data = data;
        options.bAllowDelayedDelivery = EOS_TRUE;
        options.Reliability = EOS_EPacketReliability::EOS_PR_UnreliableUnordered;
        options.bDisableAutoAcceptConnection = EOS_FALSE;
        return fnSendPacket(p2p, &options);
    }

    void PumpP2P() {
        if (!p2p || !localUserId) return;
        ReceiveEosPackets();
        ForwardHostReplies();
    }

    void ReceiveEosPackets() {
        std::array<std::uint8_t, kMaxForwardPacket> buffer{};
        const std::uint8_t channelFilter = kDefaultChannel;
        for (std::size_t processed = 0; processed < kMaxEosPacketsPerTick; ++processed) {
            EOS_P2P_GetNextReceivedPacketSizeOptions sizeOptions{};
            sizeOptions.ApiVersion = EOS_P2P_GETNEXTRECEIVEDPACKETSIZE_API_LATEST;
            sizeOptions.LocalUserId = localUserId;
            sizeOptions.RequestedChannel = &channelFilter;
            std::uint32_t packetSize = 0;
            const EOS_EResult sizeResult = fnGetNextPacketSize(p2p, &sizeOptions, &packetSize);
            if (sizeResult == EOS_EResult::EOS_NotFound) break;
            if (sizeResult != EOS_EResult::EOS_Success || packetSize == 0 ||
                packetSize > buffer.size()) {
                break;
            }
            EOS_P2P_ReceivePacketOptions receive{};
            receive.ApiVersion = EOS_P2P_RECEIVEPACKET_API_LATEST;
            receive.LocalUserId = localUserId;
            receive.MaxDataSizeBytes = packetSize;
            receive.RequestedChannel = &channelFilter;
            EOS_ProductUserId peer = nullptr;
            EOS_P2P_SocketId receivedSocket{};
            receivedSocket.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
            std::uint8_t channel = 0;
            std::uint32_t bytes = 0;
            if (fnReceivePacket(p2p, &receive, &peer, &receivedSocket, &channel,
                    buffer.data(), &bytes) != EOS_EResult::EOS_Success ||
                !peer || bytes == 0) {
                continue;
            }
            if (std::strncmp(receivedSocket.SocketName, socketId.SocketName,
                sizeof(socketId.SocketName)) != 0) {
                continue;
            }
            if (managed.empty()) continue;
            HostRoute* route = EnsureHostRoute(peer);
            if (!route) continue;
            (void)sendto(route->socket, reinterpret_cast<const char*>(buffer.data()),
                static_cast<int>(bytes), 0,
                reinterpret_cast<const sockaddr*>(&localGameTarget),
                sizeof(localGameTarget));
        }
    }

    void ForwardHostReplies() {
        if (hostRoutes.empty()) return;
        std::array<std::uint8_t, kMaxForwardPacket> buffer{};
        std::size_t total = 0;
        for (auto& pair : hostRoutes) {
            HostRoute& route = pair.second;
            if (route.socket == INVALID_SOCKET) continue;
            std::size_t perRoute = 0;
            while (total < kMaxLocalPacketsPerTick && perRoute < kMaxPacketsPerRoutePerTick) {
                sockaddr_in source{};
                int sourceLength = sizeof(source);
                const int received = recvfrom(route.socket,
                    reinterpret_cast<char*>(buffer.data()),
                    static_cast<int>(buffer.size()), 0,
                    reinterpret_cast<sockaddr*>(&source), &sourceLength);
                if (received == SOCKET_ERROR) {
                    if (IsWouldBlock(WSAGetLastError()) || WSAGetLastError() == WSAECONNRESET) break;
                    break;
                }
                if (received <= 0) break;
                ++total;
                ++perRoute;
                route.lastLocalSource = source;
                route.haveLocalSource = true;
                if (received <= static_cast<int>(EOS_P2P_MAX_PACKET_SIZE)) {
                    (void)SendP2P(route.remote, buffer.data(), static_cast<std::uint32_t>(received));
                }
            }
        }
    }


    void Cleanup() {
        // Do not start new asynchronous lobby-destroy calls during DLL
        // teardown with null callbacks. Explicit user destroy commands are
        // handled while the owner thread is alive. Releasing this auxiliary
        // platform/Connect user removes its lobby membership; backend
        // lifecycle/host-migration policy handles remaining transient state.
        if (activeSearch && fnSearchRelease) {
            fnSearchRelease(activeSearch);
            activeSearch = nullptr;
        }
        ReleaseSearchHandles();
        for (auto& pair : hostRoutes) {
            if (pair.second.socket != INVALID_SOCKET) closesocket(pair.second.socket);
        }
        hostRoutes.clear();
        lastManagedLobbyRefreshMicros = 0;
        reservedLobbySlots.store(0, std::memory_order_release);
        searchRequestPending.store(false, std::memory_order_release);
        if (connectionRequestNotify != EOS_INVALID_NOTIFICATIONID && p2p &&
            fnRemoveConnectionRequest) {
            fnRemoveConnectionRequest(p2p, connectionRequestNotify);
        }
        connectionRequestNotify = EOS_INVALID_NOTIFICATIONID;
        if (platform && fnPlatformRelease) {
            fnPlatformRelease(platform);
            platform = nullptr;
        }
        connect = nullptr;
        lobby = nullptr;
        p2p = nullptr;
        localUserId = nullptr;
        // Critical injected-DLL rule: the game's EOS lifetime belongs to the
        // game. Only balance EOS_Shutdown if this auxiliary service was the
        // process that actually changed EOS from uninitialized -> initialized.
        if (ownsEosInitialization && fnShutdown) {
            fnShutdown();
        }
        ownsEosInitialization = false;
        // EOS no longer owns WinCred calls after Shutdown/PlatformRelease.
        // Restore private module imports before unloading it.
        deviceIdProfileHook.Uninstall();
        if (sdkLoadedByUs && sdkModule) FreeLibrary(sdkModule);
        sdkModule = nullptr;
        sdkLoadedByUs = false;
        if (winsockInitialized) WSACleanup();
        winsockInitialized = false;
    }

    void StopAndJoin() noexcept {
        std::thread workerToJoin;
        {
            std::unique_lock<std::mutex> lifecycleLock(lifecycleMutex);
            lifecycleCv.wait(lifecycleLock, [this] {
                return !lifecycleJoinInProgress;
            });
            lifecycleJoinInProgress = true;
            stop.store(true, std::memory_order_release);
            commandCv.notify_all();
            if (worker.joinable()) workerToJoin = std::move(worker);
        }

        // Never wait for the EOS owner thread while holding lifecycleMutex.
        // Initialization-failure cleanup also acquires lifecycleMutex to make
        // request admission atomic; joining under the lock would deadlock DLL
        // shutdown exactly when EOS initialization failed concurrently.
        if (workerToJoin.joinable()) workerToJoin.join();

        {
            std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex);
            started.store(false, std::memory_order_release);
            lifecycleJoinInProgress = false;
        }
        lifecycleCv.notify_all();
    }
};

Service::Service() noexcept : impl_(new (std::nothrow) Impl{}) {}
Service::~Service() noexcept {
    if (impl_) {
        impl_->StopAndJoin();
        delete impl_;
        impl_ = nullptr;
    }
}

Service& Service::Instance() noexcept {
    static Service service;
    return service;
}

bool Service::EnsureStarted() noexcept {
    if (!impl_) return false;

    std::thread staleWorker;
    {
        std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
        if (impl_->lifecycleJoinInProgress) return false;
        if (impl_->started.load(std::memory_order_acquire)) return true;

        // A failed lazy start leaves a finished but joinable std::thread. Move
        // ownership out under the lifecycle lock, then join without the lock so
        // the worker can finish its own initialization-failure cleanup.
        if (impl_->worker.joinable()) {
            impl_->lifecycleJoinInProgress = true;
            staleWorker = std::move(impl_->worker);
        }
    }

    if (staleWorker.joinable()) {
        staleWorker.join();
        {
            std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
            impl_->lifecycleJoinInProgress = false;
        }
        impl_->lifecycleCv.notify_all();
    }

    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->lifecycleJoinInProgress) return false;
    if (impl_->started.load(std::memory_order_acquire)) return true;
    impl_->stop.store(false, std::memory_order_release);
    impl_->initializationFailed.store(false, std::memory_order_release);
    impl_->started.store(true, std::memory_order_release);
    try {
        impl_->worker = std::thread([impl = impl_] { impl->WorkerMain(); });
    } catch (...) {
        impl_->started.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void Service::Shutdown() noexcept {
    if (!impl_) return;
    impl_->StopAndJoin();
}

bool Service::Search(const LobbySearchOptions& requested) noexcept {
    if (!EnsureStarted()) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    bool expected = false;
    if (!impl_->searchRequestPending.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_acquire)) {
        return false;
    }

    LobbySearchOptions options = requested;
    options.maxResults = std::clamp<std::uint32_t>(
        options.maxResults, 1, EOS_LOBBY_MAX_SEARCH_RESULTS);
    options.lobbyName = TrimAscii(options.lobbyName);
    options.minMaxPlayers = std::clamp<std::int64_t>(
        options.minMaxPlayers, 0, 2100000000LL);
    options.maxMaxPlayers = std::clamp<std::int64_t>(
        options.maxMaxPlayers, 0, 2100000000LL);
    if (options.minMaxPlayers > 0 && options.maxMaxPlayers > 0 &&
        options.minMaxPlayers > options.maxMaxPlayers) {
        std::swap(options.minMaxPlayers, options.maxMaxPlayers);
    }

    {
        std::lock_guard<std::mutex> lock(impl_->snapshotMutex);
        impl_->snapshot.searching = true;
        impl_->snapshot.searchMaxResults = options.maxResults;
        impl_->snapshot.searchLobbyName = options.lobbyName;
        impl_->snapshot.searchMinMaxPlayers = options.minMaxPlayers;
        impl_->snapshot.searchMaxMaxPlayers = options.maxMaxPlayers;
        ++impl_->snapshot.revision;
    }
    Impl::Command command;
    command.kind = Impl::CommandKind::Search;
    command.maxResults = options.maxResults;
    command.searchLobbyName = options.lobbyName;
    command.searchMinMaxPlayers = options.minMaxPlayers;
    command.searchMaxMaxPlayers = options.maxMaxPlayers;
    impl_->Queue(std::move(command));
    return true;
}

bool Service::Search(std::uint32_t maxResults) noexcept {
    LobbySearchOptions options;
    options.maxResults = maxResults;
    return Search(options);
}

void Service::SetGameLobbyMapping(const GameLobbyMapping& mapping) noexcept {
    if (!impl_) return;
    GameLobbyMapping normalized = mapping;
    normalized.sessionId = TrimAscii(normalized.sessionId);
    normalized.ownerProductUserId = TrimAscii(normalized.ownerProductUserId);
    normalized.ownerName = TrimAscii(normalized.ownerName);
    normalized.address = TrimAscii(normalized.address);
    normalized.platform = TrimAscii(normalized.platform);
    normalized.baseSessionType = TrimAscii(normalized.baseSessionType);
    normalized.sessionTemplateName = TrimAscii(normalized.sessionTemplateName);
    if (normalized.address.empty() && !normalized.ownerProductUserId.empty()) {
        normalized.address = "EOS:" + normalized.ownerProductUserId + ":GameNetDriver:26";
    }

    auto same = [](const GameLobbyMapping& a, const GameLobbyMapping& b) noexcept {
        return a.sessionId == b.sessionId &&
            a.ownerProductUserId == b.ownerProductUserId &&
            a.ownerName == b.ownerName &&
            a.address == b.address &&
            a.platform == b.platform &&
            a.baseSessionType == b.baseSessionType &&
            a.sessionTemplateName == b.sessionTemplateName &&
            a.buildId == b.buildId;
    };

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(impl_->gameMappingMutex);
        changed = !same(impl_->gameLobbyMapping, normalized);
        impl_->gameLobbyMapping = normalized;
    }

    if (changed && !normalized.sessionId.empty() &&
        !normalized.ownerProductUserId.empty() &&
        impl_->started.load(std::memory_order_acquire) &&
        !impl_->initializationFailed.load(std::memory_order_acquire)) {
        impl_->QueueLatestRemap(normalized);
    }
}

bool Service::CreateLobbies(const std::string& lobbyName,
                            std::int64_t displayMaxPlayers,
                            std::uint32_t count) noexcept {
    if (!EnsureStarted()) return false;
    const std::string name = TrimAscii(lobbyName);
    if (name.empty() || count == 0 || count > EOS_LOBBY_MAX_LOBBIES) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    std::uint32_t reserved = impl_->reservedLobbySlots.load(std::memory_order_acquire);
    for (;;) {
        if (reserved > EOS_LOBBY_MAX_LOBBIES ||
            count > EOS_LOBBY_MAX_LOBBIES - reserved) {
            return false;
        }
        if (impl_->reservedLobbySlots.compare_exchange_weak(
                reserved, reserved + count,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            reserved += count;
            break;
        }
    }
    // Reflect admission-time reservations immediately in the thread-safe
    // public snapshot. This prevents the Fluent UI from briefly offering more
    // creation slots while EOS authentication/callbacks are still pending.
    {
        std::lock_guard<std::mutex> snapshotLock(impl_->snapshotMutex);
        impl_->snapshot.reservedLobbySlots = reserved;
        ++impl_->snapshot.revision;
    }
    Impl::Command command;
    command.kind = Impl::CommandKind::Create;
    command.name = name;
    command.displayMax = ClampDisplayMax(displayMaxPlayers);
    command.count = count;
    {
        std::lock_guard<std::mutex> mappingLock(impl_->gameMappingMutex);
        command.gameMapping = impl_->gameLobbyMapping;
    }
    if (command.gameMapping.sessionId.empty() ||
        command.gameMapping.ownerProductUserId.empty()) {
        impl_->ReleaseReservedLobbySlots(count);
        {
            std::lock_guard<std::mutex> snapshotLock(impl_->snapshotMutex);
            impl_->snapshot.reservedLobbySlots =
                impl_->reservedLobbySlots.load(std::memory_order_acquire);
            ++impl_->snapshot.revision;
        }
        return false;
    }
    impl_->Queue(std::move(command));
    return true;
}

bool Service::UpdateLobby(const std::string& lobbyId,
                          const std::optional<std::string>& lobbyName,
                          const std::optional<std::int64_t>& displayMaxPlayers) noexcept {
    if (!EnsureStarted() || lobbyId.empty()) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    Impl::Command command;
    command.kind = Impl::CommandKind::UpdateOne;
    command.lobbyId = lobbyId;
    command.optionalName = lobbyName;
    if (displayMaxPlayers) command.optionalMax = ClampDisplayMax(*displayMaxPlayers);
    impl_->Queue(std::move(command));
    return true;
}

bool Service::UpdateAll(const std::optional<std::string>& lobbyName,
                        const std::optional<std::int64_t>& displayMaxPlayers) noexcept {
    if (!EnsureStarted()) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    Impl::Command command;
    command.kind = Impl::CommandKind::UpdateAll;
    command.optionalName = lobbyName;
    if (displayMaxPlayers) command.optionalMax = ClampDisplayMax(*displayMaxPlayers);
    impl_->Queue(std::move(command));
    return true;
}

bool Service::DestroyLobby(const std::string& lobbyId) noexcept {
    if (!EnsureStarted() || lobbyId.empty()) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    Impl::Command command;
    command.kind = Impl::CommandKind::DestroyOne;
    command.lobbyId = lobbyId;
    impl_->Queue(std::move(command));
    return true;
}

bool Service::DestroyAll() noexcept {
    if (!EnsureStarted()) return false;
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    if (impl_->initializationFailed.load(std::memory_order_acquire)) return false;
    Impl::Command command;
    command.kind = Impl::CommandKind::DestroyAll;
    impl_->Queue(std::move(command));
    return true;
}

Snapshot Service::GetSnapshot() const {
    if (!impl_) return {};
    std::lock_guard<std::mutex> lock(impl_->snapshotMutex);
    return impl_->snapshot;
}


} // namespace semod::eos_lobby
