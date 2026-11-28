#include "NativeRuntime.h"
#include "NativeCallStatus.h"

#include "Console.h"
#include "CrashGuard.h"
#include "CrashDetector.h"
#include "DriveVehicleSystem.h"
#include "DebugFunctionRegistry.h"
#include "FunctionHook.h"
#include "GeneratedActorCardCatalog.h"
#include "GeneratedGodModeCatalog.h"
#include "GeneratedNativeManifest.h"
#include "GeneratedResourceCatalog.h"
#include "RuntimeResourceCatalog.h"
#include "VestLightGuard.h"
#include "IncrementalActorScan.h"
#include "NativeInvoker.h"
#include "Protocol.h"
#include "WorldResolver.h"
#include "SteamLobbyService.h"
#include "EosLobbyService.h"
#include "EntityClassCache.h"
#include "EntityActorIndex.h"
#include "AdmissionHook.h"
#include "AdmissionPolicy.h"
#include "ProNativeEnvelope.h"
#include "VoiceMusicService.h"
#include "ShippingViewModeForce.h"
#include "MapChangeTransformHook.h"
#include "MinHook.h"
#include "WeakObjectReference.h"
#include "steam_api.h"

#include "AdvancedSessions_classes.hpp"
#include "AdvancedSteamSessions_classes.hpp"
#include "AIModule_classes.hpp"
#include "AssetRegistry_classes.hpp"
#include "AssetRegistry_structs.hpp"
#include "Backrooms_classes.hpp"
#include "Bacteria_BP_classes.hpp"
#include "BPCharacter_Demo_classes.hpp"
#include "BPCharacter_Demo_parameters.hpp"
#include "BP_BasePlayerController_classes.hpp"
#include "BP_Dismembered_classes.hpp"
#include "BP_DroppedItem_classes.hpp"
#include "BP_Ragdoll_classes.hpp"
#include "BP_RowBoat_classes.hpp"
#include "BP_Spectator_classes.hpp"
#include "BP_Item_classes.hpp"
#include "BP_Item_Toy_classes.hpp"
#include "BP_GarageDoor_classes.hpp"
#include "BP_Elevator_classes.hpp"
#include "BP_SkinStealer_classes.hpp"
#include "BP_MyGameInstance_classes.hpp"
#include "BP_FindSessionFlow_classes.hpp"
#include "BP_FindSessionFlow_parameters.hpp"
#include "BP_FlareProjectile_classes.hpp"
#include "BP_FlareGun_classes.hpp"
#include "BP_FireworkProjectile_classes.hpp"
#include "CoreUObject_classes.hpp"
#include "CoreUObject_structs.hpp"
#include "Engine_classes.hpp"
#include "Engine_structs.hpp"
#include "InputCore_structs.hpp"
#include "MP_GameMode_classes.hpp"
#include "MP_PlayerController_classes.hpp"
#include "MP_PS_classes.hpp"
#include "HE_Subtitle_structs.hpp"
#include "HE_SubtitleSeq_structs.hpp"
#include "UMG_classes.hpp"
#include "S_ChatMessage_structs.hpp"
#include "ChatComponent_classes.hpp"
#include "ChatComponent_parameters.hpp"
#include "WB_Chat_classes.hpp"
#include "WB_ChatMessage_classes.hpp"
#include "W_ServerButton_classes.hpp"
#include "W_MainMenu_classes.hpp"
#include "OnlineSubsystemUtils_classes.hpp"
#include "Lobby_GS_classes.hpp"

#include <Windows.h>
#include <Shellapi.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <map>
#include <new>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Winmm.lib")
extern "C" IMAGE_DOS_HEADER __ImageBase;


namespace semod {

bool ApplyPerformanceOptimization(SDK::UWorld* world);
bool ApplyMaximumGraphics(SDK::UWorld* world);
void ExecuteMultiplayerRoomCreateHelper(SDK::UWorld* world);
void EnsureAddPlayerWActor(SDK::UWorld* world);
int ApplySkipBunkerVote(SDK::UWorld* world);

namespace {

// Forward declarations for helpers used by command handlers before their
// lifecycle implementation later in this translation unit. Keep these at
// namespace scope so MSVC never depends on local declaration ordering.
void ArmPersistentWorldReapply(double delaySeconds = 0.0);

constexpr float kCentimetersPerMeter = 100.0f;
constexpr std::size_t kMaximumTrackedActors = 100000;
constexpr double kPersistentTickInterval = 0.01;
// Heavy persistence/player/world reconciliation does not need to run at the
// camera/controller cadence. 100 ms keeps idle state responsive while
// avoiding complete player/world maintenance scans in render-sensitive frames
// when no authored high-frequency feature is active.
constexpr double kIdleMaintenanceTickInterval = 0.10;

// C++20 gives u8 string literals the type const char8_t*.  The generated
// reflection helpers consume ordinary UTF-8 const char*, so keep the authored
// Blueprint property name as explicit bytes instead of using u8"...".
constexpr char kAllowEntityPropertyName[] =
    "\xE5\x85\x81\xE8\xAE\xB8\xE5\xAE\x9E\xE4\xBD\x93";

thread_local int gTrustedInternalRpcDepth = 0;

struct TrustedInternalRpcScope final {
    TrustedInternalRpcScope() noexcept { ++gTrustedInternalRpcDepth; }
    ~TrustedInternalRpcScope() { --gTrustedInternalRpcDepth; }
    TrustedInternalRpcScope(const TrustedInternalRpcScope&) = delete;
    TrustedInternalRpcScope& operator=(const TrustedInternalRpcScope&) = delete;
};


double MonotonicSeconds() noexcept {
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

const double gNativeRuntimeStartedAt = MonotonicSeconds();

std::size_t Utf8CharacterCount(const std::string& text) noexcept {
    std::size_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

std::string Utf8Left(const std::string& text, std::size_t characterCount) {
    if (characterCount == 0 || text.empty()) return {};
    std::size_t seen = 0;
    std::size_t byteEnd = 0;
    while (byteEnd < text.size()) {
        const unsigned char ch = static_cast<unsigned char>(text[byteEnd]);
        if ((ch & 0xC0u) != 0x80u) {
            if (seen == characterCount) break;
            ++seen;
        }
        ++byteEnd;
    }
    return text.substr(0, byteEnd);
}

const std::array<const char*, 51> kMapNames = {
    "Lobby", "Level0", "TopFloor", "MiddleFloor", "GarageLevel2",
    "BottomFloor", "Level922", "TheHub", "Pipes", "ElectricalStation",
    "Office", "Hotel", "Floor3", "BoilerRoom", "LevelFun", "Poolrooms",
    "LevelRun", "TheEnd", "level94", "AnimatedKingdom", "LightsOut",
    "Level974", "OceanMap", "OceanMap_Old", "CaveLevel", "Level05",
    "Level9", "AbandonedBase", "Level10", "level3999", "Level07",
    "Snackrooms", "LevelDash", "Level188_Expanded", "LevelCheat",
    "Poolrooms_Expanded", "WaterPark_Level01_P", "WaterPark_Level02_P",
    "WaterPark_Level03_P", "LevelFun_Expanded", "Zone1_Modified",
    "Zone2_Modified", "Zone3_Baked", "Zone4", "Level52", "TunnelLevel",
    "Bunker", "GraffitiLevel", "Grassrooms_Expanded", "ERROR_BAD_LEVEL",
    "LP_LevelPlasticMariana"};

struct ActorRecord final {
    SDK::AActor* actor = nullptr;
    std::string classPath;
    std::string displayName;
};

// Absolute map-transform snapshots.  UE4.27 has no ULevel scene transform;
// the engine itself implements level transforms by touching top-level scene
// roots.  Keep the authored/root state once, then always derive the requested
// transform from that snapshot instead of accumulating edits on the previous
// result.  Only NetStartup + bNetLoadOnClient actors are included: those are
// the map-authored objects that also exist by stable name on an unmodified
// vanilla client.  Runtime-spawned players/entities/projectiles are excluded.
struct MapRootTransformSnapshot final {
    SDK::AActor* actor = nullptr;
    SDK::USceneComponent* component = nullptr;
    SDK::FTransform originalRelative{};
    SDK::FTransform baseWorldTransform{};
    SDK::EComponentMobility originalMobility = SDK::EComponentMobility::Movable;
    bool originalActorReplicates = false;
    bool originalComponentReplicates = false;
    bool originalReplicateMovement = false;
    SDK::ENetDormancy originalDormancy = SDK::ENetDormancy::DORM_Awake;
    bool vanillaReplicationPrepared = false;
    // Parent-Most roots receive the primary Editor-style group operation.
    // Nested map actors are retained only for non-uniform XYZ scale correction:
    // their immutable WORLD target is applied after the parent so scale remains
    // global even when attachment/local axes would otherwise swallow an axis.
    bool parentMost = true;
    int hierarchyDepth = 0;
};

struct MapModelTransformSnapshot final {
    SDK::UModelComponent* component = nullptr;
    SDK::FTransform originalWorld{};
};

struct MapLevelTransformSnapshot final {
    SDK::ULevel* level = nullptr;
    SDK::FTransform baseMapTransform{};
    std::vector<MapRootTransformSnapshot> roots;
    std::vector<MapModelTransformSnapshot> models;
    int skippedRuntimeActors = 0;
    std::size_t vanillaReplicationCursor = 0;
};

// MapResizer-compatible whole-map transform.  This intentionally mirrors the
// supplied MapResizer module's runtime model: a replicated Blockout_Sphere is
// spawned as an anchor, eligible top-level actors are attached KeepWorld, and
// scale/rotation are applied to the anchor instead of rewriting every actor's
// absolute transform on each Apply.  The existing SEMOD UI translation fields
// are retained as an optional anchor offset for backwards compatibility.
struct MapResizerActorState final {
    SDK::AActor* actor = nullptr;
    SDK::EComponentMobility originalMobility = SDK::EComponentMobility::Static;
    bool originalAbsoluteLocation = false;
    bool originalAbsoluteRotation = false;
    bool originalAbsoluteScale = false;
    bool originalReplicates = false;
    bool originalReplicateMovement = false;
    bool originalRootReplicates = false;
    bool originalAlwaysRelevant = false;
    bool originalTickEnabled = false;
    SDK::ENetDormancy originalNetDormancy = SDK::ENetDormancy::DORM_Never;
    float originalNetCullDistanceSquared = 0.0f;
    float originalNetUpdateFrequency = 0.0f;
    float originalMinNetUpdateFrequency = 0.0f;
    int attachmentDepth = 0;
};

struct MapResizerRuntimeState final {
    SDK::UWorld* world = nullptr;
    SDK::ULevel* persistentLevel = nullptr;
    SDK::AActor* anchorActor = nullptr;
    SDK::FVector worldCenter{};
    SDK::FVector translation{};
    SDK::FRotator rotation{};
    SDK::FVector scale{1.0f, 1.0f, 1.0f};
    std::string pivotMode = "map_center";
    SDK::FVector customPivot{};
    std::vector<MapResizerActorState> levelActors;
    std::unordered_set<SDK::AActor*> capturedActors;
    bool levelCaptured = false;
    bool transformed = false;
    bool attachmentSyncPending = false;
    double attachmentSyncStartedAt = 0.0;
    double lastCaptureAt = 0.0;
    double lastAnimationAt = 0.0;
    std::string status = "idle";
    std::string lastError;
};

enum class FakePersistentMapPhase : std::uint8_t {
    Idle,
    Preparing,
    WaitingReady,
    Committing,
    Active,
    Failed,
};

struct FakePersistentMapTransformState final {
    FakePersistentMapPhase phase = FakePersistentMapPhase::Idle;
    SDK::UWorld* world = nullptr;
    SDK::ULevel* sourcePersistent = nullptr;
    SDK::ULevelStreamingPersistent* fakeStreaming = nullptr;
    SDK::ULevel* fakeLoadedLevel = nullptr;
    std::string targetPackage;
    SDK::FName targetPackageName{};
    SDK::FTransform desiredTransform{};
    SDK::FTransform appliedTransform{};
    std::uint64_t requestedRevision = 0;
    std::uint64_t activeRevision = 0;
    double phaseStartedAt = 0.0;
    double lastCommitAttemptAt = 0.0;
    int prepareControllerCount = 0;
    int commitControllerCount = 0;
    bool addToWorldHookInstalled = false;
    bool addToWorldIntercepted = false;
    bool preVisibilityInjectionObserved = false;
    bool vanillaMapChangeRpcSent = false;
    std::string error;
};

struct AMSEPropertySnapshot final {
    // Owner class is persisted for diagnostics and future migration.  Property
    // lookup still uses Unreal reflection by name so inherited Blueprint/native
    // variables remain restorable even when the generated class layout moves.
    std::string ownerClass;
    std::string name;
    std::string type;
    std::string value;
};

struct AMSEComponentSnapshot final {
    std::string name;
    std::string classPath;
    bool sceneComponent = false;
    SDK::FTransform relativeTransform{};
    std::string attachParentComponentName;
    std::string attachSocketName;

    // Base/component state lives below the Blueprint class in ActorComponent /
    // SceneComponent / PrimitiveComponent, so it is stored explicitly instead
    // of relying on reflected Blueprint variables alone.
    bool stateCaptured = false;
    bool active = true;
    bool autoActivate = true;
    bool tickEnabled = true;
    bool replicates = false;
    float tickInterval = 0.0f;
    std::vector<std::string> tags;

    bool absoluteLocation = false;
    bool absoluteRotation = false;
    bool absoluteScale = false;
    bool visible = true;
    bool hiddenInGame = false;
    int mobility = 0;

    bool primitiveComponent = false;
    bool simulatingPhysics = false;
    SDK::FVector physicsLinearVelocity{};
    SDK::FVector physicsAngularVelocity{};

    std::vector<AMSEPropertySnapshot> properties;
};

// Additive V4 J records: no existing A/S/R/T/P/C/G/Q layout changes.
struct AMSEReflectedPropertySnapshot final {
    std::string componentName, ownerFullName, name, type;
    int arrayIndex = 0;
    std::string value, schema, original;
};

struct AMSEActorMetadata final {
    // V2/legacy files do not contain metadata.  Never apply constructor
    // defaults to them: `captured` becomes true only after a real reflection
    // snapshot is captured or a V3 S-row is parsed.
    bool captured = false;
    bool replicates = true;
    bool replicateMovement = false;
    bool hidden = false;
    bool collisionEnabled = true;
    bool tickEnabled = true;
    bool canBeDamaged = true;
    float tickInterval = 0.0f;
    float initialLifeSpan = 0.0f;
    float customTimeDilation = 1.0f;
    float netCullDistanceSquared = 0.0f;
    float netUpdateFrequency = 0.0f;
    float minNetUpdateFrequency = 0.0f;
    float netPriority = 0.0f;
    int inputPriority = 0;
    int netDormancy = 0;
    int spawnCollisionHandling = 0;
    std::string ownerPath;
    std::string instigatorPath;
    std::string attachParentPath;
    std::string attachSocketName;
    std::vector<std::string> tags;
    std::vector<AMSEPropertySnapshot> properties;
    std::vector<AMSEComponentSnapshot> components;
    std::vector<AMSEReflectedPropertySnapshot> reflectedProperties;
};

struct AMSERecord final {
    // V4 stores the complete transform plus a reflection snapshot of Actor and
    // component state.  The two legacy bools remain only to keep old aggregate
    // initializers/source compatibility while migration code is being loaded.
    SDK::AActor* actor = nullptr;
    std::string classPath;
    std::string name;
    SDK::FTransform transform{};
    bool destroyRecord = false;
    bool moveRecord = false;
    AMSEActorMetadata metadata{};
    std::string sourcePath;
    std::string persistentId;
    std::string instanceKey;
    std::vector<std::string> referenceAliases;
    std::string templatePath;
};

struct AMSEMoveRecord final {
    std::string actorPath;
    SDK::FTransform transform{};
};

struct AutoLoadRecord final {
    std::string saveName;
    std::string mapName;
};

struct TrackPoint final {
    // WBP_PlayerTracks stores an array of full FTransform values, not only
    // location/rotation.  Preserve Scale3D so replay and SaveGame parity do
    // not silently normalize scaled players to 1/1/1.
    SDK::FVector location{};
    SDK::FRotator rotation{};
    SDK::FVector scale{1.0f, 1.0f, 1.0f};

    SDK::FTransform ToTransform() const {
        return SDK::UKismetMathLibrary::MakeTransform(location, rotation, scale);
    }
};

struct PlayerNameBackup final {
    SDK::APlayerController* controller = nullptr;
    std::string name;
};

struct FireworkDestroyBatch final {
    double destroyAt = 0.0;
    std::vector<SDK::AActor*> actors;
};

struct SteamServerBrowserState final {
    std::uint64_t revision = 0;
    bool searching = false;
    bool joining = false;
    double searchStartedAt = 0.0;
    double joinStartedAt = 0.0;
    std::string error;
    int searchMaxResults = 999;
    std::string searchLobbyName;
    int searchMinMaxPlayers = 0;
    int searchMaxMaxPlayers = 0;
    std::vector<steam_lobby::LobbyInfo> servers;
    std::string pendingTravelAddress;
    std::uint64_t pendingTravelLobbyId = 0;
};


struct EosGameJoinState final {
    // Direct EOS discovery is owned by EosLobbyService's isolated auxiliary
    // Platform, but gameplay joining MUST be owned by Escape The Backrooms'
    // already-initialized OnlineSubsystemEOS.  Never persist the opaque
    // FBlueprintSessionResult: it contains engine-owned online-session state
    // whose real C++ layout is intentionally hidden by the generated SDK.
    std::uint64_t revision = 0;
    bool searchingLiveSession = false;
    bool joining = false;
    double requestStartedAt = 0.0;
    double joinDispatchedAt = 0.0;
    double lastMaintenanceAt = 0.0;
    SDK::UWorld* startWorld = nullptr;
    SDK::UBP_FindSessionFlow_C* searchFlow = nullptr;
    std::string error;
    std::string resultKey;
    std::string lobbyId;
    std::string eosSessionId;
    std::string baseSessionId;
    std::string lobbyCode;
    std::string lobbyName;
    std::string ownerId;
    std::string ownerName;
    std::string address;
    std::int32_t buildId = 0;
};



struct RuntimeState final {
    // WBP_PlayerPlay.Button_5 is authored as “移动复制(开)”.  Seed that
    // authored default in the DLL itself so a fresh install is genuinely On
    // before the UI connects.  A persisted explicit Off value still overrides
    // this initializer when native_runtime_state.tsv is loaded.
    std::unordered_map<std::string, bool> toggles{
        {"legacy.WBP_PlayerPlay.Button_5", true},
    };
    // Selected-player switches are persisted against a stable SteamID when
    // available (with an authored V3 index fallback). This prevents reconnect
    // or player-list reordering from applying a restored effect to somebody
    // else.
    std::unordered_map<std::string, std::string> persistentToggleTargets;
    std::unordered_map<std::string, float> persistentToggleFloatBackups;
    double lastPersistentTargetApplyAt = 0.0;
    std::unordered_map<int, SDK::FVector> savedLocations;
    std::unordered_map<int, SDK::FVector> spawnLocations;
    std::unordered_map<int, std::vector<TrackPoint>> tracks;
    // WBP_PlayerTracks owns one shared `movehistory` array.  The selected
    // player is only the source while recording; replay/save/load always use
    // this single array, exactly like the Blueprint.
    std::vector<TrackPoint> moveHistory;
    std::vector<std::string> messagePresets;
    // Public semantics: true means the WB_Chat widget is visible.  Do not
    // store the old Blueprint button's inverse hidden flag in the toggle map.
    bool chatVisible = true;
    int messagePresetSelectedIndex = -1;
    std::vector<std::string> blacklistSteamIds;
    bool blacklistLoaded = false;
    std::vector<std::string> sessionIds;
    std::vector<std::string> sessionLabels;

    // Server browser V2 keeps Steam and EOS discovery independent. Steam uses
    // the game's initialized Steam API. EOS discovery/advertising is owned by
    // EosLobbyService, while gameplay Join is deliberately handed back to the
    // game's initialized OnlineSubsystemEOS through BP_FindSessionFlow/FancyJoin.
    SteamServerBrowserState steamServerBrowser;
    EosGameJoinState eosGameJoin;
    // Host-side one-to-many alias maintenance. This runs on the UE game thread
    // at 1 Hz while SEMOD owns auxiliary EOS lobbies, so remapping does not
    // depend on the Python UI continuing to poll server.get_state.
    double lastEosAliasMappingSyncAt = 0.0;
    std::vector<std::string> violationMessages;
    std::vector<ActorRecord> spawnedEntities;
    std::vector<ActorRecord> spawnedObjects;
    std::vector<std::string> collectedClasses;
    std::vector<AMSERecord> amseRecords;
    std::vector<std::string> amseDeleteActors;
    std::vector<AMSEMoveRecord> amseMoveRecords;
    std::vector<AutoLoadRecord> autoLoads;
    std::vector<PlayerNameBackup> playerNameBackups;
    std::vector<std::string> costumeDisplayNames;
    // Exact GetAllInstancesOf<UCostume>() result.  Python selects a row index
    // and AssignCostumeRPC receives this exact UObject reference; AssetRegistry
    // paths are retained only as diagnostics/legacy compatibility values.
    std::vector<SDK::UCostume*> costumeObjects;
    std::vector<std::string> costumeObjectPaths;
    std::vector<std::string> behaviorTreeDisplayNames;
    std::vector<std::string> behaviorTreeObjectPaths;
    bool behaviorTreeCatalogLoaded = false;
    bool behaviorTreeRegistrySearchStarted = false;
    bool behaviorTreeAllAssetsFallbackAttempted = false;
    double lastCostumeCatalogRefreshAt = 0.0;
    double lastBehaviorTreeCatalogRefreshAt = 0.0;

    // WBP_PlayerLocalition.ComboBoxString_3 owns an independent cached
    // `characetrs` array populated by GetAllActorsOfClass(BPCharacter_Demo_C)
    // when the destination ComboBox opens.  It is deliberately separate from
    // runtime_players because the Blueprint preserves GameplayStatics actor
    // order and includes unpossessed/demo characters.
    std::vector<SDK::ABPCharacter_Demo_C*> locationCharacters;
    std::vector<std::string> locationCharacterNames;
    std::vector<FireworkDestroyBatch> fireworkDestroyBatches;

    // Native replacement for BP_SEMOD_SoundPlayer. The local file is opened
    // through WinMM/MCI; no Blueprint actor is spawned.
    std::string localAudioPath;
    bool localAudioPlaying = false;

    SDK::FVector entitySpawnLocation{0.0f, 0.0f, 0.0f};
    SDK::FVector entitySpawnScale{1.0f, 1.0f, 1.0f};
    int itemSpawnCount = 1;
    SDK::FVector objectSpawnLocation{0.0f, 0.0f, 0.0f};
    SDK::FVector objectSpawnScale{1.0f, 1.0f, 1.0f};
    SDK::FRotator objectSpawnRotation{0.0f, 0.0f, 0.0f};
    int batchRows = 1;
    int batchColumns = 1;
    float batchRowSpacing = 100.0f;
    float batchColumnSpacing = 100.0f;
    float sanityDecrementAmount = 0.0f;
    float elevatorMovementSpeed = 100.0f;
    int maxPlayers = 16;
    int maxJoinPlayers = 16;
    // Admission policy is published to native PreLogin/Login hooks. No
    // periodic player enumeration or post-join room-cap kicks are required.
    int maxRoomPlayers = 16;
    bool maxRoomPlayersLocked = false;
    bool maxRoomPlayersAutoBlacklist = false;
    double nextAdmissionAutoBanSaveAt = 0.0;
    int difficultyIndex = 1;
    std::string viewMode = "lit";

    // Editor-style whole-map transform. The current World is scanned once for
    // map-authored NetStartup actors, Parent-Most roots are snapshotted, and
    // every Apply derives an absolute group transform from that immutable base.
    // This mirrors the UE4 editor selection semantics described in the supplied
    // research instead of trying to invent a PersistentLevel transform object.
    SDK::UWorld* mapTransformWorld = nullptr;
    SDK::ULevel* mapTransformPersistentLevel = nullptr;

    MapResizerRuntimeState mapResizerTransform{};
    // Keep the legacy fields only so older state-reset code stays ABI/source
    // compatible; the WBP_MAPTRANSFORM execution path no longer uses them.
    std::string selectedMapObjectId = "persistent";
    SDK::FTransform persistentMapTransform{};
    FakePersistentMapTransformState fakePersistentMapTransform{};
    bool persistentMapTransformInitialized = false;
    std::unordered_map<int, SDK::FTransform> directLevelTransforms;
    std::unordered_map<int, MapLevelTransformSnapshot> mapLevelTransformSnapshots;
    std::unordered_set<std::string> touchedMapTransformIds;
    double lastMapTransformReplicationMaintenanceAt = 0.0;
    // Legacy runtime-discovery state is retained for compatibility with older
    // state files and the previous/next command path.  Explicit view-mode
    // selection now uses the fixed UE4 viewport slot requested by the V5 UI.
    SDK::UGameViewportClient* viewModeViewport = nullptr;
    std::size_t viewportViewModeOffset = 0;
    int viewportViewModeCommandStep = 0;
    int entityEspColor = 0;
    int playerEspStencil = 1;
    int entityRevision = 0;
    int objectRevision = 0;
    int classRevision = 0;
    int amseRevision = 0;
    int autoLoadRevision = 0;

    bool recordingTrack = false;
    int recordingPlayer = -1;
    SDK::ABPCharacter_Demo_C* recordingPawn = nullptr;
    double lastTrackSample = 0.0;
    SDK::AActor* trackPreviewActor = nullptr;
    std::size_t trackPreviewIndex = 0;
    bool trackPreviewActive = false;
    std::uint32_t slowMaintenancePhase = 0;
    int trackPreviewSpawnRetries = 0;
    double trackPreviewNextSpawnRetryAt = 0.0;
    SDK::ASpectatorPawn* trackSpectator = nullptr;
    SDK::APawn* trackOriginalPawn = nullptr;
    SDK::APlayerController* trackViewerController = nullptr;
    std::size_t trackViewIndex = 0;
    bool trackViewActive = false;
    bool autoRespawn = false;
    bool autoUnstick = false;
    double lastAutoUnstickAt = 0.0;
    double lastAllStaminaAt = 0.0;
    float singleStaminaBackup = 45.0f;
    SDK::APawn* freeOcmBackPawn = nullptr;
    SDK::ASpectatorPawn* freeOcmPawn = nullptr;
    SDK::APlayerController* freeOcmController = nullptr;
    bool freeOcmHostMode = false;
    bool loopHint = false;
    double lastHintAt = 0.0;
    std::string loopHintText;
    std::string playerTravelTarget;
    std::string playerAudioFilter;
    float loopHintInterval = 3.0f;
    float loopHintDuration = 3.0f;
    float soundVolume = 100.0f;
    float soundPitch = 1.0f;
    bool timedMessage = false;
    double lastTimedMessageAt = 0.0;
    std::string timedMessageText;
    std::string otherCopyContent;
    std::string otherFilePath;
    std::string otherAudioPath;
    float timedMessageInterval = 3.0f;
    float timedMessageDuration = 3.0f;
    bool noFallDamage = false;
    bool skipBunkerAnimation = false;
    // One-shot guard for the optional SplashScreenMap -> MainMenuMap travel.
    // These fields deliberately live at RuntimeState/session scope rather than
    // in the world-bound reset block.  The dispatcher may rebind repeatedly
    // while UE is constructing/travelling between worlds; resetting a travel
    // guard there re-issued Servertravel on every rebind and created the
    // SplashScreenMap <-> MainMenuMap loop seen after DLL connection.
    bool startupTravelIssued = false;
    bool startupTravelSessionInitialized = false;
    bool startupTravelSessionCompleted = false;
    bool startupTravelMainMenuObserved = false;
    SDK::UWorld* startupTravelWorld = nullptr;
    std::string startupTravelLevel;
    double startupTravelNextAllowedAt = 0.0;
    double lastStartupTravelDiagnosticAt = 0.0;
    bool hotelUnlockState = false;
    bool amseAutoLoad = false;
    bool amseAutoLoadConfigLoaded = false;
    bool entityEsp = false;
    bool antiCheatHookEnabled = false;
    bool antiCrash = false;
    bool antiRoomCrash = false;
    int itemLimit = 500;
    int currentItemCount = 0;
    double lastAntiRoomCrashAt = 0.0;
    SDK::AGameSession* cachedGameSession = nullptr;
    bool gameSessionResolveComplete = false;
    SDK::ABP_Elevator_C* cachedMapElevator = nullptr;
    bool mapElevatorResolveComplete = false;
    SDK::UWorld* droppedItemScanWorld = nullptr;
    int droppedItemScanLevelIndex = 0;
    int droppedItemScanActorIndex = 0;
    int droppedItemScanCount = 0;
    bool droppedItemScanActive = false;
    std::vector<SDK::AActor*> droppedItemScanActors;
    std::vector<SDK::AActor*> pendingAntiRoomCrashDestroy;

    // Persistent native replacements for the old controller Blueprints.
    SDK::AActor* thirdPersonCamera = nullptr;
    SDK::AActor* thirdPersonBackViewTarget = nullptr;
    SDK::UWorld* thirdPersonWorld = nullptr;
    SDK::APawn* thirdPersonPawn = nullptr;
    SDK::APawn* thirdPersonAttachedPawn = nullptr;
    SDK::APlayerController* thirdPersonController = nullptr;
    double lastThirdPersonResolveAt = 0.0;
    int thirdPersonPlayer = -1;
    // 3RDCAMERA.CameraComponent relative transform from the original asset.
    float thirdPersonDistance = 200.0f;
    float thirdPersonHeight = 50.0f;
    float antiVoidZ = 0.0f;
    bool antiVoidAutoDetectPending = true;
    double antiVoidAutoDetectAfter = 0.0;
    ActorScanCursor antiVoidScanCursor{};
    float antiVoidScanMinimum = 2147483648.0f;
    float automaticScale = 1.0f;
    bool automaticScaleEnabled = false;
    double lastAutomaticScaleAt = 0.0;
    double lastNoCollisionAt = 0.0;
    double lastPlayerEspAt = 0.0;
    bool canFlareEntities = false;
    SDK::AActor* flareOtherPlayerController = nullptr;
    int hotkeyFlightDistance = 15;
    bool modSettingsHotkeyFlyActive = false;
    bool modSettingsHotkeyFlySoundPending = false;
    double modSettingsHotkeyFlyLeaseUntil = 0.0;
    // NoHost_Teleport is an authoritative gameplay call, not a cheap local
    // transform write.  Keep the held-key behavior responsive while limiting
    // the number of replicated teleports issued by the 10 ms runtime pump.
    double lastModSettingsHotkeyFlyAt = 0.0;
    std::unordered_set<std::string> welcomedPlayers;
    std::unordered_map<int, std::string> lockedPlayerNames;
    std::unordered_map<int, std::string> originalPlayerNames;
    std::unordered_map<int, SDK::APawn*> lastKnownPawns;
    struct NativeWidgetTracker final {
        SDK::AActor* shell = nullptr;
        SDK::UWidgetComponent* component = nullptr;
        SDK::UUserWidget* widget = nullptr;
        SDK::AActor* followTarget = nullptr;
        float followHeight = 0.0f;
        SDK::FLinearColor color{};
    };

    // DLL-driven visual shells for the three authored world-space displays.
    // The original actor classes are used only for their SCS WidgetComponent
    // templates; ReceiveBeginPlay/ReceiveTick are intercepted, and all player
    // selection, transforms and widget data are maintained natively.
    std::unordered_map<int, NativeWidgetTracker> playerNameLabels;
    std::unordered_map<int, NativeWidgetTracker> playerInventoryLabels;
    std::unordered_map<int, NativeWidgetTracker> playerStartLabels;
    double rotateYaw = 0.0;
    float rotateSpeed = 4.0f;
    float jumpHigh = 400.0f;

    // Native BP_SE_FLY_C state. The original Actor always controls local
    // player 0; it is not a selected-player feature.
    bool flightEnabled = false;
    float flightSpeed = 50.0f;
    SDK::APawn* flightPawn = nullptr;
    SDK::APlayerController* flightController = nullptr;

    // Native BP_SE_LONGJUMP_C state. These fields mirror the Blueprint CDO
    // and its per-instance runtime variables.
    bool longJumpEnabled = false;
    bool longJumpAutoJump = false;
    bool longJumpStoredDefaults = false;
    SDK::APawn* longJumpPawn = nullptr;
    float longJumpSpeedCap = 675.0f;
    float longJumpGroundBoost = 1.0f;
    float longJumpDecay = 160.0f;
    bool longJumpNoInertia = true;
    std::int64_t longJumpStrictStage = 1;
    int longJumpStrictTicks = 0;
    float longJumpStrictBaseSpeed = 0.0f;
    SDK::FVector longJumpLastHorizontalVelocity{};
    float longJumpDefaultWalkSpeed = 300.0f;
    float longJumpDefaultSprintSpeed = 600.0f;
    float longJumpDefaultMaxWalkSpeed = 650.0f;

    // Native BP_SkinstCanOpenDoor_C timer state.
    double lastSkinStealerDoorAt = 0.0;

    std::string welcomePrefix;
    std::string welcomeSuffix;
    std::string welcomeSoundPath;
    double welcomeEnableAt = 0.0;
    bool welcomeRun = false;
    int welcomePlayerCount = 0;
    std::unordered_map<int, std::string> protectedPlayerNames;
    std::unordered_map<int, SDK::FVector> lastSafeLocations;
    std::unordered_map<int, SDK::FVector> originalPlayerScales;
    std::unordered_map<int, float> originalGravityScales;
    std::unordered_map<int, int> originalJumpCounts;
    std::unordered_map<int, float> originalAirControls;
    double lastTypewriterAt = 0.0;
    std::size_t typewriterCursor = 0;
    bool typewriterShrinking = true;
    std::string typewriterOriginalName;
    double lastRgbAt = 0.0;
    int rgbCostumeIndex = 0;
    double lastChatVisibilityAt = 0.0;
    // Lobby UMG is completely game/BP-owned. NativeRuntime must never call
    // ToggleEnabled, SetIsEnabled, SetVisibility, focus/input APIs, or list
    // refresh functions on UI_Menu_Lobby/W_Lobby_PlayerList. BP_AddPlayerW_C
    // is the only SEMOD-side owner of authored lobby/VOIP list behavior.
    double lastBunkerVoteAt = 0.0;
    double lastEntityEspAt = 0.0;
    double lastEspReconcileAt = 0.0;
    bool espReconcilePending = false;
    bool espScanActive = false;
    ActorScanCursor espScanCursor{};
    EntityClassCache entityClassCache;
    EntityActorIndex entityActorIndex;
    SDK::UWorld* entityIndexWorld = nullptr;
    SDK::ULevel* entityIndexLevel = nullptr;
    DWORD entityIndexThreadId = 0;
    ActorScanCursor entityIndexCursor{};
    bool entityIndexScanning = false;
    bool entityIndexReady = false;
    std::vector<std::pair<SDK::ULevel*, int>> entityIndexLevelShape;
    SDK::UWorld* entityCleanupWorld = nullptr;
    SDK::ULevel* entityCleanupLevel = nullptr;
    std::deque<IndexedEntityActor> entityCleanupTargets;
    std::deque<IndexedEntityActor> entityCleanupDeactivateTargets;
    ULONGLONG entityCleanupLastDestroyAt = 0;
    bool entityCleanupNeedsDiscovery = false;
    int entityCleanupDiscoveryPassesRemaining = 0;
    bool entityCleanupPending = false;
    int entityCleanupDestroyed = 0;
    bool espScanPlayersEnabled = false;
    bool espScanEntitiesEnabled = false;
    int espScanPlayerStencil = 1;
    int espScanEntityStencil = 1;
    double lastInfiniteFireAt = 0.0;
    double lastFireworkScanAt = 0.0;
    double lastGodModeAt = 0.0;
    double lastGodModeAttackAt = 0.0;
    double lastInventoryLabelAt = 0.0;
    double lastPlayerNameLabelAt = 0.0;
    double lastDisplayTransformAt = 0.0;
    double lastPlayerStartLabelAt = 0.0;
    double lastPlayerMaintenanceAt = 0.0;
    double lastAntiCheatAt = 0.0;
    double lastAuthoritativeMovementAt = 0.0;
    double lastWorldSweepAt = 0.0;
    double lastNoFallDamageAt = 0.0;
    double lastAntiVoidAt = 0.0;
    double lastSpawnDebugAt = 0.0;
    double lastRoomNameScanAt = 0.0;
    bool chineseRoomNameVersionGateChecked = false;

    // Native migration of SEMODV3_CreditsMenu "是否允许中途加入".
    // The user setting itself lives in gState.toggles; these fields only
    // remember whether the current world/lifecycle has received the authored
    // UpdateCanJoin call so travel/reset can replay it exactly once.
    SDK::UWorld* midJoinAppliedWorld = nullptr;
    bool midJoinApplyValid = false;
    bool midJoinAppliedValue = false;
    // Both helpers stay Blueprint-owned. Native code only ensures one authored
    // actor per UWorld and never edits UI_Menu_ModeSelection,
    // W_Lobby_PlayerList, or W_VOIP_PlayerList directly.
    double lastMaxPlayersActorEnsureAt = 0.0;
    SDK::AActor* maxPlayersForceActor = nullptr;
    double lastAddPlayerActorEnsureAt = 0.0;
    SDK::AActor* addPlayerWActor = nullptr;
    SDK::ULevelStreamingDynamic* aiNavMeshLevel = nullptr;
    SDK::AActor* deathSlideActor = nullptr;
    double lastDeathSlideAt = 0.0;
    double lastDeathSlideResolveAt = 0.0;
    bool deathSlideResolveComplete = false;
    std::size_t roomNameCursor = 0;
    SDK::UWorld* roomNameWorld = nullptr;
    std::unordered_set<std::uintptr_t> pendingRoomNameWidgets;
    std::unordered_set<std::uintptr_t> completedRoomNameWidgets;
    SDK::UWorld* lastWorld = nullptr;
    SDK::ULevel* lastPersistentLevel = nullptr;
    std::string lastWorldName;
    double lastWorldIdentityCheckAt = 0.0;
    std::uint64_t worldLifecycleRevision = 0;

    // DLL-owned persistence replaces every old SEMODKEY/SaveGame toggle.
    // It is loaded when Python first connects (system.get_status) and also
    // lazily from Tick, then re-applied whenever UWorld changes.
    bool persistentSettingsLoaded = false;
    bool persistentWorldReapplyPending = false;
    double persistentWorldReapplyStartedAt = 0.0;
    double persistentWorldReapplyNextAt = 0.0;
    std::uint32_t persistentWorldReapplyPass = 0;
    SDK::APlayerController* persistentLifecycleController = nullptr;
    SDK::APawn* persistentLifecyclePawn = nullptr;
    double lastPersistentLifecycleBindingCheckAt = 0.0;
    bool persistentStateDirty = false;
    double lastPersistentSaveAt = 0.0;
    std::string lastPersistentSnapshot;

    // Self anti-lag keeps the profanity assets alive in the current
    // BP_MyGameInstance and suppresses their key enumeration through the
    // preclassified ProcessEvent path. These are world-bound references only;
    // the desired toggle itself lives in the persistent toggle table.
    SDK::UWorld* antiLagSelfAppliedWorld = nullptr;
    SDK::UObject* antiLagProfanityTable = nullptr;
    SDK::UObject* antiLagDefaultProfanityTable = nullptr;
    std::uint32_t readCacheRefreshPhase = 0;
    double lastReadCacheRefreshAt = 0.0;
    double lastDroppedItemScanSliceAt = 0.0;

    SDK::APostProcessVolume* espPostProcessVolume = nullptr;
    SDK::UMaterialInterface* espMaterial = nullptr;
    SDK::UMaterialInstanceDynamic* espMaterialInstance = nullptr;
    std::string espMaterialPath;
    double lastTick = 0.0;
    double lastCameraTick = 0.0;
};

RuntimeState gState;

struct CachedReadResult final {
    GameTaskResult result;
    double publishedAt = 0.0;
};

std::mutex gReadCacheMutex;
std::unordered_map<std::string, CachedReadResult> gReadCache;
std::atomic<int> gRequestedSelectedPlayerIndex{0};
std::atomic<int> gRequestedActorEntityIndex{-1};
std::atomic<bool> gDroppedItemCountRequested{false};
std::atomic<std::uint32_t> gReadCacheDemandMask{0};
// Read by the global ProcessEvent hot path. Keep this atomic so unrelated
// events never touch the RuntimeState toggle map just to decide whether the
// third-person camera needs a frame callback.
std::atomic<bool> gThirdPersonFrameHookEnabled{false};
std::mutex gPersistenceWriteMutex;
std::atomic<std::uint64_t> gPersistenceWriteSerial{0};
std::atomic<std::uint64_t> gLatestPersistenceWriteSerial{0};
std::atomic<bool> gPersistenceWriteFailed{false};
std::atomic<std::uint64_t> gPersistenceWriteFailureCount{0};
std::mutex gPersistenceJobsMutex;
std::condition_variable gPersistenceJobsCondition;
std::size_t gPersistenceJobsInFlight = 0;

std::string SelectedPlayerCacheKey(int index) {
    return "native.player.get_selected_state:" + std::to_string(index);
}

std::string ActorRuntimeCacheKey(int index) {
    return "actor.get_runtime_state:" + std::to_string(index);
}

enum ReadCacheDemand : std::uint32_t {
    ReadStatus = 1u << 0,
    ReadPlayers = 1u << 1,
    ReadRuntime = 1u << 2,
    ReadSelected = 1u << 3,
    ReadMap = 1u << 4,
    ReadActor = 1u << 5,
    ReadOptions = 1u << 6,
};

void RequestReadCacheRefresh(std::uint32_t bit) {
    gReadCacheDemandMask.fetch_or(bit, std::memory_order_release);
}

void PublishReadCache(
    const std::string& key,
    GameTaskResult result,
    double nowSeconds = MonotonicSeconds()) {
    std::lock_guard<std::mutex> lock(gReadCacheMutex);
    gReadCache[key] = CachedReadResult{std::move(result), nowSeconds};
}

void ClearReadCache() {
    std::lock_guard<std::mutex> lock(gReadCacheMutex);
    gReadCache.clear();
}

void InvalidateMutableReadCaches() {
    // Stale-while-revalidate: never erase a snapshot after a Setter, because
    // the next Python poll would become a synchronous game-thread cache miss.
    // Keep serving the previous immutable value from the pipe worker while the
    // UI's optimistic override holds, and rebuild one authoritative snapshot
    // on a later bounded maintenance slice. Runtime toggles are prioritized so
    // every switch confirms well before the optimistic-state lease expires.
    RequestReadCacheRefresh(
        ReadRuntime | ReadMap | ReadOptions | ReadActor | ReadSelected);
    gState.readCacheRefreshPhase = 2u;
}

bool NeedsHighFrequencyRuntimeTick() noexcept {
    // Drive physics uses a fixed 60 Hz integrator fed from the existing 100 Hz
    // bounded runtime pump only while a managed vehicle has live dynamics.
    // Parked/unoccupied trucks remain on the 10 Hz maintenance lane.
    if (DriveVehicleSystem::Instance().NeedsHighFrequencyTick()) return true;
    // These are the authored 0.01-second controllers. Third person is handled
    // separately by lastCameraTick and therefore does not force every heavy
    // runtime maintainer to 100 Hz.
    return gState.autoRespawn ||
        gState.recordingTrack ||
        gState.trackPreviewActive ||
        gState.trackViewActive ||
        gState.flightEnabled ||
        gState.longJumpEnabled ||
        gState.modSettingsHotkeyFlyActive ||
        gState.freeOcmController != nullptr ||
        gState.freeOcmPawn != nullptr ||
        gState.freeOcmBackPawn != nullptr;
}
std::mutex gSessionCatalogMutex;

void SetActorCustomDepth(SDK::AActor* actor, bool enabled, int stencil);
bool IsEntityActor(const SDK::AActor* actor);

bool SupportsLegacyChineseRoomNameFix(std::string* versionOut = nullptr);

void RefreshAntiCheatHookState() {
    // Button_16 controls only SEMOD_EX anti-cheat validation branches. The
    // original CrashDetector and modules.cpp Blueprint try-wrapper are core
    // stability facilities and must stay active even when anti-cheat is off.
    const bool masterEnabled =
        gState.toggles["legacy.WBP_PlayerAntiCheat.Button_16"];
    gState.antiCheatHookEnabled = masterEnabled;
    gState.antiCrash = true;
}

bool StartsWith(const std::string& value, const char* prefix) {
    return value.rfind(prefix, 0) == 0;
}

bool IsReadOnlyNativeCommand(const std::string& command) {
    return command == "system.get_status" ||
        command == "system.ping" ||
        command == "system.get_player_list" ||
        command == "native.player.get_selected_state" ||
        command == "native.get_runtime_state" ||
        command == "system.get_runtime_options" ||
        command == "system.get_resource_catalog" ||
        command == "system.get_costume_catalog" ||
        command == "map.get_runtime_state" ||
        command == "actor.get_runtime_state" ||
        command == "openclaw.get_dynamic_context" ||
        command == "openclaw.get_player_transform" ||
        command == "openclaw.get_crosshair_trace" ||
        command == "actor.get_spawned_entities" ||
        command == "actor.get_spawned_objects" ||
        command == "actor.get_custom_actor_classes" ||
        command == "actor.get_amse_selection_entries" ||
        command == "actor.get_amse_autoload_entries" ||
        command == "server.get_state" ||
        command == "music.get_state" ||
        command == "vehicle.drive.get_state" ||
        command == "debug.scan_classes" ||
        command == "debug.get_functions" ||
        command == "debug.get_function_parameters" ||
        command == "debug.scan_developer_symbols" ||
        command == "secommand.dev.scan_symbols" ||
        command == "secommand.dev.dump_blueprint" ||
        command == "secommand.dev.get_function_parameters" ||
        command == "secommand.dev.get_properties" ||
        command == "secommand.dev.scan_instances" ||
        command == "secommand.dev.get_world_context" ||
        command == "secommand.dev.get_default_object" ||
        command == "secommand.dev.resolve_class" ||
        command == "secommand.dev.read_property" ||
        command == "secommand.hook.poll" ||
        command == "secommand.hook.scan_classes" ||
        command == "secommand.hook.get_functions" ||
        command == "debug.get_properties" ||
        command == "debug.scan_instances" ||
        command == "debug.read_property" ||
        command == "debug.get_blocklist" ||
        command == "debug.get_records";
}

std::string InternalNativeCommand(const std::string& command) {
    // Python exposes only stable native.* identifiers. Blueprint widget names
    // remain internal provenance keys used by the hand-migrated C++ handlers.
    if (StartsWith(command, "native.feature.")) {
        return "legacy." + command.substr(std::strlen("native.feature."));
    }
    if (StartsWith(command, "native.control.")) {
        const std::string payload =
            command.substr(std::strlen("native.control."));
        static constexpr std::array<std::pair<const char*, const char*>, 3>
            suffixes{{
                {".value", ".OnValueChanged"},
                {".text", ".OnTextChanged"},
                {".selection", ".OnSelectionChanged"},
            }};
        for (const auto& [publicSuffix, internalSuffix] : suffixes) {
            const std::size_t suffixLength = std::strlen(publicSuffix);
            if (payload.size() >= suffixLength &&
                payload.compare(payload.size() - suffixLength, suffixLength,
                                publicSuffix) == 0) {
                return "legacy." +
                    payload.substr(0, payload.size() - suffixLength) +
                    internalSuffix;
            }
        }
    }
    if (command == "native.hotkey.destroy_crosshair_actor") {
        return "legacy.WBP_ModSettings.HotkeyDestroyActor";
    }
    if (command == "native.hotkey.destroy_all_entities") {
        return "legacy.WBP_ModSettings.HotkeyDestroyAllEntities";
    }
    if (command == "native.hotkey.fly_state") {
        return "legacy.WBP_ModSettings.HotkeyFlyState";
    }
    if (command == "native.map.set_view_mode") {
        return "legacy.WBP_MAPFUNC.Button_ViewMode";
    }
    return command;
}

std::string PublicNativeFeatureCommand(const std::string& command) {
    if (StartsWith(command, "legacy.WBP_") ||
        StartsWith(command, "legacy.SEMOD_")) {
        return "native.feature." + command.substr(std::strlen("legacy."));
    }
    return command;
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), wide.data(), required) != required) {
        return {};
    }
    return wide;
}

SDK::FString FStringFromUtf8(const std::string& value) {
    // Dumper-8 FString is a non-owning TArray view. Keep several backing
    // buffers alive per thread so returned FString values never point at a
    // destroyed local std::wstring.
    thread_local std::array<std::wstring, 16> buffers;
    thread_local std::size_t cursor = 0;
    std::wstring& wide = buffers[cursor++ % buffers.size()];
    wide = Utf8ToWide(value);
    return SDK::FString(wide.c_str());
}

SDK::FName FNameFromUtf8(const std::string& value) {
    return SDK::UKismetStringLibrary::Conv_StringToName(FStringFromUtf8(value));
}

float ReadFloat(const std::string& json, const char* key, float fallback) {
    float value = fallback;
    return TryExtractJsonFloat(json, key, &value) ? value : fallback;
}

int ReadInt(const std::string& json, const char* key, int fallback) {
    std::int32_t value = fallback;
    return TryExtractJsonInt32(json, key, &value) ? value : fallback;
}

bool ReadBool(const std::string& json, const char* key, bool fallback) {
    bool value = fallback;
    return TryExtractJsonBool(json, key, &value) ? value : fallback;
}

std::string ReadString(
    const std::string& json,
    const char* key,
    const std::string& fallback = {}) {
    const std::string value = ExtractJsonString(json, key);
    return value.empty() ? fallback : value;
}

template <std::size_t N>
int CatalogIndexForPath(
    const std::array<std::string_view, N>& catalog,
    const std::string& path) noexcept {
    if (path.empty()) return -1;
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        if (catalog[i] == path) return static_cast<int>(i);
    }
    return -1;
}

int SelectedItemIndex(const std::string& request) noexcept {
    const int explicitIndex = ReadInt(request, "item_index", -1);
    if (explicitIndex >= 0 &&
        explicitIndex < static_cast<int>(resource_catalog::kDroppedItemClasses.size())) {
        return explicitIndex;
    }
    return CatalogIndexForPath(
        resource_catalog::kDroppedItemClasses,
        ReadString(request, "ComboBoxString_1"));
}

std::string SelectedDroppedItemPath(const std::string& request) {
    const std::string path = ReadString(request, "item_class_path", ReadString(request, "ComboBoxString_1"));
    if (!path.empty()) return path;
    const int index = SelectedItemIndex(request); // compatibility for older scripts only
    return index >= 0 ? std::string(resource_catalog::kDroppedItemClasses[static_cast<std::size_t>(index)]) : std::string{};
}

SDK::ADroppedItem* SpawnSelectedDroppedItem(SDK::UWorld* world,const std::string& request) noexcept {
    const std::string path = SelectedDroppedItemPath(request);
    SDK::UClass* type = native::LoadClass(path);
    // Validate BEFORE spawning: arbitrary class paths cannot run construction scripts here.
    if (!world || !type || !type->DefaultObject || !type->DefaultObject->IsA(SDK::ADroppedItem::StaticClass())) return nullptr;
    SDK::AActor* actor = native::SpawnActor(world,path,SDK::FVector{},SDK::FRotator{},SDK::FVector{1.0f,1.0f,1.0f},nullptr);
    if (!actor || !actor->IsA(SDK::ADroppedItem::StaticClass())) {
        if (actor) actor->K2_DestroyActor();
        return nullptr;
    }
    return static_cast<SDK::ADroppedItem*>(actor);
}

SDK::UClass* HandItemClassForRequest(const std::string& request) noexcept {
    const std::string droppedPath = SelectedDroppedItemPath(request);
    std::string path = runtime_catalog::HandPathForDropped(droppedPath);
    if (path.empty()) { // legacy path pairing, never a dynamically sorted row index
        const int index = CatalogIndexForPath(resource_catalog::kDroppedItemClasses,droppedPath);
        if (index >= 0) path = std::string(resource_catalog::kHandItemClasses[static_cast<std::size_t>(index)]);
    }
    SDK::UClass* type = native::LoadClass(path);
    return type && type->DefaultObject && type->DefaultObject->IsA(SDK::ABP_Item_C::StaticClass()) ? type : nullptr;
}

SDK::FVector ReadVector(
    const std::string& json,
    const char* x,
    const char* y,
    const char* z,
    const SDK::FVector& fallback = {}) {
    return {ReadFloat(json, x, fallback.X),
            ReadFloat(json, y, fallback.Y),
            ReadFloat(json, z, fallback.Z)};
}

SDK::FRotator ReadRotator(
    const std::string& json,
    const char* pitch,
    const char* yaw,
    const char* roll,
    const SDK::FRotator& fallback = {}) {
    return {ReadFloat(json, pitch, fallback.Pitch),
            ReadFloat(json, yaw, fallback.Yaw),
            ReadFloat(json, roll, fallback.Roll)};
}

void EnsureNativePersistentSettingsLoaded();
void PersistNativeSettingsIfChanged(bool force = false, bool synchronous = false);
void LoadAMSEAutoLoadConfig();
void EnsureNativeBlacklistLoaded();
void PublishAdmissionPolicy() {
    admission::Publish(gState.blacklistSteamIds,gState.maxRoomPlayersLocked,
        gState.maxRoomPlayers,gState.maxRoomPlayersAutoBlacklist);
}
bool AddSteamIdToBlacklist(const std::string& steamId);

bool ToggleValue(const std::string& command, const std::string& json) {
    bool current = gState.toggles[command];
    bool enabled = false;
    if (TryExtractJsonBool(json, "enabled", &enabled)) {
        current = enabled;
    } else {
        current = !current;
    }
    gState.toggles[command] = current;
    if (command == "legacy.WBP_PlayerPlay.Button_30") {
        gThirdPersonFrameHookEnabled.store(
            current, std::memory_order_release);
    }
    return current;
}

GameTaskResult Ok(const std::string& extra = {}) {
    std::ostringstream out;
    out << "{\"implemented\":true,\"native\":true";
    if (!extra.empty()) out << ',' << extra;
    out << '}';
    return {true, out.str(), {}};
}

GameTaskResult Fail(const std::string& error) {
    return {false, {}, error};
}

std::string JsonVector(const SDK::FVector& value) {
    std::ostringstream out;
    out << "{\"x\":" << value.X << ",\"y\":" << value.Y
        << ",\"z\":" << value.Z << '}';
    return out.str();
}

std::string JsonRotator(const SDK::FRotator& value) {
    std::ostringstream out;
    out << "{\"pitch\":" << value.Pitch << ",\"yaw\":" << value.Yaw
        << ",\"roll\":" << value.Roll << '}';
    return out.str();
}

SDK::UWorld* ExecutionWorld() noexcept {
    SDK::UWorld* world = GameThreadDispatcher::Instance().ExecutionWorld();
    return world ? world : semod::world::CurrentGameWorld();
}

SDK::UClass* FindLoadedClassQuery(std::string query) noexcept {
    try {
        while (!query.empty() && std::isspace(static_cast<unsigned char>(query.front()))) query.erase(query.begin());
        while (!query.empty() && std::isspace(static_cast<unsigned char>(query.back()))) query.pop_back();
        if (query.empty()) return nullptr;
        if (auto* found = SDK::UObject::FindObject<SDK::UClass>(
                query, SDK::EClassCastFlags::Class)) {
            return found;
        }
        const auto quote = query.find('\'');
        if (quote != std::string::npos && query.back() == '\'') query = query.substr(quote + 1, query.size() - quote - 2);
        for (const char* prefix : {"BlueprintGeneratedClass ", "Class "}) {
            const std::size_t length = std::strlen(prefix);
            if (query.rfind(prefix, 0) == 0) {
                query.erase(0, length);
                break;
            }
        }
        if (query.size() >= 2 &&
            ((query.front() == '\'' && query.back() == '\'') ||
             (query.front() == '"' && query.back() == '"'))) {
            query = query.substr(1, query.size() - 2);
        }
        if (auto* found = SDK::UObject::FindClass(query)) return found;
        if (auto* found = SDK::UObject::FindClass("Class " + query)) return found;
        if (auto* found = SDK::UObject::FindClass("BlueprintGeneratedClass " + query)) return found;
        if (query.rfind("/Script/", 0) == 0) {
            return SDK::UObject::FindClass("Class " + query.substr(8));
        }
        if (query.rfind("/Game/", 0) == 0) {
            if (query.find('.') == std::string::npos) query += "." + query.substr(query.find_last_of('/') + 1);
            if (query.size() < 2 || query.substr(query.size() - 2) != "_C") query += "_C";
            if (auto* found = SDK::UObject::FindClass("BlueprintGeneratedClass " + query)) return found;
            if (auto* found = SDK::UObject::FindClass("Class " + query)) return found;
            // A qualified path must never pick a same-named class in another package.
            return nullptr;
        }
        if (query.find_first_of("/.") != std::string::npos) return nullptr;
        std::string shortName = query;
        const auto slash = shortName.find_last_of('/');
        if (slash != std::string::npos) shortName = shortName.substr(slash + 1);
        const auto dot = shortName.find_last_of('.');
        if (dot != std::string::npos) shortName = shortName.substr(dot + 1);
        return shortName.empty() ? nullptr : SDK::UObject::FindClassFast(shortName);
    } catch (...) {
        return nullptr;
    }
}

native::PlayerHandle SelectedPlayer(const std::string& json) noexcept {
    return native::Player(ExecutionWorld(), ReadInt(json, "player_index", 0));
}

int V3SelectedPlayerIndex(const std::string& json) noexcept {
    return ReadInt(json, "player_index", ReadInt(json, "ComboBoxString_57", 0));
}

SDK::ABPCharacter_Demo_C* V3SelectedDemoPawnAt(
    SDK::UWorld* world,
    int index) noexcept {
    if (!world || index < 0) return nullptr;

    // The Python selector is populated from native::Players(), so resolve that
    // exact order first. GameplayStatics.GetPlayerPawn(index) only addresses
    // local-player slots on many server builds and previously made remote
    // trajectory recording fail with player_pawn_not_found.
    native::PlayerHandle selected = native::Player(world, index);
    if (selected.pawn &&
        selected.pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
        return static_cast<SDK::ABPCharacter_Demo_C*>(selected.pawn);
    }
    if (selected.controller) {
        SDK::APawn* controlledPawn = selected.controller->K2_GetPawn();
        if (controlledPawn &&
            controlledPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            return static_cast<SDK::ABPCharacter_Demo_C*>(controlledPawn);
        }
    }

    // On dedicated/listen-server builds PlayerState::PawnPrivate and Owner are
    // occasionally not populated at the moment the Python list is refreshed.
    // Resolve the selected PlayerState back through every live controller before
    // falling back to array position. This keeps the selector's semantic player
    // identity stable and fixes trajectory recording for remote players.
    if (selected.state) {
        SDK::TArray<SDK::AActor*> controllers;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world,
            SDK::TSubclassOf<SDK::AActor>(SDK::APlayerController::StaticClass()),
            &controllers);
        for (int i = 0; i < controllers.Num(); ++i) {
            if (!controllers.IsValidIndex(i) || !controllers[i] ||
                !controllers[i]->IsA(SDK::APlayerController::StaticClass())) {
                continue;
            }
            auto* controller = static_cast<SDK::APlayerController*>(controllers[i]);
            if (controller->PlayerState != selected.state) continue;
            SDK::APawn* pawn = controller->K2_GetPawn();
            if (pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                return static_cast<SDK::ABPCharacter_Demo_C*>(pawn);
            }
        }

        SDK::TArray<SDK::AActor*> demosByState;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world,
            SDK::TSubclassOf<SDK::AActor>(SDK::ABPCharacter_Demo_C::StaticClass()),
            &demosByState);
        for (int i = 0; i < demosByState.Num(); ++i) {
            if (!demosByState.IsValidIndex(i) || !demosByState[i] ||
                !demosByState[i]->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                continue;
            }
            auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(demosByState[i]);
            if (demo->PlayerState == selected.state) return demo;
        }
    }

    // Preserve the authored V3 server branch when a true local-player slot is
    // available, but do not treat its absence as a terminal error.
    if (SDK::UKismetSystemLibrary::IsServer(world)) {
        SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, index);
        if (pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            return static_cast<SDK::ABPCharacter_Demo_C*>(pawn);
        }

        SDK::TArray<SDK::AActor*> controllers;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world,
            SDK::TSubclassOf<SDK::AActor>(SDK::APlayerController::StaticClass()),
            &controllers);
        if (controllers.IsValidIndex(index) && controllers[index] &&
            controllers[index]->IsA(SDK::APlayerController::StaticClass())) {
            SDK::APawn* controllerPawn =
                static_cast<SDK::APlayerController*>(controllers[index])->K2_GetPawn();
            if (controllerPawn &&
                controllerPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                return static_cast<SDK::ABPCharacter_Demo_C*>(controllerPawn);
            }
        }
    }

    // Client cache and final server fallback: match the authored
    // GetAllActorsOfClass(BPCharacter_Demo_C)[index] behavior.
    SDK::TArray<SDK::AActor*> demos;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::ABPCharacter_Demo_C::StaticClass()),
        &demos);
    if (!demos.IsValidIndex(index) || !demos[index] ||
        !demos[index]->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
        return nullptr;
    }
    return static_cast<SDK::ABPCharacter_Demo_C*>(demos[index]);
}

SDK::ABPCharacter_Demo_C* V3SelectedDemoPawn(
    SDK::UWorld* world,
    const std::string& json) noexcept {
    if (SDK::ABPCharacter_Demo_C* direct =
            V3SelectedDemoPawnAt(world, V3SelectedPlayerIndex(json))) {
        return direct;
    }

    // The UI sends the selected player's semantic identity together with the
    // index. Use it as a final fallback when UE has reordered PlayerArray or the
    // server/controller arrays between the list poll and the click.
    const std::string requestedSteamId = ReadString(json, "steam_id");
    const std::string requestedName = ReadString(json, "player_name");
    if (requestedSteamId.empty() && requestedName.empty()) return nullptr;

    SDK::TArray<SDK::AActor*> demos;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::ABPCharacter_Demo_C::StaticClass()),
        &demos);
    for (int i = 0; i < demos.Num(); ++i) {
        if (!demos.IsValidIndex(i) || !demos[i] ||
            !demos[i]->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            continue;
        }
        auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(demos[i]);
        native::PlayerHandle candidate{
            i, demo->PlayerState, demo, demo->Controller &&
                demo->Controller->IsA(SDK::APlayerController::StaticClass())
                    ? static_cast<SDK::APlayerController*>(demo->Controller)
                    : nullptr,
            false};
        if (!requestedSteamId.empty() &&
            native::SteamId(candidate) == requestedSteamId) {
            return demo;
        }
        if (!requestedName.empty() &&
            native::PlayerName(candidate) == requestedName) {
            return demo;
        }
    }
    return nullptr;
}

SDK::APlayerController* V3SelectedGameplayController(
    SDK::UWorld* world,
    const std::string& json) noexcept {
    if (!world) return nullptr;
    return SDK::UGameplayStatics::GetPlayerController(
        world, V3SelectedPlayerIndex(json));
}

std::vector<SDK::APlayerController*> V3PlayerControllers(
    SDK::UWorld* world) {
    std::vector<SDK::APlayerController*> result;
    if (!world) return result;

    const auto callSequence = gNativeCallFailureSequence;
    SDK::TArray<SDK::AActor*> actors;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::APlayerController::StaticClass()),
        &actors);
    if (gNativeCallFailureSequence != callSequence)
        return result;
    if (actors.Num() < 0 || actors.Num() > 1000000 || actors.Max() < actors.Num())
        return result;
    struct ReleaseActors {SDK::TArray<SDK::AActor*>& array;~ReleaseActors(){array.Free();}} release{actors};
    result.reserve(static_cast<std::size_t>(std::max(0, actors.Num())));
    for (int index = 0; index < actors.Num(); ++index) {
        if (!actors.IsValidIndex(index) || !native::IsLiveActor(actors[index], world) ||
            !actors[index]->IsA(SDK::APlayerController::StaticClass())) {
            continue;
        }
        result.push_back(static_cast<SDK::APlayerController*>(actors[index]));
    }
    return result;
}

std::vector<SDK::ABPCharacter_Demo_C*> V3DemoCharacters(
    SDK::UWorld* world) {
    std::vector<SDK::ABPCharacter_Demo_C*> result;
    if (!world) return result;

    const auto callSequence = gNativeCallFailureSequence;
    SDK::TArray<SDK::AActor*> actors;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::ABPCharacter_Demo_C::StaticClass()),
        &actors);
    if (gNativeCallFailureSequence != callSequence)
        return result;
    if (actors.Num() < 0 || actors.Num() > 1000000 || actors.Max() < actors.Num())
        return result;
    struct ReleaseActors {SDK::TArray<SDK::AActor*>& array;~ReleaseActors(){array.Free();}} release{actors};
    result.reserve(static_cast<std::size_t>(std::max(0, actors.Num())));
    for (int index = 0; index < actors.Num(); ++index) {
        if (!actors.IsValidIndex(index) || !native::IsLiveActor(actors[index], world) ||
            !actors[index]->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            continue;
        }
        result.push_back(static_cast<SDK::ABPCharacter_Demo_C*>(actors[index]));
    }
    return result;
}

std::string StableControllerSteamId(SDK::APlayerController* controller) {
    if (!controller) return {};
    SDK::FBPUniqueNetId uniqueId{};
    SDK::UAdvancedSessionsLibrary::GetUniqueNetID(controller, &uniqueId);
    SDK::FString text;
    SDK::UAdvancedSessionsLibrary::UniqueNetIdToString(uniqueId, &text);
    std::string value = text.ToString();
    if (value.size() > 17) value.resize(17);
    return value;
}

std::string StableSelectedPlayerTarget(
    SDK::UWorld* world,
    const std::string& request,
    SDK::ABPCharacter_Demo_C* demo = nullptr) {
    const int index = V3SelectedPlayerIndex(request);
    SDK::APlayerController* controller =
        V3SelectedGameplayController(world, request);
    std::string steamId = StableControllerSteamId(controller);
    if (steamId.empty()) {
        for (const native::PlayerHandle& player : native::Players(world)) {
            if ((demo && player.pawn == demo) ||
                (controller && player.controller == controller) ||
                (demo && demo->PlayerState && player.state == demo->PlayerState)) {
                steamId = native::SteamId(player);
                break;
            }
        }
    }
    if (!steamId.empty()) return "steam:" + steamId;
    return "index:" + std::to_string(std::max(0, index));
}

struct PersistentSelectedPlayer final {
    int index = -1;
    SDK::APlayerController* controller = nullptr;
    SDK::ABPCharacter_Demo_C* demo = nullptr;
};

PersistentSelectedPlayer ResolvePersistentSelectedPlayer(
    SDK::UWorld* world,
    const std::string& target) {
    PersistentSelectedPlayer result{};
    if (!world || target.empty()) return result;

    if (StartsWith(target, "steam:")) {
        const std::string expected = target.substr(6);
        const auto controllers = V3PlayerControllers(world);
        for (std::size_t i = 0; i < controllers.size(); ++i) {
            SDK::APlayerController* controller = controllers[i];
            if (StableControllerSteamId(controller) != expected) continue;
            result.index = static_cast<int>(i);
            result.controller = controller;
            SDK::APawn* pawn = controller ? controller->K2_GetPawn() : nullptr;
            result.demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
                : nullptr;
            if (!result.demo) {
                SDK::APawn* indexedPawn = V3SelectedDemoPawnAt(world, result.index);
                result.demo = indexedPawn &&
                    indexedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                    ? static_cast<SDK::ABPCharacter_Demo_C*>(indexedPawn)
                    : nullptr;
            }
            return result;
        }
        for (const native::PlayerHandle& player : native::Players(world)) {
            if (native::SteamId(player) != expected) continue;
            result.index = player.index;
            result.controller = player.controller;
            result.demo = player.pawn &&
                player.pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(player.pawn)
                : nullptr;
            return result;
        }
        return result;
    }

    if (StartsWith(target, "index:")) {
        try {
            result.index = std::max(0, std::stoi(target.substr(6)));
        } catch (...) {
            return {};
        }
        result.controller = SDK::UGameplayStatics::GetPlayerController(
            world, result.index);
        SDK::APawn* pawn = V3SelectedDemoPawnAt(world, result.index);
        result.demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
            ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
            : nullptr;
    }
    return result;
}

void RememberPersistentSelectedTarget(
    const std::string& command,
    SDK::UWorld* world,
    const std::string& request,
    SDK::ABPCharacter_Demo_C* demo) {
    gState.persistentToggleTargets[command] =
        StableSelectedPlayerTarget(world, request, demo);
}

void ForgetPersistentSelectedTarget(const std::string& command) {
    gState.persistentToggleTargets.erase(command);
    gState.persistentToggleFloatBackups.erase(command);
}

std::string V3PlayerStateGetPlayerName(
    SDK::APlayerState* playerState) {
    // BPFL_PlayerName.PlayerStateGetPlayerName is an actual SEMOD_P root
    // dependency. In this cooked asset the Fancy Online branch is guarded by
    // a constant false jump, so the authored reachable result is exactly
    // PlayerState.GetPlayerName; a null context yields the default empty text.
    return playerState
        ? playerState->GetPlayerName().ToString()
        : std::string{};
}

std::string V3PlayerStateGetPlayerName(
    SDK::ABPCharacter_Demo_C* demo) {
    return V3PlayerStateGetPlayerName(demo ? demo->PlayerState : nullptr);
}

void RefreshV3LocationCharacterCache(SDK::UWorld* world) {
    gState.locationCharacters.clear();
    gState.locationCharacterNames.clear();
    if (!world) return;

    // The UI can poll as fast as 20 Hz. GameState::PlayerArray is already the
    // authoritative live player snapshot and avoids a full
    // GetAllActorsOfClass(BPCharacter_Demo_C) traversal on every poll. The
    // published indexes still map directly to this cached array.
    for (const native::PlayerHandle& player : native::Players(world)) {
        SDK::APawn* pawn = player.pawn;
        if (!pawn || !pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            continue;
        }
        auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(pawn);
        if (!native::IsLiveActor(demo, world)) continue;
        gState.locationCharacters.push_back(demo);
        gState.locationCharacterNames.push_back(
            V3PlayerStateGetPlayerName(demo));
    }
}

SDK::ABPCharacter_Demo_C* V3LocationCharacterAt(
    SDK::UWorld* world,
    int index) {
    if (gState.locationCharacters.empty()) {
        RefreshV3LocationCharacterCache(world);
    }
    if (index < 0 || index >= static_cast<int>(gState.locationCharacters.size())) {
        return nullptr;
    }
    SDK::ABPCharacter_Demo_C* demo =
        gState.locationCharacters[static_cast<std::size_t>(index)];
    return native::IsLiveActor(demo, world) ? demo : nullptr;
}

std::vector<SDK::AActor*> WorldActors(SDK::UWorld* world) {
    std::vector<SDK::AActor*> result;
    if (!world) return result;
    const int levelCount = std::clamp(world->Levels.Num(), 0, 4096);
    for (int li = 0; li < levelCount; ++li) {
        if (!world->Levels.IsValidIndex(li)) continue;
        SDK::ULevel* level = world->Levels[li];
        if (!level || level->OwningWorld != world) continue;
        const int actorCount = std::clamp(level->Actors.Num(), 0, 1000000);
        for (int ai = 0; ai < actorCount; ++ai) {
            if (!level->Actors.IsValidIndex(ai)) continue;
            SDK::AActor* actor = level->Actors[ai];
            if (native::IsLiveActor(actor, world)) result.push_back(actor);
        }
    }
    return result;
}

bool InvokeAnyWorldActor(
    SDK::UWorld* world,
    std::initializer_list<const char*> functionNames) {
    for (SDK::AActor* actor : WorldActors(world)) {
        for (const char* name : functionNames) {
            if (native::InvokeNoArgs(actor, name)) return true;
        }
    }
    return false;
}

void RemoveDeadRecords(std::vector<ActorRecord>* records, SDK::UWorld* world) {
    records->erase(
        std::remove_if(records->begin(), records->end(),
            [world](const ActorRecord& record) {
                return !native::IsLiveActor(record.actor, world);
            }),
        records->end());
}

SDK::AActor* SpawnTracked(
    SDK::UWorld* world,
    const std::string& path,
    const std::string& name,
    const SDK::FVector& location,
    const SDK::FRotator& rotation,
    const SDK::FVector& scale,
    std::vector<ActorRecord>* records,
    int* revision) {
    // V3 BeginDeferredActorSpawnFromClass nodes leave Owner disconnected.
    SDK::AActor* actor = native::SpawnActor(
        world, path, location, rotation, scale, nullptr);
    if (!actor) return nullptr;
    actor->SetReplicates(true);
    if (!name.empty()) {
        native::InvokeString(actor, "SetActorLabel", name);
    }
    if (records->size() >= kMaximumTrackedActors) {
        records->erase(records->begin());
    }
    records->push_back({actor, path, name.empty() ? actor->GetName() : name});
    ++*revision;

    // Entity ESP is persistent, not a one-shot scan. A newly spawned
    // /Game/Entity/ actor must receive CustomDepth immediately and is also
    // queued for the next reconciliation in case it creates components later
    // in BeginPlay.
    if (gState.entityEsp && IsEntityActor(actor)) {
        SetActorCustomDepth(
            actor, true, std::clamp(gState.entityEspColor + 1, 1, 255));
        gState.espReconcilePending = true;
    }
    return actor;
}

bool DeleteTracked(
    std::vector<ActorRecord>* records,
    int index,
    SDK::UWorld* world,
    int* revision) {
    RemoveDeadRecords(records, world);
    if (index < 0 || index >= static_cast<int>(records->size())) return false;
    SDK::AActor* actor = (*records)[static_cast<std::size_t>(index)].actor;
    if (native::IsLiveActor(actor, world)) actor->K2_DestroyActor();
    records->erase(records->begin() + index);
    ++*revision;
    return true;
}

SDK::FVector PlayerLocation(const native::PlayerHandle& player) {
    return player.pawn ? player.pawn->K2_GetActorLocation() : SDK::FVector{};
}

SDK::FRotator PlayerRotation(const native::PlayerHandle& player) {
    return player.pawn ? player.pawn->K2_GetActorRotation() : SDK::FRotator{};
}

void SendClientMessage(const native::PlayerHandle& player, const std::string& text) {
    if (!player.controller) return;
    player.controller->ClientMessage(FStringFromUtf8(text), SDK::FName{}, 5.0f);
}

bool SetPlayerMovement(native::PlayerHandle& player, bool enabled) {
    // Exact WBP_PlayerOPT implementation: CharacterMovement.SetMovementMode
    // with MOVE_None (0) or MOVE_Walking (1).
    if (!player.pawn || !player.pawn->IsA(SDK::ACharacter::StaticClass())) {
        return false;
    }
    auto* movement = static_cast<SDK::ACharacter*>(player.pawn)->CharacterMovement;
    if (!movement) return false;
    movement->SetMovementMode(
        enabled ? SDK::EMovementMode::MOVE_Walking
                : SDK::EMovementMode::MOVE_None,
        0);
    return true;
}

SDK::ABPCharacter_Demo_C* DemoCharacter(const native::PlayerHandle& player) {
    if (!player.pawn || !player.pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
        return nullptr;
    }
    return static_cast<SDK::ABPCharacter_Demo_C*>(player.pawn);
}

bool ExecuteNoHostTeleport(
    SDK::ABPCharacter_Demo_C* demo,
    const SDK::FVector& position,
    const SDK::FRotator& rotation) {
    if (!demo) return false;

    // Exact Blueprint NoHost_Teleport helper used throughout SEMOD:
    // the BPCharacter_Demo -> BP_Pushable cast output is wired into both
    // StartPushingActor_SERVER and StopPushingActor_SERVER.  Both the cast
    // success and Cast Failed execution pins converge on StartPushingActor,
    // therefore the RPCs are still called when the cast result is null.
    // Do not replace this with K2_TeleportTo and do not skip the null call.
    TrustedInternalRpcScope trustedRpc;
    demo->StartPushingActor_SERVER(nullptr, position, rotation);
    demo->StopPushingActor_SERVER(nullptr);
    return true;
}

void SetCharacterAttribute(
    native::PlayerHandle& player,
    int attribute,
    float value) {
    SDK::ABPCharacter_Demo_C* demo = DemoCharacter(player);
    SDK::ACharacter* character = player.pawn && player.pawn->IsA(SDK::ACharacter::StaticClass())
        ? static_cast<SDK::ACharacter*>(player.pawn)
        : nullptr;
    SDK::UCharacterMovementComponent* movement = character
        ? character->CharacterMovement
        : nullptr;
    switch (attribute) {
    case 0: // WalkSpeed, RepIndex 24, OnRep_WalkSpeed
        if (demo) {
            demo->FlushNetDormancy();
            demo->WalkSpeed = value;
            SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                demo, 24, SDK::UKismetStringLibrary::Conv_StringToName(
                    FStringFromUtf8("WalkSpeed")));
            demo->OnRep_WalkSpeed();
        }
        break;
    case 1: // SprintSpeed, RepIndex 25, OnRep_SprintSpeed
        if (demo) {
            demo->FlushNetDormancy();
            demo->SprintSpeed = value;
            SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                demo, 25, SDK::UKismetStringLibrary::Conv_StringToName(
                    FStringFromUtf8("SprintSpeed")));
            demo->OnRep_SprintSpeed();
        }
        break;
    case 2:
        if (movement) movement->MaxWalkSpeedCrouched = value;
        break;
    case 3:
        if (movement) movement->MaxSwimSpeed = value;
        break;
    case 4:
        if (movement) movement->JumpZVelocity = value;
        break;
    case 5: // JumpMaxCount, RepIndex 21
        if (character) {
            character->FlushNetDormancy();
            character->JumpMaxCount = static_cast<int>(std::trunc(value));
            SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                character, 21, SDK::UKismetStringLibrary::Conv_StringToName(
                    FStringFromUtf8("JumpMaxCount")));
        }
        break;
    case 6:
        if (movement) movement->MaxAcceleration = value;
        break;
    case 7:
        if (movement) movement->GroundFriction = value;
        break;
    case 8:
        if (player.state && player.state->IsA(SDK::AMP_PS_C::StaticClass())) {
            static_cast<SDK::AMP_PS_C*>(player.state)->Sanity = value;
        }
        break;
    case 9:
        if (demo) demo->MaxStamina = value;
        break;
    default:
        break;
    }
}



bool SetActorScaleViaV3Transform(
    SDK::AActor* actor,
    const SDK::FVector& scale) {
    if (!actor) return false;
    // WBP_PlayerModels uses GetTransform -> BreakTransform -> MakeTransform
    // with only Scale replaced, then K2_SetActorTransform(Sweep=false,
    // Teleport=true).  Do not reduce this to SetActorScale3D: the authored
    // node has different movement/teleport semantics.
    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        actor->K2_GetActorLocation(), actor->K2_GetActorRotation(), scale);
    SDK::FHitResult hit{};
    return actor->K2_SetActorTransform(transform, false, &hit, true);
}

void SetActorCustomDepth(SDK::AActor* actor, bool enabled, int stencil = 1) {
    if (!actor) return;
    const auto components = actor->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UPrimitiveComponent::StaticClass()));
    for (int i = 0; i < components.Num(); ++i) {
        if (!components.IsValidIndex(i) || !components[i] ||
            !components[i]->IsA(SDK::UPrimitiveComponent::StaticClass())) continue;
        auto* primitive = static_cast<SDK::UPrimitiveComponent*>(components[i]);
        primitive->SetRenderCustomDepth(enabled);
        if (enabled) primitive->SetCustomDepthStencilValue(stencil);
    }
}

void SetCharacterMeshCustomDepth(SDK::AActor* actor, bool enabled, int stencil = 1) {
    if (!actor || !actor->IsA(SDK::ACharacter::StaticClass())) return;
    auto* character = static_cast<SDK::ACharacter*>(actor);
    if (!character->Mesh) return;
    character->Mesh->SetRenderCustomDepth(enabled);
    if (enabled) character->Mesh->SetCustomDepthStencilValue(stencil);
}

bool IsPlayerEspCharacter(const SDK::AActor* actor) {
    return actor && actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass());
}

std::string CanonicalObjectAssetPath(const SDK::UObject* object) {
    if (!object) return {};
    std::string fullName = object->GetFullName();
    const std::size_t game = fullName.find("/Game/");
    if (game != std::string::npos) fullName.erase(0, game);
    else {
        const std::size_t space = fullName.find(' ');
        if (space != std::string::npos) fullName.erase(0, space + 1);
    }
    while (!fullName.empty() &&
           (fullName.front() == '\'' || fullName.front() == '"')) {
        fullName.erase(fullName.begin());
    }
    while (!fullName.empty() &&
           (fullName.back() == '\'' || fullName.back() == '"')) {
        fullName.pop_back();
    }
    return fullName;
}

std::string NormalizeGameAssetPath(std::string path) {
    // UE soft-reference string formatting differs between editor/shipping and
    // between already-loaded and freshly loaded classes. Normalize all of these:
    //   /Game/Entity/Foo.Foo_C
    //   BlueprintGeneratedClass /Game/Entity/Foo.Foo_C
    //   BlueprintGeneratedClass'/Game/Entity/Foo.Foo_C'
    // into the authored /Game/... soft path before prefix checks.
    const std::size_t game = path.find("/Game/");
    if (game != std::string::npos) path.erase(0, game);
    while (!path.empty() &&
           (path.back() == '\'' || path.back() == '"' ||
            path.back() == ' ' || path.back() == '\r' || path.back() == '\n')) {
        path.pop_back();
    }
    return path;
}

SDK::UClass* ActorClassPointerProtected(const SDK::AActor* actor) noexcept {
    // Keep SEH in a leaf function with only POD/raw-pointer state.  MSVC emits
    // C2712 when __try shares a function with std::string/FString RAII objects.
    __try {
        return actor ? actor->Class : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

std::string ActorClassSoftPathProtected(const SDK::AActor* actor) {
    SDK::UClass* actorClassObject = ActorClassPointerProtected(actor);
    if (!actorClassObject) return {};

    // Exact WBP_ItemOpt graph:
    // Actor.GetClass -> Conv_ClassToSoftClassReference ->
    // Conv_SoftClassReferenceToString. The generated SDK's GetFullName uses
    // FName::ToString, which strips package directories and cannot classify assets.
    const SDK::TSubclassOf<SDK::UObject> actorClass(actorClassObject);
    const SDK::TSoftClassPtr<SDK::UClass> softClass =
        SDK::UKismetSystemLibrary::Conv_ClassToSoftClassReference(actorClass);
    std::string path =
        SDK::UKismetSystemLibrary::Conv_SoftClassReferenceToString(
            softClass).ToString();
    return NormalizeGameAssetPath(std::move(path));
}

bool IsLiveUObjectProtected(const SDK::UObject* object) noexcept {
    __try {
        if (!object || !SDK::UObject::GObjects) return false;
        if (object->Index < 0 || object->Index >= SDK::UObject::GObjects->Num()) {
            return false;
        }
        return SDK::UObject::GObjects->GetByIndex(object->Index) == object;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsAProtected(
    const SDK::UObject* object,
    SDK::UClass* expectedClass) noexcept {
    __try {
        return IsLiveUObjectProtected(object) && expectedClass &&
            object->IsA(expectedClass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsUsableObjectInstanceProtected(
    SDK::UObject* object,
    SDK::UClass* expectedClass) noexcept {
    // Keep SEH in a POD-only leaf. Placing __try directly in the templated
    // GetAllInstancesOf function would trigger MSVC C2712 because that
    // function owns a std::vector requiring C++ unwinding.
    __try {
        if (!object || !expectedClass || !SDK::UObject::GObjects) return false;
        if (object->Index < 0 || object->Index >= SDK::UObject::GObjects->Num()) {
            return false;
        }
        if (SDK::UObject::GObjects->GetByIndex(object->Index) != object ||
            !object->IsA(expectedClass) || object->IsDefaultObject()) {
            return false;
        }
        if ((object->Flags & SDK::EObjectFlags::BeginDestroyed) ||
            (object->Flags & SDK::EObjectFlags::FinishDestroyed)) {
            return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int GlobalObjectCountProtected() noexcept {
    __try {
        return SDK::UObject::GObjects ? SDK::UObject::GObjects->Num() : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

SDK::UObject* GlobalObjectAtProtected(int index) noexcept {
    __try {
        if (!SDK::UObject::GObjects || index < 0 ||
            index >= SDK::UObject::GObjects->Num()) {
            return nullptr;
        }
        return SDK::UObject::GObjects->GetByIndex(index);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool EntityClassIdentityProtected(
    const SDK::AActor* actor, EntityClassIdentity* identity) noexcept {
    __try {
        auto* type = actor ? actor->Class : nullptr;
        // Preserve the Blueprint class conversion contract; GObjects membership
        // is not an additional eligibility test for packaged generated classes.
        if (!type ||
            (type->Flags & SDK::EObjectFlags::BeginDestroyed) ||
            (type->Flags & SDK::EObjectFlags::FinishDestroyed)) return false;
        *identity = {type, type->Index, type->Name.ComparisonIndex,
            type->Name.Number, type->Outer};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsEntityActor(const SDK::AActor* actor) {
    EntityClassIdentity identity;
    if (!EntityClassIdentityProtected(actor, &identity)) return false;
    return gState.entityClassCache.IsEntity(identity, [&] {
        return ActorClassSoftPathProtected(actor);
    });
}

bool ReadIndexedEntityActorProtected(
    SDK::AActor* actor, IndexedEntityActor* identity) noexcept {
    __try {
        if (!actor || actor->IsDefaultObject() || actor->bActorIsBeingDestroyed) return false;
        *identity = {actor, actor->Index, actor->Name.ComparisonIndex,
            actor->Name.Number, actor->Class, actor->Outer};
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsIndexedEntityLiveProtected(
    const IndexedEntityActor& identity, SDK::UWorld* world) noexcept {
    __try {
        auto* objects = SDK::UObject::GObjects.GetTypedPtr();
        if (!objects || identity.index < 0 || identity.index >= objects->Num() ||
            objects->GetByIndex(identity.index) != identity.object) return false;
        auto* actor = static_cast<SDK::AActor*>(const_cast<void*>(identity.object));
        return actor && actor->Index == identity.index &&
            actor->Name.ComparisonIndex == identity.nameIndex &&
            actor->Name.Number == identity.nameNumber && actor->Class == identity.type &&
            actor->Outer == identity.outer &&
            !(actor->Flags & SDK::EObjectFlags::BeginDestroyed) &&
            !(actor->Flags & SDK::EObjectFlags::FinishDestroyed) &&
            native::IsLiveActor(actor, world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void EnsureEntityActorIndexWorld(SDK::UWorld* world) {
    gState.entityIndexThreadId = GetCurrentThreadId();
    if (gState.entityIndexWorld == world &&
        gState.entityIndexLevel == world->PersistentLevel) return;
    gState.entityActorIndex.Clear();
    gState.entityIndexWorld = world;
    gState.entityIndexLevel = world->PersistentLevel;
    gState.entityIndexCursor = {};
    gState.entityIndexScanning = false;
    gState.entityIndexReady = false;
    gState.entityIndexLevelShape.clear();
}

std::vector<std::pair<SDK::ULevel*, int>> EntityLevelShape(SDK::UWorld* world) {
    std::vector<std::pair<SDK::ULevel*, int>> result;
    for (int i = 0; i < std::clamp(world->Levels.Num(), 0, 4096); ++i) {
        auto* level = world->Levels[i];
        result.emplace_back(level, level && level->OwningWorld == world ? level->Actors.Num() : 0);
    }
    return result;
}

void TrackEntityActor(SDK::AActor* actor, SDK::UWorld* world) {
    if (!actor || !world || world != gState.entityIndexWorld ||
        !IsEntityActor(actor) || !native::IsLiveActor(actor, world)) return;
    IndexedEntityActor identity;
    if (!ReadIndexedEntityActorProtected(actor, &identity)) return;
    if (gState.entityActorIndex.Upsert(identity) && gState.entityCleanupPending &&
        gState.entityCleanupNeedsDiscovery && gState.entityCleanupWorld == world &&
        gState.entityCleanupLevel == world->PersistentLevel) {
        gState.entityCleanupTargets.push_back(identity);
        gState.entityCleanupDeactivateTargets.push_back(identity);
    }
}

void PumpEntityActorIndex(SDK::UWorld* world) {
    EnsureEntityActorIndexWorld(world);
    const auto shape = EntityLevelShape(world);
    if (!gState.entityIndexScanning && (!gState.entityIndexReady ||
        shape != gState.entityIndexLevelShape)) {
        gState.entityIndexCursor = {};
        gState.entityIndexScanning = true;
        gState.entityIndexReady = false;
        gState.entityIndexLevelShape = shape;
    }
    if (!gState.entityIndexScanning) return;
    const bool complete = PumpActorScan(gState.entityIndexCursor, world,
        [&](SDK::AActor* actor) { TrackEntityActor(actor, world); },
        2048, std::chrono::microseconds(500));
    if (complete) {
        gState.entityIndexScanning = false;
        gState.entityIndexReady = EntityLevelShape(world) == gState.entityIndexLevelShape;
        gState.entityActorIndex.Prune([&](const IndexedEntityActor& actor) {
            return IsIndexedEntityLiveProtected(actor, world);
        });
        if (gState.entityCleanupNeedsDiscovery && gState.entityCleanupWorld == world) {
            // Validate a changed layout once, including additions behind the
            // cursor. Continuous spawns must not turn a one-shot into a toggle.
            if (gState.entityCleanupDiscoveryPassesRemaining > 0) {
                --gState.entityCleanupDiscoveryPassesRemaining;
            }
            if (gState.entityIndexReady || gState.entityCleanupDiscoveryPassesRemaining == 0) {
                gState.entityCleanupNeedsDiscovery = false;
            }
        }
    }
}

bool DestroyEntityActorProtected(
    const IndexedEntityActor& identity, SDK::UWorld* world) noexcept {
    __try {
        if (!IsIndexedEntityLiveProtected(identity, world)) return false;
        auto* actor = static_cast<SDK::AActor*>(const_cast<void*>(identity.object));
        if (!IsEntityActor(actor)) return false;
        actor->SetReplicates(false);
        actor->K2_DestroyActor();
        // A rejected UE destruction must remain indexed for the next request.
        return !IsIndexedEntityLiveProtected(identity, world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool DeactivateEntityActorProtected(
    const IndexedEntityActor& identity, SDK::UWorld* world) noexcept {
    __try {
        if (!IsIndexedEntityLiveProtected(identity, world)) return false;
        auto* actor = static_cast<SDK::AActor*>(const_cast<void*>(identity.object));
        actor->SetActorHiddenInGame(true);
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void PumpEntityCleanup(SDK::UWorld* world) {
    if (!gState.entityCleanupPending) return;
    if (!world || world != gState.entityCleanupWorld ||
        world->PersistentLevel != gState.entityCleanupLevel) {
        gState.entityCleanupPending = false;
        gState.entityCleanupWorld = nullptr;
        gState.entityCleanupLevel = nullptr;
        gState.entityCleanupTargets.clear();
        gState.entityCleanupDeactivateTargets.clear();
        gState.entityCleanupNeedsDiscovery = false;
        gState.entityCleanupDiscoveryPassesRemaining = 0;
        return;
    }
    DrainIndexedEntities(gState.entityCleanupDeactivateTargets,
        [&](const IndexedEntityActor& identity) {
            return DeactivateEntityActorProtected(identity, world);
        }, std::chrono::microseconds(500));
    // EndPlay/AI teardown can be expensive. Never batch those UE calls in
    // one callback, even when an IPC command and Tick run in the same frame.
    const auto now = GetTickCount64();
    if (gState.entityCleanupLastDestroyAt && now - gState.entityCleanupLastDestroyAt < 16) return;
    gState.entityCleanupLastDestroyAt = now;
    gState.entityCleanupDestroyed += DrainIndexedEntities(gState.entityCleanupTargets,
        [&](const IndexedEntityActor& actor) {
            const auto started = std::chrono::steady_clock::now();
            const bool destroyed = DestroyEntityActorProtected(actor, world);
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
            if (elapsed >= 4000) LogWarning(
                "[Performance] entity destruction index=%d: %.3f ms.",
                actor.index, static_cast<double>(elapsed) / 1000.0);
            if (destroyed || !IsIndexedEntityLiveProtected(actor, world)) {
                gState.entityActorIndex.Erase(actor);
            }
            return destroyed;
        }, std::chrono::microseconds(350), 1);
    if (gState.entityCleanupTargets.empty() && !gState.entityCleanupNeedsDiscovery) {
        gState.entityCleanupPending = false;
        gState.entityCleanupWorld = nullptr;
        gState.entityCleanupLevel = nullptr;
        LogInfo("Entity cleanup completed: destroyed=%d.", gState.entityCleanupDestroyed);
        RequestReadCacheRefresh(ReadRuntime | ReadActor);
    }
}

GameTaskResult QueueDestroyAllEntityActors(SDK::UWorld* world) {
    if (!world) return Fail("active_game_world_not_ready");
    EnsureEntityActorIndexWorld(world);
    // Prime only one bounded index slice before taking the snapshot.  This
    // makes a cold first press act on actors that were already present without
    // turning the input callback into a full-world scan.
    PumpEntityActorIndex(world);
    const auto snapshot = gState.entityActorIndex.Snapshot();
    if (!gState.entityCleanupPending || gState.entityCleanupWorld != world ||
        gState.entityCleanupLevel != world->PersistentLevel) {
        gState.entityCleanupWorld = world;
        gState.entityCleanupLevel = world->PersistentLevel;
        gState.entityCleanupDestroyed = 0;
        gState.entityCleanupNeedsDiscovery = !gState.entityIndexReady ||
            EntityLevelShape(world) != gState.entityIndexLevelShape;
        gState.entityCleanupDiscoveryPassesRemaining = gState.entityCleanupNeedsDiscovery ? 2 : 0;
        if (gState.entityCleanupNeedsDiscovery) gState.entityIndexReady = false;
        gState.entityCleanupTargets = snapshot;
        gState.entityCleanupDeactivateTargets = gState.entityCleanupTargets;
        gState.entityCleanupLastDestroyAt = GetTickCount64();
        gState.entityCleanupPending = true;
        RequestReadCacheRefresh(ReadRuntime);
    } else {
        // A second release while the first job is draining is still a useful
        // request: merge actors indexed since the previous snapshot instead of
        // treating it as a no-op.  Pointer identity is sufficient here because
        // the indexed record also carries UE index/name/class lifetime guards.
        std::unordered_set<const void*> queued;
        queued.reserve(gState.entityCleanupTargets.size() + snapshot.size());
        for (const auto& target : gState.entityCleanupTargets) queued.insert(target.object);
        for (const auto& target : snapshot) {
            if (!queued.insert(target.object).second) continue;
            gState.entityCleanupTargets.push_back(target);
            gState.entityCleanupDeactivateTargets.push_back(target);
        }
        if (!gState.entityIndexReady) {
            gState.entityCleanupNeedsDiscovery = true;
            gState.entityCleanupDiscoveryPassesRemaining = std::max(
                gState.entityCleanupDiscoveryPassesRemaining, 2);
        }
    }
    // Remove visible interaction now; EndPlay runs on subsequent frames.
    PumpEntityCleanup(world);
    return Ok(std::string("\"queued\":true,\"cleanup_pending\":") +
        (gState.entityCleanupPending ? "true" : "false") + ",\"destroyed\":" +
        std::to_string(gState.entityCleanupDestroyed));
}


void ReconcileSeparatedEspDepth(SDK::UWorld* world) {
    if (world) gState.espReconcilePending = true;
}

void PumpEspReconcile(SDK::UWorld* world) {
    const bool playersEnabled = gState.toggles["legacy.WBP_PlayerModels.Button_26"];
    const int playerStencil = std::clamp(gState.playerEspStencil, 1, 255);
    const int entityStencil = std::clamp(gState.entityEspColor + 1, 1, 255);
    const bool settingsChanged =
        gState.espScanPlayersEnabled != playersEnabled ||
        gState.espScanEntitiesEnabled != gState.entityEsp ||
        gState.espScanPlayerStencil != playerStencil ||
        gState.espScanEntityStencil != entityStencil;
    if (!gState.espScanActive || settingsChanged) {
        if (!gState.espReconcilePending && !settingsChanged) return;
        gState.espScanCursor = {};
        gState.espScanActive = true;
        gState.espReconcilePending = false;
        gState.espScanPlayersEnabled = playersEnabled;
        gState.espScanEntitiesEnabled = gState.entityEsp;
        gState.espScanPlayerStencil = playerStencil;
        gState.espScanEntityStencil = entityStencil;
    }
    const bool complete = PumpActorScan(gState.espScanCursor, world,
        [&](SDK::AActor* actor) {
            if (!native::IsLiveActor(actor, world)) return;
            for (SDK::UStruct* type = actor->Class; type; type = type->Super) {
                if (type->GetName() == "BPCharacter_Demo_C") {
                    SetCharacterMeshCustomDepth(actor, playersEnabled, playerStencil);
                    break;
                }
            }
            if (IsEntityActor(actor)) {
                SetActorCustomDepth(actor, gState.entityEsp, entityStencil);
            }
        });
    if (complete) {
        gState.espScanActive = false;
        gState.lastPlayerEspAt = MonotonicSeconds();
        gState.lastEntityEspAt = gState.lastPlayerEspAt;
        gState.lastEspReconcileAt = gState.lastPlayerEspAt;
    }
}

bool IsObjectClassNamed(const SDK::UObject* object, std::string_view name) {
    // A failed generated StaticClass() call rescans all GObjects on every call.
    // Event filtering only needs the hierarchy of the object already in hand.
    for (SDK::UStruct* type = object ? object->Class : nullptr; type; type = type->Super) {
        if (type->GetName() == name) return true;
    }
    return false;
}

void AddViolationMessage(const std::string& message) {
    if (message.empty()) return;
    if (!gState.violationMessages.empty() && gState.violationMessages.back() == message) return;
    gState.violationMessages.push_back(message);
    constexpr std::size_t kMaxViolationMessages = 256;
    if (gState.violationMessages.size() > kMaxViolationMessages) {
        gState.violationMessages.erase(
            gState.violationMessages.begin(),
            gState.violationMessages.begin() +
                static_cast<std::ptrdiff_t>(gState.violationMessages.size() - kMaxViolationMessages));
    }
    // Violation records are security/audit state, not transient UI state. Mark
    // the native snapshot dirty immediately so a kick followed by process exit
    // still leaves the record on disk.
    gState.persistentStateDirty = true;
    PersistNativeSettingsIfChanged(false);
    InvalidateMutableReadCaches();
}

std::string ViolationTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &time);
    std::ostringstream out;
    out << std::put_time(&local, "%Y-%m-%d %H:%M:%S");
    return out.str();
}

void AddViolationRecord(
    const std::string& playerName,
    const std::string& steamId,
    const std::string& violation) {
    const std::string safeName = playerName.empty() ? "UnknownPlayer" : playerName;
    const std::string safeSteamId = steamId.empty() ? "unknown_steam_id" : steamId;
    AddViolationMessage(
        ViolationTimestamp() + " | Player=" + safeName +
        " | SteamID=" + safeSteamId + " | Violation=" + violation);
}

void ClearViolationMessages() {
    if (gState.violationMessages.empty()) return;
    gState.violationMessages.clear();
    gState.persistentStateDirty = true;
    // Clearing is an explicit user action. Finish this small snapshot before
    // acknowledging success so an immediate game exit cannot resurrect logs.
    PersistNativeSettingsIfChanged(false, true);
    InvalidateMutableReadCaches();
}

SDK::UMaterialInterface* LoadEspMaterial() {
    constexpr const char* kEspMaterialPaths[] = {
        // Exact material used by WBP_PlayerModels.玩家透视按钮点击事件.
        "/Game/Mods/SEMOD_P/ESP/ESP2P_3.ESP2P_3",
        // V4 fallback requested by the author when the original mod asset is absent.
        "/Game/Mods/SEMODV4B_P/Materials/ESP.ESP",
        "/Game/Mods/SEMOD_P/ESP/ESP.ESP",
        "/Game/Mods/SEMOD_P/ESP/PlayerESP.PlayerESP",
    };
    if (IsAProtected(
            gState.espMaterial,
            SDK::UMaterialInterface::StaticClass())) {
        return gState.espMaterial;
    }
    gState.espMaterial = nullptr;
    gState.espMaterialPath.clear();
    for (const char* path : kEspMaterialPaths) {
        SDK::UObject* object = native::LoadObject(path);
        if (!IsAProtected(object, SDK::UMaterialInterface::StaticClass())) continue;
        gState.espMaterial = static_cast<SDK::UMaterialInterface*>(object);
        gState.espMaterialPath = path;
        LogInfo("Native ESP material loaded: %s", path);
        return gState.espMaterial;
    }
    gState.espMaterial = nullptr;
    gState.espMaterialPath.clear();
    return nullptr;
}

SDK::APostProcessVolume* EnsureEspPostProcess(SDK::UWorld* world) {
    if (!world) return nullptr;
    if (native::IsLiveActor(gState.espPostProcessVolume, world)) {
        gState.espPostProcessVolume->bEnabled = true;
        gState.espPostProcessVolume->BlendWeight = 1.0f;
        return gState.espPostProcessVolume;
    }
    gState.espPostProcessVolume = nullptr;
    // Player and entity ESP use one shared post-process volume. Reuse an
    // existing unbound volume from the current world before attempting to
    // create anything. Destroying unrelated volumes here breaks the game's
    // post-processing chain and was the reason entity ESP disappeared after
    // enabling it while player ESP was already active.
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || !actor->IsA(SDK::APostProcessVolume::StaticClass())) continue;
        auto* volume = static_cast<SDK::APostProcessVolume*>(actor);
        if (volume->bUnbound && volume->Settings.WeightedBlendables.Array.Num() > 0) {
            volume->bEnabled = true;
            volume->BlendWeight = 1.0f;
            gState.espPostProcessVolume = volume;
            return volume;
        }
    }

    SDK::UMaterialInterface* material = LoadEspMaterial();
    if (!material) {
        LogWarning("Native ESP post-process material not found; custom depth remains enabled without outline material");
        return nullptr;
    }

    gState.espMaterialInstance = SDK::UKismetMaterialLibrary::CreateDynamicMaterialInstance(
        world, material, SDK::FName{}, SDK::EMIDCreationFlags::None);
    SDK::UObject* blendObject = gState.espMaterialInstance
        ? static_cast<SDK::UObject*>(gState.espMaterialInstance)
        : static_cast<SDK::UObject*>(material);

    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        SDK::FVector{0,0,0}, SDK::FRotator{0,0,0}, SDK::FVector{1,1,1});
    SDK::AActor* deferred = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
        world,
        SDK::APostProcessVolume::StaticClass(),
        transform,
        SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn,
        nullptr);
    if (!deferred) return nullptr;
    SDK::AActor* spawned = SDK::UGameplayStatics::FinishSpawningActor(deferred, transform);
    if (!spawned || !spawned->IsA(SDK::APostProcessVolume::StaticClass())) return nullptr;
    auto* volume = static_cast<SDK::APostProcessVolume*>(spawned);
    volume->bUnbound = true;
    volume->bEnabled = true;
    volume->Priority = 424444.0f;
    volume->BlendRadius = 0.0f;
    volume->BlendWeight = 1.0f;
    SDK::FWeightedBlendable blendable{};
    blendable.Weight = 1.0f;
    blendable.Object = blendObject;
    volume->Settings.WeightedBlendables.Array.Add(blendable);
    gState.espPostProcessVolume = volume;
    return volume;
}

void UpdateEspPostProcess(SDK::UWorld* world) {
    const bool enabled = gState.entityEsp || gState.toggles["legacy.WBP_PlayerModels.Button_26"];
    if (enabled) {
        (void)EnsureEspPostProcess(world);
    } else if (native::IsLiveActor(gState.espPostProcessVolume, world)) {
        gState.espPostProcessVolume->BlendWeight = 0.0f;
        gState.espPostProcessVolume->bEnabled = false;
    }
}

void ApplyChatComponentVisibilityProtected(
    SDK::UChatComponent_C* chat,
    bool visible) noexcept {
    __try {
        if (!IsAProtected(chat, SDK::UChatComponent_C::StaticClass())) return;
        const bool changed = chat->ShowChat != visible;
        chat->ShowChat = visible;
        if (changed) {
            // Let the authored ChatComponent graph choose the exact Slate
            // visibility of WB_Chat and its children. Directly forcing any
            // full-screen chat widget from the DLL can create a transparent
            // hit-test layer above W_Lobby_PlayerList.
            chat->ToggleChatBox(visible);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogWarning("Chat visibility update raised SEH 0x%08lX",
            static_cast<unsigned long>(GetExceptionCode()));
    }
}

int SetChatVisibility(SDK::UWorld* world, bool visible) {
    if (!world) return 0;
    int changed = 0;
    for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
        if (!controller) continue;
        SDK::UActorComponent* component = controller->GetComponentByClass(
            SDK::TSubclassOf<SDK::UActorComponent>(
                SDK::UChatComponent_C::StaticClass()));
        if (!IsAProtected(component, SDK::UChatComponent_C::StaticClass())) {
            continue;
        }
        ApplyChatComponentVisibilityProtected(
            static_cast<SDK::UChatComponent_C*>(component), visible);
        ++changed;
    }
    return changed;
}


std::vector<SDK::UUserWidget*> FindWidgetsByClassName(
    SDK::UWorld* world,
    const char* className,
    bool topLevelOnly = false) {
    std::vector<SDK::UUserWidget*> result;
    if (!world || !className || !*className) return result;
    SDK::UClass* widgetClass = SDK::UObject::FindClassFast(className);
    if (!widgetClass) return result;
    SDK::TArray<SDK::UUserWidget*> widgets;
    SDK::UWidgetBlueprintLibrary::GetAllWidgetsOfClass(
        world,
        &widgets,
        SDK::TSubclassOf<SDK::UUserWidget>(widgetClass),
        topLevelOnly);
    result.reserve(static_cast<std::size_t>(std::max(0, widgets.Num())));
    for (int i = 0; i < widgets.Num(); ++i) {
        if (widgets.IsValidIndex(i) && widgets[i]) result.push_back(widgets[i]);
    }
    return result;
}

// Deliberately no native lobby-widget recovery helper. The previous repair
// path called authored ToggleEnabled/SetIsEnabled functions after Python
// connected and could leave UI_Menu_Lobby's parent state machine in a stale
// state. The DLL now never touches the lobby widget tree.

std::string TrimAsciiWhitespace(std::string value) {
    auto isSpace = [](unsigned char ch) { return std::isspace(ch) != 0; };
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

std::string ExtractEosProductUserId(const std::string& raw) {
    // EOS_ProductUserId_ToString is a 32-character hexadecimal value. The
    // AdvancedSessions UniqueNetId can be a composite account|product string,
    // so prefer the LAST 32-hex token (the product id is normally the suffix).
    std::string candidate;
    std::size_t index = 0;
    while (index < raw.size()) {
        while (index < raw.size() &&
               !std::isxdigit(static_cast<unsigned char>(raw[index]))) {
            ++index;
        }
        const std::size_t begin = index;
        while (index < raw.size() &&
               std::isxdigit(static_cast<unsigned char>(raw[index]))) {
            ++index;
        }
        if (index - begin == 32) candidate = raw.substr(begin, 32);
    }
    return candidate;
}

std::string CurrentSessionStringSetting(
    const SDK::TArray<SDK::FSessionPropertyKeyPair>& settings,
    std::initializer_list<const char*> keys) {
    for (const char* key : keys) {
        SDK::ESessionSettingSearchResult found =
            SDK::ESessionSettingSearchResult::NotFound;
        SDK::FString value;
        SDK::UAdvancedSessionsLibrary::GetSessionPropertyString(
            settings, FNameFromUtf8(key), &found, &value);
        if (found == SDK::ESessionSettingSearchResult::Found) {
            std::string text = TrimAsciiWhitespace(value.ToString());
            if (!text.empty()) return text;
        }
    }
    return {};
}

std::optional<std::int32_t> CurrentSessionIntSetting(
    const SDK::TArray<SDK::FSessionPropertyKeyPair>& settings,
    std::initializer_list<const char*> keys) {
    for (const char* key : keys) {
        SDK::ESessionSettingSearchResult found =
            SDK::ESessionSettingSearchResult::NotFound;
        int value = 0;
        SDK::UAdvancedSessionsLibrary::GetSessionPropertyInt(
            settings, FNameFromUtf8(key), &found, &value);
        if (found == SDK::ESessionSettingSearchResult::Found) {
            return static_cast<std::int32_t>(value);
        }
    }
    return std::nullopt;
}

bool CaptureCurrentGameLobbyMapping(
    SDK::UWorld* world,
    eos_lobby::GameLobbyMapping* output) {
    if (!world || !output) return false;

    eos_lobby::GameLobbyMapping mapping;
    SDK::FString currentSession;
    SDK::UAdvancedSessionsLibrary::GetCurrentSessionID_AsString(
        world, &currentSession);
    const std::string frameworkSessionId =
        TrimAsciiWhitespace(currentSession.ToString());
    mapping.sessionId = frameworkSessionId;

    int numConnections = 0;
    int numPrivateConnections = 0;
    bool isLan = false;
    bool isDedicated = false;
    bool allowInvites = false;
    bool allowJoinInProgress = false;
    bool antiCheat = false;
    int buildUniqueId = 0;
    SDK::TArray<SDK::FSessionPropertyKeyPair> extraSettings;
    SDK::EBlueprintResultSwitch settingsResult =
        SDK::EBlueprintResultSwitch::OnFailure;
    SDK::UAdvancedSessionsLibrary::GetSessionSettings(
        world,
        &numConnections,
        &numPrivateConnections,
        &isLan,
        &isDedicated,
        &allowInvites,
        &allowJoinInProgress,
        &antiCheat,
        &buildUniqueId,
        &extraSettings,
        &settingsResult);

    if (settingsResult == SDK::EBlueprintResultSwitch::OnSuccess) {
        // GetCurrentSessionID_AsString is the engine-facing named-session ID.
        // ETB/OSS EOS can additionally publish the real backend lobby/session
        // identity through session settings.  Prefer that value when present;
        // this is the identity every SEMOD auxiliary lobby must alias.
        const std::string backendSessionId = CurrentSessionStringSetting(
            extraSettings,
            {"EOSSESSIONID", "EosSessionId", "BASESESSIONID", "BaseSessionId",
             "LOBBYID", "LobbyId", "SESSIONID", "SessionId"});
        if (!backendSessionId.empty()) mapping.sessionId = backendSessionId;

        const std::string ownerRaw = CurrentSessionStringSetting(extraSettings,
            {"OWNINGUSERID", "OwningUserId", "OWNERID", "OwnerID",
             "HOSTUSERID", "HostUserId", "PRODUCTUSERID", "ProductUserId",
             "HOSTPUID", "HostPuid", "PUID"});
        mapping.ownerProductUserId = ExtractEosProductUserId(ownerRaw);
        mapping.ownerName = CurrentSessionStringSetting(extraSettings,
            {"OWNINGUSERNAME", "OwningUserName", "OWNERNAME", "OwnerName", "HOSTNAME", "HostName"});
        mapping.address = CurrentSessionStringSetting(extraSettings,
            {"ADDRESS", "Address", "CONNECTSTRING", "ConnectString", "CONNECTION", "Connection"});
        mapping.platform = CurrentSessionStringSetting(extraSettings,
            {"PLATFORM", "Platform"});
        mapping.baseSessionType = CurrentSessionStringSetting(extraSettings,
            {"BASESESSIONTYPE", "BaseSessionType"});
        mapping.sessionTemplateName = CurrentSessionStringSetting(extraSettings,
            {"SESSIONTEMPLATENAME", "SessionTemplateName"});
        if (const auto build = CurrentSessionIntSetting(extraSettings,
                {"BUILDUNIQUEID", "BuildUniqueId", "BUILDID", "BuildID"})) {
            mapping.buildId = *build;
        } else {
            mapping.buildId = static_cast<std::int32_t>(buildUniqueId);
        }

        // Some EOS OSS builds expose the actual host only through the connect
        // string. Recover the ProductUserId before falling back to the local
        // controller identity.
        if (mapping.ownerProductUserId.empty()) {
            mapping.ownerProductUserId = ExtractEosProductUserId(mapping.address);
        }
    } else {
        mapping.buildId = static_cast<std::int32_t>(buildUniqueId);
    }

    SDK::APlayerController* localController =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (localController) {
        if (mapping.ownerProductUserId.empty()) {
            SDK::FBPUniqueNetId uniqueId{};
            SDK::UAdvancedSessionsLibrary::GetUniqueNetID(localController, &uniqueId);
            SDK::FString uniqueText;
            SDK::UAdvancedSessionsLibrary::UniqueNetIdToString(uniqueId, &uniqueText);
            mapping.ownerProductUserId =
                ExtractEosProductUserId(uniqueText.ToString());
        }
        if (mapping.ownerName.empty()) {
            SDK::FString playerName;
            SDK::UAdvancedSessionsLibrary::GetPlayerName(localController, &playerName);
            mapping.ownerName = TrimAsciiWhitespace(playerName.ToString());
        }
    }

    // Last-resort PUID extraction: some EOS configurations expose a Product
    // User ID as the session identity itself.  Do not fabricate an ID; only
    // accept the strict 32-hex token understood by ExtractEosProductUserId.
    if (mapping.ownerProductUserId.empty()) {
        mapping.ownerProductUserId = ExtractEosProductUserId(mapping.sessionId);
    }

    if (mapping.sessionId.empty()) return false;
    if (mapping.platform.empty()) mapping.platform = "Windows";
    if (mapping.baseSessionType.empty()) mapping.baseSessionType = "EOS";
    if (mapping.sessionTemplateName.empty()) mapping.sessionTemplateName = "GameSession";

    // Joining the real ETB host is PUID based.  Always publish the exact URL
    // used by the working join path so every auxiliary lobby resolves to the
    // same game-owned GameNetDriver endpoint instead of its DeviceID owner.
    if (!mapping.ownerProductUserId.empty()) {
        mapping.address = "EOS:" + mapping.ownerProductUserId + ":GameNetDriver:26";
    }

    *output = std::move(mapping);
    return true;
}

std::string FoldAsciiCase(std::string value) {
    for (char& ch : value) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte < 0x80) ch = static_cast<char>(std::tolower(byte));
    }
    return value;
}

std::string ChatMessageSteamId(const SDK::FS_ChatMessage& message) {
    SDK::FString value;
    SDK::UAdvancedSessionsLibrary::UniqueNetIdToString(
        message.UniqueNetId_8_1B76099E4F752A2643030CB3F2A99FF6,
        &value);
    return TrimAsciiWhitespace(value.ToString());
}

bool ChatMessageMatchesBlacklist(const SDK::FS_ChatMessage& message) {
    const std::string senderSteamId = ChatMessageSteamId(message);
    return !senderSteamId.empty() &&
        std::find(gState.blacklistSteamIds.begin(),
                  gState.blacklistSteamIds.end(), senderSteamId) !=
            gState.blacklistSteamIds.end();
}

bool SubmitChatMessageNative(
    SDK::UWorld* world,
    const native::PlayerHandle& local,
    const std::string& sender,
    const std::string& message) {
    if (!world || !local.controller) return false;
    auto widgets = FindWidgetsByClassName(world, "WB_Chat_C", false);
    if (widgets.empty() || !widgets.front()->IsA(SDK::UWB_Chat_C::StaticClass())) {
        return false;
    }
    SDK::FS_ChatMessage chat{};
    chat.ChatSender_4_C7B4E1F24DE31402E441579224BD4102 = FStringFromUtf8(sender);
    chat.ChatMessage_5_75BB7DC5474425DE927E53B8D831BEA3 = FStringFromUtf8(message);
    SDK::UAdvancedSessionsLibrary::GetUniqueNetID(
        local.controller,
        &chat.UniqueNetId_8_1B76099E4F752A2643030CB3F2A99FF6);
    static_cast<SDK::UWB_Chat_C*>(widgets.front())->Submit_Chat_Message(chat);
    return true;
}

int RemoveWidgetsByClassName(SDK::UWorld* world, const char* className) {
    auto widgets = FindWidgetsByClassName(world, className, false);
    for (SDK::UUserWidget* widget : widgets) {
        if (widget) widget->RemoveFromParent();
    }
    return static_cast<int>(widgets.size());
}

bool CopyUtf8ToClipboard(const std::string& value) {
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    const int wideCount = MultiByteToWideChar(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    if (wideCount < 0) {
        CloseClipboard();
        return false;
    }
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE,
        static_cast<SIZE_T>(wideCount + 1) * sizeof(wchar_t));
    if (!memory) {
        CloseClipboard();
        return false;
    }
    auto* target = static_cast<wchar_t*>(GlobalLock(memory));
    if (!target) {
        GlobalFree(memory);
        CloseClipboard();
        return false;
    }
    MultiByteToWideChar(
        CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), target, wideCount);
    target[wideCount] = L'\0';
    GlobalUnlock(memory);
    if (!SetClipboardData(CF_UNICODETEXT, memory)) {
        GlobalFree(memory);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

void ExecuteSetNameConsole(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    const std::string& name) {
    if (!world || !controller) return;
    SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
        world, FStringFromUtf8("setname " + name), controller);
}

native::PlayerHandle V3GameplayPlayerHandle(
    SDK::UWorld* world,
    int index) {
    native::PlayerHandle result{};
    result.index = index;
    result.controller = SDK::UGameplayStatics::GetPlayerController(world, index);
    result.pawn = SDK::UGameplayStatics::GetPlayerPawn(world, index);
    result.state = result.controller ? result.controller->PlayerState
                                     : (result.pawn ? result.pawn->PlayerState : nullptr);
    result.local = index == 0;
    return result;
}

void SetPlayerNameNative(
    SDK::UWorld* world,
    native::PlayerHandle& player,
    const std::string& name) {
    if (!world || !player.controller || name.empty()) return;
    // WBP_PlayerAtt.Button_18 executes `setname <text>` on the selected
    // controller and then calls AdvancedSessions.SetPlayerName.  Keep both
    // calls: the console path updates the owned controller immediately while
    // SetPlayerName preserves the original replicated PlayerState behavior.
    ExecuteSetNameConsole(world, player.controller, name);
    SDK::UAdvancedSessionsLibrary::SetPlayerName(
        player.controller, FStringFromUtf8(name));
}

void ApplyClientAuthoritativeMovement(SDK::UWorld* world, bool enabled) {
    if (!world) return;
    // Exact WBP_PlayerAtt.允许加速执行 graph: enumerate
    // BPCharacter_Demo_C, update both CharacterMovement flags, then
    // ForceNetUpdate the character.
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
        auto* character = static_cast<SDK::ABPCharacter_Demo_C*>(actor);
        SDK::UCharacterMovementComponent* movement = character->CharacterMovement;
        if (!movement) continue;
        movement->bIgnoreClientMovementErrorChecksAndCorrection = enabled;
        movement->bServerAcceptClientAuthoritativePosition = enabled;
        character->ForceNetUpdate();
    }
}

SDK::FLinearColor RandomPlayerLabelColor() {
    // Exact WBP_Playername.OnInitialized graph: RandomFloatInRange(0,360),
    // then HSVToRGB(H,1,1,1). The generated colour belongs to one tracker and
    // remains stable until that tracker is destroyed.
    const float hue = SDK::UKismetMathLibrary::RandomFloatInRange(0.0f, 360.0f);
    return SDK::UKismetMathLibrary::HSVToRGB(hue, 1.0f, 1.0f, 1.0f);
}

constexpr const char* kPlayerNameShellClass =
    "/Game/Mods/SEMOD_P/PlayerNameShow/Playernameshow.Playernameshow_C";
constexpr const char* kPlayerNameWidgetClass =
    "/Game/Mods/SEMOD_P/PlayerNameShow/WBP_Playername.WBP_Playername_C";
constexpr const char* kPlayerInventoryShellClass =
    "/Game/Mods/SEMOD_P/PlayerInvshow/Playerinvscard.Playerinvscard_C";
constexpr const char* kPlayerInventoryWidgetClass =
    "/Game/Mods/SEMOD_P/PlayerInvshow/PlayerInvshow.PlayerInvshow_C";
constexpr const char* kPlayerStartShellClass =
    "/Game/Mods/SEMOD_P/PlayerStartShow/Playerstartshow.Playerstartshow_C";
constexpr const char* kPlayerStartWidgetClass =
    "/Game/Mods/SEMOD_P/PlayerStartShow/WBP_PlayerStartShow.WBP_PlayerStartShow_C";

SDK::FName PropertyName(const char* value) {
    return SDK::UKismetStringLibrary::Conv_StringToName(
        FStringFromUtf8(value ? value : ""));
}

enum class NativeDisplayShellKind : std::uint8_t {
    None = 0,
    PlayerName,
    PlayerInventory,
    PlayerStart,
};

NativeDisplayShellKind ResolveNativeDisplayShellKind(
    const SDK::UObject* object) {
    if (!object || !object->Class) return NativeDisplayShellKind::None;

    // ReceiveTick is one of the busiest ProcessEvent names in the game. Never
    // allocate Class->GetName() or hash an unordered_map on every actor Tick.
    // A tiny direct-mapped thread-local cache turns the steady-state path into
    // one pointer comparison and one array access.
    struct ShellClassCacheEntry final {
        SDK::UClass* type = nullptr;
        NativeDisplayShellKind kind = NativeDisplayShellKind::None;
    };
    thread_local std::array<ShellClassCacheEntry, 1024> cache{};
    const std::uintptr_t key =
        reinterpret_cast<std::uintptr_t>(object->Class);
    ShellClassCacheEntry& entry =
        cache[(key >> 4U) & (cache.size() - 1U)];
    if (entry.type == object->Class) return entry.kind;

    NativeDisplayShellKind kind = NativeDisplayShellKind::None;
    const std::string className = object->Class->GetName();
    if (className == "Playernameshow_C") {
        kind = NativeDisplayShellKind::PlayerName;
    } else if (className == "Playerinvscard_C") {
        kind = NativeDisplayShellKind::PlayerInventory;
    } else if (className == "Playerstartshow_C") {
        kind = NativeDisplayShellKind::PlayerStart;
    }
    entry.type = object->Class;
    entry.kind = kind;
    return kind;
}

bool IsNativeDisplayShellClass(const SDK::UObject* object) {
    return ResolveNativeDisplayShellKind(object) !=
        NativeDisplayShellKind::None;
}

bool IsDisplayShellFeatureEnabled(const SDK::UObject* object) {
    switch (ResolveNativeDisplayShellKind(object)) {
        case NativeDisplayShellKind::PlayerName:
            return gState.toggles["legacy.WBP_PlayerModels.Button_37"];
        case NativeDisplayShellKind::PlayerInventory:
            return gState.toggles["legacy.WBP_PlayerModels.Button_111"];
        case NativeDisplayShellKind::PlayerStart:
            return gState.toggles["legacy.WBP_PlayerStart.Button_63"];
        default:
            return false;
    }
}

SDK::UWidgetComponent* ResolveShellWidgetComponent(SDK::AActor* shell) {
    SDK::UObject* raw = nullptr;
    if (!shell || !native::GetObjectProperty(shell, "Widget", &raw) || !raw ||
        !raw->IsA(SDK::UWidgetComponent::StaticClass())) {
        return nullptr;
    }
    return static_cast<SDK::UWidgetComponent*>(raw);
}

SDK::UUserWidget* EnsureShellWidget(
    SDK::UWorld* world,
    SDK::UWidgetComponent* component,
    const char* widgetClassPath) {
    if (!world || !component || !widgetClassPath) return nullptr;
    SDK::UUserWidget* widget = component->GetUserWidgetObject();
    if (widget) return widget;

    SDK::UClass* widgetClass = native::LoadClass(widgetClassPath);
    if (!widgetClass || !widgetClass->IsSubclassOf(SDK::UUserWidget::StaticClass())) {
        return nullptr;
    }
    widget = SDK::UWidgetBlueprintLibrary::Create(
        world,
        SDK::TSubclassOf<SDK::UUserWidget>(widgetClass),
        SDK::UGameplayStatics::GetPlayerController(world, 0));
    if (widget) component->SetWidget(widget);
    return widget;
}

RuntimeState::NativeWidgetTracker SpawnNativeWidgetTracker(
    SDK::UWorld* world,
    const char* shellClassPath,
    const char* widgetClassPath,
    int id,
    const SDK::FVector2D& drawSize,
    const SDK::FVector& relativeScale) {
    RuntimeState::NativeWidgetTracker tracker{};
    if (!world) return tracker;

    tracker.shell = native::SpawnActor(
        world, shellClassPath, SDK::FVector{}, SDK::FRotator{},
        SDK::FVector{1.0f, 1.0f, 1.0f}, nullptr);
    if (!tracker.shell) return tracker;

    tracker.shell->SetActorTickEnabled(false);
    tracker.shell->SetActorEnableCollision(false);
    native::SetIntProperty(tracker.shell, "ID", id);

    tracker.component = ResolveShellWidgetComponent(tracker.shell);
    if (!tracker.component) {
        tracker.shell->K2_DestroyActor();
        tracker.shell = nullptr;
        return tracker;
    }

    tracker.component->SetWidgetSpace(SDK::EWidgetSpace::World);
    tracker.component->SetDrawSize(drawSize);
    tracker.component->SetRelativeScale3D(relativeScale);
    tracker.component->SetWindowFocusable(false);
    tracker.component->SetTickWhenOffscreen(true);
    tracker.component->SetCollisionEnabled(SDK::ECollisionEnabled::NoCollision);
    tracker.widget = EnsureShellWidget(world, tracker.component, widgetClassPath);
    if (!tracker.widget) {
        tracker.shell->K2_DestroyActor();
        tracker = {};
        return tracker;
    }
    return tracker;
}

template <typename Key>
void DestroyWidgetTrackerMap(
    SDK::UWorld* world,
    std::unordered_map<Key, RuntimeState::NativeWidgetTracker>& trackers) {
    for (auto& [key, tracker] : trackers) {
        (void)key;
        if (native::IsLiveActor(tracker.shell, world)) tracker.shell->K2_DestroyActor();
    }
    trackers.clear();
}

void SetWidgetString(SDK::UObject* widget, const char* property, const std::string& value) {
    if (!widget) return;
    SDK::UKismetSystemLibrary::SetStringPropertyByName(
        widget, PropertyName(property), FStringFromUtf8(value));
}

void SetWidgetInt(SDK::UObject* widget, const char* property, int value) {
    if (!widget) return;
    SDK::UKismetSystemLibrary::SetIntPropertyByName(
        widget, PropertyName(property), value);
}

void SetWidgetObject(SDK::UObject* widget, const char* property, SDK::UObject* value) {
    if (!widget) return;
    SDK::UKismetSystemLibrary::SetObjectPropertyByName(
        widget, PropertyName(property), value);
}

void SetWidgetLinearColor(
    SDK::UObject* widget,
    const char* property,
    const SDK::FLinearColor& value) {
    if (!widget) return;
    SDK::UKismetSystemLibrary::SetLinearColorPropertyByName(
        widget, PropertyName(property), value);
}

SDK::FRotator TrackerFacingRotation(SDK::UWorld* world) {
    SDK::APawn* localPawn = world
        ? SDK::UGameplayStatics::GetPlayerPawn(world, 0)
        : nullptr;
    if (!localPawn) return SDK::FRotator{0.0f, 0.0f, 0.0f};
    const SDK::FRotator playerRotation = localPawn->K2_GetActorRotation();
    // Playernameshow_C and Playerstartshow_C both MakeRotator(0,
    // GetPlayerPawn(0).Yaw - 180, 0) every Tick.
    return SDK::FRotator{0.0f, playerRotation.Yaw - 180.0f, 0.0f};
}

struct V3DisplayPlayer final {
    int index = -1;
    SDK::APlayerController* controller = nullptr;
    SDK::ABPCharacter_Demo_C* demo = nullptr;
    std::string name;
};

std::vector<V3DisplayPlayer> V3DisplayPlayers(SDK::UWorld* world) {
    std::vector<V3DisplayPlayer> result;
    if (!world) return result;

    // User-requested optimization of the old fixed 0..35 tracker pool:
    // host count follows PlayerController count, client count follows the
    // GetAllActorsOfClass(BPCharacter_Demo_C) array. The per-index target and
    // name paths remain exactly the Playernameshow Blueprint branches.
    if (SDK::UKismetSystemLibrary::IsServer(world)) {
        const auto controllers = V3PlayerControllers(world);
        result.reserve(controllers.size());
        for (std::size_t i = 0; i < controllers.size(); ++i) {
            SDK::APlayerController* controller = controllers[i];
            SDK::APawn* pawn = controller ? controller->K2_GetPawn() : nullptr;
            auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
                : nullptr;
            result.push_back({
                static_cast<int>(i),
                controller,
                demo,
                V3PlayerStateGetPlayerName(controller ? controller->PlayerState : nullptr)});
        }
        return result;
    }

    const auto demos = V3DemoCharacters(world);
    result.reserve(demos.size());
    for (std::size_t i = 0; i < demos.size(); ++i) {
        SDK::ABPCharacter_Demo_C* demo = demos[i];
        result.push_back({
            static_cast<int>(i),
            demo && demo->Controller &&
                    demo->Controller->IsA(SDK::APlayerController::StaticClass())
                ? static_cast<SDK::APlayerController*>(demo->Controller)
                : nullptr,
            demo,
            V3PlayerStateGetPlayerName(demo)});
    }
    return result;
}

void MaintainPlayerNameLabels(SDK::UWorld* world) {
    const bool enabled = gState.toggles["legacy.WBP_PlayerModels.Button_37"];
    if (!enabled) {
        DestroyWidgetTrackerMap(world, gState.playerNameLabels);
        return;
    }

    const auto callSequence = gNativeCallFailureSequence;
    const auto displayPlayers = V3DisplayPlayers(world);
    if (gNativeCallFailureSequence != callSequence) return;
    const SDK::FRotator rotation = TrackerFacingRotation(world);
    std::unordered_set<int> liveIds;
    for (const V3DisplayPlayer& player : displayPlayers) {
        const int id = player.index;
        liveIds.insert(id);

        auto [it, inserted] = gState.playerNameLabels.try_emplace(id);
        RuntimeState::NativeWidgetTracker& tracker = it->second;
        if (!native::IsLiveActor(tracker.shell, world)) {
            tracker = SpawnNativeWidgetTracker(
                world, kPlayerNameShellClass, kPlayerNameWidgetClass, id,
                SDK::FVector2D{3000.0f, 300.0f},
                SDK::FVector{0.1f, 0.1f, 0.1f});
            if (!tracker.shell) continue;
            tracker.color = RandomPlayerLabelColor();
            native::SetObjectProperty(tracker.shell, "NameWidget", tracker.widget);
            SetWidgetLinearColor(tracker.widget, "colour", tracker.color);
        }

        // The tracker count follows the authored server/client array even
        // while one entry temporarily has no pawn. Match the Blueprint by
        // retaining the visual shell at its previous transform until the pawn
        // becomes valid again or the array count shrinks.
        tracker.followTarget = player.demo;
        tracker.followHeight = 120.0f;
        if (!player.demo) continue;

        SDK::FVector location = player.demo->K2_GetActorLocation();
        location.Z += 120.0f;
        tracker.shell->K2_SetActorLocationAndRotation(
            location, rotation, false, nullptr, true);
        SetWidgetString(tracker.widget, "playernameshow", player.name);
        SetWidgetLinearColor(tracker.widget, "colour", tracker.color);
        if (tracker.component) tracker.component->RequestRedraw();
    }

    for (auto it = gState.playerNameLabels.begin();
         it != gState.playerNameLabels.end();) {
        if (!liveIds.contains(it->first)) {
            if (native::IsLiveActor(it->second.shell, world)) {
                it->second.shell->K2_DestroyActor();
            }
            it = gState.playerNameLabels.erase(it);
        } else {
            ++it;
        }
    }
}

void MaintainPlayerStartLabels(SDK::UWorld* world) {
    const bool enabled = gState.toggles["legacy.WBP_PlayerStart.Button_63"];
    if (!enabled) {
        DestroyWidgetTrackerMap(world, gState.playerStartLabels);
        return;
    }

    // Spawn points are map-owned and fixed for the current level. Their
    // visual count follows the PlayerStart array, not the changing player list.
    SDK::TArray<SDK::AActor*> starts;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::APlayerStart::StaticClass()),
        &starts);

    const SDK::FRotator rotation = TrackerFacingRotation(world);
    std::unordered_set<int> liveIds;
    const std::size_t startCount = static_cast<std::size_t>(std::max(0, starts.Num()));
    for (std::size_t i = 0; i < startCount; ++i) {
        const int id = static_cast<int>(i);
        liveIds.insert(id);

        auto [it, inserted] = gState.playerStartLabels.try_emplace(id);
        RuntimeState::NativeWidgetTracker& tracker = it->second;
        if (!native::IsLiveActor(tracker.shell, world)) {
            tracker = SpawnNativeWidgetTracker(
                world, kPlayerStartShellClass, kPlayerStartWidgetClass, id,
                SDK::FVector2D{300.0f, 50.0f},
                SDK::FVector{1.0f, 1.0f, 1.0f});
            if (!tracker.shell) continue;
            SetWidgetInt(tracker.widget, "Playerid", id);
        }

        if (!starts.IsValidIndex(id) || !starts[id] ||
            !starts[id]->IsA(SDK::APlayerStart::StaticClass())) {
            continue;
        }
        SDK::AActor* startActor = starts[id];
        tracker.followTarget = startActor;
        tracker.followHeight = 0.0f;
        tracker.shell->K2_SetActorLocationAndRotation(
            startActor->K2_GetActorLocation(), rotation, false, nullptr, true);
        SetWidgetInt(tracker.widget, "Playerid", id);
        if (tracker.component) tracker.component->RequestRedraw();
    }

    for (auto it = gState.playerStartLabels.begin();
         it != gState.playerStartLabels.end();) {
        if (!liveIds.contains(it->first)) {
            if (native::IsLiveActor(it->second.shell, world)) {
                it->second.shell->K2_DestroyActor();
            }
            it = gState.playerStartLabels.erase(it);
        } else {
            ++it;
        }
    }
}

bool ActorCardCrosshairTrace(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    SDK::FHitResult* outHit) {
    if (!world || !controller || !outHit) return false;
    *outHit = SDK::FHitResult{};
    SDK::APlayerCameraManager* camera = controller->PlayerCameraManager;
    if (!camera) return false;

    // UMG_XZACTOE.射线检测: viewport centre, camera location, 10,000
    // units, TraceTypeQuery1, TraceComplex=false, empty ignore array and
    // IgnoreSelf=true. The Blueprint ignores Deproject's return value.
    int viewportX = 0;
    int viewportY = 0;
    controller->GetViewportSize(&viewportX, &viewportY);
    SDK::FVector deprojectLocation{};
    SDK::FVector direction{};
    controller->DeprojectScreenPositionToWorld(
        static_cast<float>(viewportX) * 0.5f,
        static_cast<float>(viewportY) * 0.5f,
        &deprojectLocation,
        &direction);
    const SDK::FVector start = camera->GetCameraLocation();
    const SDK::FVector end{
        start.X + direction.X * 10000.0f,
        start.Y + direction.Y * 10000.0f,
        start.Z + direction.Z * 10000.0f};
    SDK::TArray<SDK::AActor*> ignoreActors;
    const SDK::FLinearColor red{1.0f, 0.0f, 0.0f, 1.0f};
    const SDK::FLinearColor green{0.0f, 1.0f, 0.0f, 1.0f};
    return SDK::UKismetSystemLibrary::LineTraceSingle(
        world,
        start,
        end,
        SDK::ETraceTypeQuery::TraceTypeQuery1,
        false,
        ignoreActors,
        SDK::EDrawDebugTrace::None,
        outHit,
        true,
        red,
        green,
        5.0f);
}

struct ActorCardClassification final {
    const char* category = "unknown";
    std::string_view localizedName = "未知Actor";
};

template <std::size_t N>
std::optional<std::string_view> FindActorCardName(
    const std::array<actor_card_catalog::ActorCardClassName, N>& entries,
    std::string_view className) {
    // Blueprint Array_Find returns the first exact UClass match. Preserve the
    // CDO order because the 303-object array intentionally contains duplicate
    // classes with different labels.
    for (const auto& entry : entries) {
        if (entry.className == className) return entry.label;
    }
    return std::nullopt;
}

ActorCardClassification ClassifyActorCardActor(const SDK::AActor* actor) {
    if (!actor || !actor->Class) return {};
    const std::string className = actor->Class->GetName();
    if (const auto label = FindActorCardName(actor_card_catalog::kEntities, className)) {
        return {"entity", *label};
    }
    if (const auto label = FindActorCardName(actor_card_catalog::kItems, className)) {
        return {"item", *label};
    }
    if (const auto label = FindActorCardName(actor_card_catalog::kObjects, className)) {
        return {"object", *label};
    }
    return {};
}

struct ActorClassPosition final {
    int index = -1;
    int lastIndex = -1;
};

ActorClassPosition FindActorClassPosition(SDK::UWorld* world, SDK::AActor* actor) {
    if (!world || !actor || !actor->Class) return {};
    SDK::TArray<SDK::AActor*> actors;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(actor->Class),
        &actors);
    ActorClassPosition result;
    result.lastIndex = actors.Num() - 1;
    for (int index = 0; index < actors.Num(); ++index) {
        if (actors[index] == actor) {
            result.index = index;
            break;
        }
    }
    return result;
}

bool IsSubclassOfByShortName(const SDK::UStruct* child, const char* baseShortName) {
    if (!child || !baseShortName || !*baseShortName) return false;
    for (const SDK::UStruct* type = child; type; type = type->Super) {
        if (type->GetName() == baseShortName) return true;
    }
    return false;
}

bool IsValidEquippableItemClass(SDK::UClass* itemClass) {
    if (!itemClass) return false;
    SDK::UClass* baseClass = SDK::ABP_Item_C::StaticClass();
    if (baseClass && itemClass->IsSubclassOf(baseClass)) return true;
    // Preserve SEMOD_EX's inheritance-name fallback. This matters when the
    // generated StaticClass lookup is temporarily unavailable while packages
    // are being rebound during map travel.
    return IsSubclassOfByShortName(itemClass, "BP_Item_C");
}

void KickPlayerNative(
    SDK::UWorld* world,
    native::PlayerHandle& player,
    const std::string& reason) {
    if (!player.controller) return;
    // BP_AntiCheat_Callback.TriggerCheatMsg calls MP_GameMode.KickPlayer
    // with the target PlayerState. Preserve that path when authority exists.
    if (world && world->AuthorityGameMode && player.state &&
        world->AuthorityGameMode->IsA(SDK::AMP_GameMode_C::StaticClass())) {
        static_cast<SDK::AMP_GameMode_C*>(world->AuthorityGameMode)->KickPlayer(player.state);
        return;
    }
    player.controller->ClientReturnToMainMenu(FStringFromUtf8(reason));
}

void BroadcastSubtitle(
    SDK::UWorld* world,
    const std::string& text,
    float durationSeconds) {
    if (!world || text.empty()) return;

    SDK::FHE_Subtitle subtitle{};
    subtitle.SubtitleText_6_6BCC1FAE4AA18AB3A2C109B289F03ECC =
        SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8(text));
    subtitle.SubtitleSound_7_F7B3336B46D26792EC7D11B38686BB07 = nullptr;
    subtitle.Soundis3D_29_AC97CC71400FF9784591338B5C6BC8B7 = false;
    subtitle.ModifyDuration_or_Sec_46_08FC403D464A20C6CBF55A82BF774C1F = durationSeconds;

    SDK::FHE_SubtitleSeq sequence{};
    sequence.AddSubtitle_55_08FC403D464A20C6CBF55A82BF774C1F.Add(subtitle);
    sequence._DelayBeforeStartSequenceSec_51_81E5F8174699CC734A4E6C803D4C9618 = 0.0f;

    // BP_AntiCheat_Callback.ALLMessageTitleSub uses GetAllActorsOfClass on
    // MP_PlayerController_C and calls HE_Subtitle on every controller.
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || !actor->IsA(SDK::AMP_PlayerController_C::StaticClass())) continue;
        static_cast<SDK::AMP_PlayerController_C*>(actor)->HE_Subtitle(sequence);
    }
}



void BroadcastSubtitleWithSound(
    SDK::UWorld* world,
    const std::string& text,
    float durationSeconds,
    SDK::USoundBase* sound) {
    if (!world || text.empty()) return;
    SDK::FHE_Subtitle subtitle{};
    subtitle.SubtitleText_6_6BCC1FAE4AA18AB3A2C109B289F03ECC =
        SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8(text));
    subtitle.SubtitleSound_7_F7B3336B46D26792EC7D11B38686BB07 = sound;
    subtitle.Soundis3D_29_AC97CC71400FF9784591338B5C6BC8B7 = false;
    subtitle.ModifyDuration_or_Sec_46_08FC403D464A20C6CBF55A82BF774C1F = durationSeconds;
    SDK::FHE_SubtitleSeq sequence{};
    sequence.AddSubtitle_55_08FC403D464A20C6CBF55A82BF774C1F.Add(subtitle);
    sequence._DelayBeforeStartSequenceSec_51_81E5F8174699CC734A4E6C803D4C9618 = 0.0f;
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || !actor->IsA(SDK::AMP_PlayerController_C::StaticClass())) continue;
        static_cast<SDK::AMP_PlayerController_C*>(actor)->HE_Subtitle(sequence);
    }
}

void SendSubtitleToController(
    SDK::APlayerController* controller,
    const std::string& text,
    float durationSeconds) {
    if (!controller || !controller->IsA(SDK::AMP_PlayerController_C::StaticClass()) || text.empty()) {
        return;
    }
    SDK::FHE_Subtitle subtitle{};
    subtitle.SubtitleText_6_6BCC1FAE4AA18AB3A2C109B289F03ECC =
        SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8(text));
    subtitle.SubtitleSound_7_F7B3336B46D26792EC7D11B38686BB07 = nullptr;
    subtitle.Soundis3D_29_AC97CC71400FF9784591338B5C6BC8B7 = false;
    subtitle.ModifyDuration_or_Sec_46_08FC403D464A20C6CBF55A82BF774C1F = durationSeconds;

    SDK::FHE_SubtitleSeq sequence{};
    sequence.AddSubtitle_55_08FC403D464A20C6CBF55A82BF774C1F.Add(subtitle);
    sequence._DelayBeforeStartSequenceSec_51_81E5F8174699CC734A4E6C803D4C9618 = 0.0f;
    static_cast<SDK::AMP_PlayerController_C*>(controller)->HE_Subtitle(sequence);
}

bool IsCostumeObjectProtected(SDK::UObject* object) noexcept {
    return IsUsableObjectInstanceProtected(
        object, SDK::UCostume::StaticClass());
}

const SDK::FText* CostumeDisplayNamePtrProtected(
    SDK::UObject* object) noexcept {
    __try {
        if (!IsUsableObjectInstanceProtected(
                object, SDK::UCostume::StaticClass())) {
            return nullptr;
        }
        return &static_cast<SDK::UCostume*>(object)->CostumeDisplayName;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool EnsureAssetRegistryReady(SDK::IAssetRegistry* registry) {
    if (!registry) return false;
    if (registry->IsLoadingAssets()) return false;
    return true;
}

SDK::IAssetRegistry* AssetRegistryFromScriptInterface(
    const SDK::TScriptInterface<SDK::IAssetRegistry>& registryRef) noexcept {
    // Dumper-8's generated IAssetRegistry wrappers implement AsUObject() as
    // reinterpret_cast<UObject*>(this). Therefore `this` must be the interface's
    // UObject, not FScriptInterface::InterfacePointer (which may point at an
    // adjusted native interface vtable). Using GetInterfaceRef() made every
    // AssetRegistry call target the wrong address on the shipping build and is
    // the reason the Costume ComboBox repeatedly returned an empty catalog.
    return reinterpret_cast<SDK::IAssetRegistry*>(registryRef.GetObjectRef());
}

bool GetRegistryAssetsByClassWithFallback(
    SDK::IAssetRegistry* registry,
    const char* className,
    bool searchSubClasses,
    bool* allAssetsFallbackAttempted,
    SDK::TArray<SDK::FAssetData>* assets) {
    if (!registry || !className || !*className || !assets) return false;
    const SDK::FName requestedClass =
        SDK::UKismetStringLibrary::Conv_StringToName(
            FStringFromUtf8(className));
    if (registry->GetAssetsByClass(
            requestedClass, assets, searchSubClasses) && assets->Num() > 0) {
        return true;
    }

    // Some packaged builds return an empty GetAssetsByClass result until the
    // first broad registry read, even though GetAllAssets is already ready.
    // Perform that fallback once per catalog, filter in native code, then keep
    // the resulting stable paths.  Repeating GetAllAssets every poll caused
    // the intermittent full-frame stalls reported by users.
    if (allAssetsFallbackAttempted && *allAssetsFallbackAttempted) {
        return assets->Num() > 0;
    }
    if (allAssetsFallbackAttempted) *allAssetsFallbackAttempted = true;

    SDK::TArray<SDK::FAssetData> allAssets;
    if (!registry->GetAllAssets(&allAssets, true)) return false;
    const std::string expected = className;
    for (int i = 0; i < allAssets.Num(); ++i) {
        if (!allAssets.IsValidIndex(i)) continue;
        std::string actual = allAssets[i].AssetClass.ToString();
        const std::size_t slash = actual.find_last_of("/.");
        if (slash != std::string::npos) actual.erase(0, slash + 1);
        if (actual == expected ||
            (expected == "BehaviorTree" && actual.find("BehaviorTree") != std::string::npos)) {
            assets->Add(allAssets[i]);
        }
    }
    return assets->Num() > 0;
}

template <typename TObject>
std::vector<TObject*> GetAllInstancesOf() {
    std::vector<TObject*> instances;
    SDK::UClass* targetClass = TObject::StaticClass();
    if (!targetClass) return instances;

    const int objectCount = GlobalObjectCountProtected();
    instances.reserve(64);
    for (int index = 0; index < objectCount; ++index) {
        SDK::UObject* object = GlobalObjectAtProtected(index);
        if (!IsUsableObjectInstanceProtected(object, targetClass)) continue;
        instances.push_back(static_cast<TObject*>(object));
    }
    return instances;
}

bool RefreshCostumeCatalog() {
    // User-specified native implementation:
    //     Costumes = GetAllInstancesOf<UCostume>();
    // No Blueprint scan, AssetRegistry query, subsystem fallback, selector
    // dependency or /Game/ path gate is involved.  Each visible row is aligned
    // with the exact UCostume pointer later passed to AssignCostumeRPC.
    struct Row final {
        std::string label;
        std::string path;
        SDK::UCostume* object = nullptr;
        int objectIndex = -1;
    };

    std::vector<Row> rows;
    std::unordered_set<std::uintptr_t> seenObjects;
    const std::vector<SDK::UCostume*> costumes =
        GetAllInstancesOf<SDK::UCostume>();
    rows.reserve(costumes.size());

    for (SDK::UCostume* costume : costumes) {
        if (!IsCostumeObjectProtected(costume)) continue;
        const auto identity = reinterpret_cast<std::uintptr_t>(costume);
        if (!seenObjects.insert(identity).second) continue;

        const SDK::FText* displayName = CostumeDisplayNamePtrProtected(costume);
        std::string label = displayName ? displayName->ToString() : std::string{};
        if (label.empty()) label = costume->GetName();
        if (label.empty()) label = "未命名皮肤";

        std::string path = CanonicalObjectAssetPath(costume);
        if (path.empty()) path = costume->GetFullName();
        rows.push_back({
            std::move(label),
            std::move(path),
            costume,
            costume->Index,
        });
    }

    if (rows.empty()) {
        gState.costumeDisplayNames.clear();
        gState.costumeObjects.clear();
        gState.costumeObjectPaths.clear();
        LogWarning("GetAllInstancesOf<UCostume>() returned no usable instances.");
        return false;
    }

    std::stable_sort(rows.begin(), rows.end(), [](const Row& left, const Row& right) {
        if (left.label != right.label) return left.label < right.label;
        if (left.path != right.path) return left.path < right.path;
        return left.objectIndex < right.objectIndex;
    });

    std::vector<std::string> displayNames;
    std::vector<SDK::UCostume*> objects;
    std::vector<std::string> objectPaths;
    displayNames.reserve(rows.size());
    objects.reserve(rows.size());
    objectPaths.reserve(rows.size());
    for (const Row& row : rows) {
        displayNames.push_back(row.label);
        objects.push_back(row.object);
        objectPaths.push_back(row.path);
    }

    gState.costumeDisplayNames.swap(displayNames);
    gState.costumeObjects.swap(objects);
    gState.costumeObjectPaths.swap(objectPaths);
    LogInfo("Costume instance catalog rebuilt: %zu entries.",
        gState.costumeObjects.size());
    return true;
}

bool RefreshBehaviorTreeCatalog() {
    SDK::TScriptInterface<SDK::IAssetRegistry> registryRef =
        SDK::UAssetRegistryHelpers::GetAssetRegistry();
    SDK::UObject* registryObject = registryRef.GetObjectRef();
    SDK::IAssetRegistry* registry = AssetRegistryFromScriptInterface(registryRef);
    if (!registryObject || !registry) {
        gState.behaviorTreeCatalogLoaded = false;
        return false;
    }
    if (!EnsureAssetRegistryReady(registry)) {
        return gState.behaviorTreeCatalogLoaded;
    }

    SDK::TArray<SDK::FAssetData> assets;
    (void)GetRegistryAssetsByClassWithFallback(
        registry, "BehaviorTree", true,
        &gState.behaviorTreeAllAssetsFallbackAttempted, &assets);
    if (assets.Num() <= 0) {
        if (!gState.behaviorTreeRegistrySearchStarted) {
            registry->SearchAllAssets(false);
            gState.behaviorTreeRegistrySearchStarted = true;
        }
        gState.behaviorTreeCatalogLoaded = false;
        return false;
    }
    gState.behaviorTreeRegistrySearchStarted = true;

    struct Row final {
        std::string label;
        std::string path;
    };
    std::vector<Row> rows;
    std::unordered_set<std::string> seen;
    rows.reserve(static_cast<std::size_t>(assets.Num()));
    for (int i = 0; i < assets.Num(); ++i) {
        if (!assets.IsValidIndex(i)) continue;
        const std::string path = assets[i].ObjectPath.ToString();
        if (path.empty() || !seen.insert(path).second) continue;
        std::string label = assets[i].AssetName.ToString();
        if (label.empty()) label = path;
        rows.push_back({std::move(label), path});
    }

    gState.behaviorTreeDisplayNames.clear();
    gState.behaviorTreeObjectPaths.clear();
    gState.behaviorTreeDisplayNames.push_back("不更改行为树");
    gState.behaviorTreeObjectPaths.push_back("");
    for (const Row& row : rows) {
        gState.behaviorTreeDisplayNames.push_back(row.label);
        gState.behaviorTreeObjectPaths.push_back(row.path);
    }
    gState.behaviorTreeCatalogLoaded = !rows.empty();
    return gState.behaviorTreeCatalogLoaded;
}

bool ForceAssetRegistryCompletionProtected() noexcept {
    __try {
        SDK::TScriptInterface<SDK::IAssetRegistry> registryRef =
            SDK::UAssetRegistryHelpers::GetAssetRegistry();
        SDK::UObject* registryObject = registryRef.GetObjectRef();
        SDK::IAssetRegistry* registry = AssetRegistryFromScriptInterface(registryRef);
        if (!registryObject || !registry) return false;
        // This synchronous scan is reserved for an explicit behavior-tree
        // ComboBox refresh. Costume discovery never touches AssetRegistry.
        registry->SearchAllAssets(true);
        registry->WaitForCompletion();
        return !registry->IsLoadingAssets();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogWarning("AssetRegistry completion raised SEH 0x%08lX",
            static_cast<unsigned long>(GetExceptionCode()));
        return false;
    }
}

bool RefreshCostumeCatalogProtected() noexcept {
    __try {
        return RefreshCostumeCatalog();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogWarning("GetAllInstancesOf<UCostume>() refresh raised SEH 0x%08lX",
            static_cast<unsigned long>(GetExceptionCode()));
        return !gState.costumeObjects.empty();
    }
}

bool RefreshBehaviorTreeCatalogProtected() noexcept {
    __try {
        return RefreshBehaviorTreeCatalog();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogWarning("BehaviorTree AssetRegistry refresh raised SEH 0x%08lX",
            static_cast<unsigned long>(GetExceptionCode()));
        return gState.behaviorTreeCatalogLoaded;
    }
}

SDK::UCostume* LoadCostumeByPathProtected(
    const std::string& path) noexcept {
    if (path.empty()) return nullptr;
    const std::size_t count = std::min(
        gState.costumeObjects.size(), gState.costumeObjectPaths.size());
    for (std::size_t index = 0; index < count; ++index) {
        if (gState.costumeObjectPaths[index] != path) continue;
        SDK::UCostume* costume = gState.costumeObjects[index];
        if (IsCostumeObjectProtected(costume)) return costume;
        return nullptr;
    }
    return nullptr;
}

bool ApplyCostumeToDemoProtected(
    SDK::ABPCharacter_Demo_C* demo,
    SDK::UCostume* costume) noexcept {
    __try {
        if (!demo || !demo->IsA(SDK::ABPCharacter_Demo_C::StaticClass()) ||
            !IsUsableObjectInstanceProtected(
                costume, SDK::UCostume::StaticClass())) {
            return false;
        }
        // BPCharacter_Demo owns the component as an authored instance property.
        // GetComponentByClass can return null for a replicated/remote pawn
        // while the property is already valid, which made skin changes fail for
        // selected remote players even though the RGB cycle (player 0) worked.
        SDK::UFancyPlayerCostumeComponent* component =
            demo->FancyPlayerCostume;
        if (!IsUsableObjectInstanceProtected(
                component, SDK::UFancyPlayerCostumeComponent::StaticClass())) {
            SDK::UActorComponent* rawComponent = demo->GetComponentByClass(
                SDK::TSubclassOf<SDK::UActorComponent>(
                    SDK::UFancyPlayerCostumeComponent::StaticClass()));
            component = rawComponent && rawComponent->IsA(
                SDK::UFancyPlayerCostumeComponent::StaticClass())
                ? static_cast<SDK::UFancyPlayerCostumeComponent*>(rawComponent)
                : nullptr;
        }
        if (!component || !IsUsableObjectInstanceProtected(
                component, SDK::UFancyPlayerCostumeComponent::StaticClass())) {
            return false;
        }
        component->AssignCostumeRPC(costume);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool AssignCostumeByIndex(SDK::ABPCharacter_Demo_C* demo, int index) {
    if (!demo) return false;
    auto resolve = [index]() -> SDK::UCostume* {
        if (index < 0 || index >= static_cast<int>(gState.costumeObjects.size())) {
            return nullptr;
        }
        SDK::UCostume* costume =
            gState.costumeObjects[static_cast<std::size_t>(index)];
        return IsCostumeObjectProtected(costume) ? costume : nullptr;
    };

    SDK::UCostume* costume = resolve();
    if (!costume) {
        (void)RefreshCostumeCatalogProtected();
        costume = resolve();
    }
    return costume && ApplyCostumeToDemoProtected(demo, costume);
}

bool AssignCostumeByPath(
    SDK::ABPCharacter_Demo_C* demo,
    const std::string& objectPath) {
    if (!demo || objectPath.empty()) return false;
    SDK::UCostume* costume = LoadCostumeByPathProtected(objectPath);
    if (!costume) {
        (void)RefreshCostumeCatalogProtected();
        costume = LoadCostumeByPathProtected(objectPath);
    }
    return costume && ApplyCostumeToDemoProtected(demo, costume);
}

bool AssignCostumeByIndex(native::PlayerHandle& player, int index) {
    return AssignCostumeByIndex(DemoCharacter(player), index);
}

float DetectLowestNonZeroActorZ(SDK::UWorld* world) {
    float minimum = 2147483648.0f;
    if (!world) return minimum;
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor) continue;
        const SDK::FVector location = actor->K2_GetActorLocation();
        if (std::abs(location.X) <= 0.0002f &&
            std::abs(location.Y) <= 0.0002f &&
            std::abs(location.Z) <= 0.0002f) {
            continue;
        }
        if (location.Z < minimum) minimum = location.Z;
    }
    return minimum;
}

void PumpAntiVoidAutoDetection(SDK::UWorld* world, double nowSeconds) {
    if (!gState.antiVoidAutoDetectPending || nowSeconds < gState.antiVoidAutoDetectAfter) return;
    const bool complete = PumpActorScan(gState.antiVoidScanCursor, world,
        [&](SDK::AActor* actor) {
            if (!native::IsLiveActor(actor, world)) return;
            const SDK::FVector location = actor->K2_GetActorLocation();
            if (std::abs(location.X) <= 0.0002f &&
                std::abs(location.Y) <= 0.0002f &&
                std::abs(location.Z) <= 0.0002f) return;
            gState.antiVoidScanMinimum = std::min(gState.antiVoidScanMinimum, location.Z);
        });
    if (!complete) return;
    gState.antiVoidAutoDetectPending = false;
    gState.antiVoidAutoDetectAfter = 0.0;
    if (gState.antiVoidScanMinimum < 2147483647.0f) {
        gState.antiVoidZ = gState.antiVoidScanMinimum;
        LogInfo("Anti-void incremental level scan set minimum Z to %.3f.", gState.antiVoidZ);
    }
}

void ProcessAntiVoidExact(SDK::UWorld* world) {
    if (!world || !gState.toggles["legacy.WBP_PlayerModels.Button_5"] ||
        !world->AuthorityGameMode) return;
    for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
        if (!controller) continue;
        SDK::APawn* pawn = controller->K2_GetPawn();
        if (!pawn || pawn->Class != SDK::ABPCharacter_Demo_C::StaticClass()) continue;
        if (pawn->K2_GetActorLocation().Z >= gState.antiVoidZ) continue;
        SDK::AActor* start = world->AuthorityGameMode->K2_FindPlayerStart(
            controller, FStringFromUtf8(""));
        if (!start) continue;
        SDK::FHitResult hit{};
        pawn->K2_SetActorLocation(start->K2_GetActorLocation(), false, &hit, true);
    }
}

int GodModeCatalogPassCount(const SDK::AActor* actor) {
    if (!actor || !actor->Class) return 0;

    // BP_GodMode stores generated-class references, including one authored
    // duplicate. Do not cache/load those UClass pointers across map travel:
    // map-specific Blueprint packages can be unloaded by UE GC and a stale
    // cached UClass passed to GameplayStatics.GetAllActorsOfClass crashes the
    // original ProcessEvent. Match the live actor's class hierarchy by exact
    // generated-class name instead. This preserves subclass semantics and the
    // duplicate slot without holding any travel-sensitive UObject pointer.
    int passes = 0;
    for (SDK::UStruct* type = actor->Class; type; type = type->Super) {
        const std::string liveClassName = type->GetName();
        if (liveClassName.empty()) continue;
        for (const auto& entry : god_mode_catalog::kEntityClasses) {
            if (!entry.className.empty() && liveClassName == entry.className) {
                ++passes;
            }
        }
    }
    return passes;
}

void SetGodModeAttackAllowed(SDK::UWorld* world, bool canAttack) {
    if (!world || semod::world::CurrentGameWorld() != world) return;

    // WBP_PlayerModels.窃皮电线禁止杀人 uses these two exact classes. Scan the
    // live ULevel actor arrays directly instead of calling
    // GameplayStatics.GetAllActorsOfClass from a persistent timer. This avoids
    // entering ProcessEvent with a stale World/Class during travel and removes
    // two high-frequency reflected calls from the 0.01-second lane.
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor) continue;
        if (actor->IsA(SDK::ABacteria_BP_C::StaticClass())) {
            static_cast<SDK::ABacteria_BP_C*>(actor)->CanAttack = canAttack;
        }
        if (actor->IsA(SDK::ABP_SkinStealer_C::StaticClass())) {
            static_cast<SDK::ABP_SkinStealer_C*>(actor)->CanAttack = canAttack;
        }
    }
}

void ProcessGodModeCollision(SDK::UWorld* world, bool enabled) {
    if (!world || semod::world::CurrentGameWorld() != world) return;

    // Native BP_GodMode_C replacement. Preserve the CDO's exact 37-slot
    // semantics, including the duplicated BP_Wretch_Basement_C and the None
    // slot, but never keep/load a Blueprint UClass solely for the scan. The old
    // static UClass cache survived level travel and could point at a GC'd class;
    // the next GetAllActorsOfClass then faulted inside the game's ProcessEvent
    // every time the 0.5-second loop retried it.
    const auto actors = WorldActors(world);
    for (SDK::AActor* actor : actors) {
        if (!actor || !native::IsLiveActor(actor, world)) continue;
        const int authoredPassCount = GodModeCatalogPassCount(actor);
        if (authoredPassCount <= 0) continue;

        // The duplicate catalog entry intentionally repeats the authored
        // component pass. Keep that detail even though one pass would normally
        // be sufficient after collision has already been changed.
        for (int authoredPass = 0; authoredPass < authoredPassCount; ++authoredPass) {
            for (SDK::UClass* componentClass : {
                     SDK::UBoxComponent::StaticClass(),
                     SDK::USphereComponent::StaticClass(),
                     SDK::UCapsuleComponent::StaticClass()}) {
                if (!componentClass) continue;
                const auto components = actor->K2_GetComponentsByClass(
                    SDK::TSubclassOf<SDK::UActorComponent>(componentClass));
                for (int componentIndex = 0;
                     componentIndex < components.Num(); ++componentIndex) {
                    if (!components.IsValidIndex(componentIndex) ||
                        !components[componentIndex] ||
                        !components[componentIndex]->IsA(
                            SDK::UPrimitiveComponent::StaticClass())) {
                        continue;
                    }

                    // GetDisplayName is another reflected ProcessEvent call.
                    // For components the UObject name retains the authored
                    // "Kill" marker we need, so use the direct UObject name and
                    // keep this persistent scan free of that extra reflection.
                    const std::string componentName =
                        components[componentIndex]->GetName();
                    if (componentName.find("Kill") == std::string::npos) continue;
                    static_cast<SDK::UPrimitiveComponent*>(
                        components[componentIndex])->SetCollisionEnabled(
                        enabled ? SDK::ECollisionEnabled::NoCollision
                                : SDK::ECollisionEnabled::QueryAndPhysics);
                }
            }
        }
    }
}

void ProcessGodModeTimers(SDK::UWorld* world, double nowSeconds) {
    if (!world || !gState.toggles["legacy.WBP_PlayerModels.Button_116"]) return;
    if (semod::world::CurrentGameWorld() != world) return;

    // The widget timer delegate repeats every 0.01 seconds. NativeRuntime is
    // capped at its own game-thread pump cadence; the direct world-array scan
    // below does not invoke GetAllActorsOfClass/ProcessEvent.
    if (gState.lastGodModeAttackAt <= 0.0 ||
        nowSeconds - gState.lastGodModeAttackAt >= 0.01) {
        SetGodModeAttackAllowed(world, false);
        gState.lastGodModeAttackAt = nowSeconds;
    }

    // BP_GodMode ReceiveTick performs one complete pass and then Delay(0.5)
    // before looping, so newly spawned authored entity classes are protected.
    if (gState.lastGodModeAt <= 0.0 || nowSeconds - gState.lastGodModeAt >= 0.5) {
        ProcessGodModeCollision(world, true);
        gState.lastGodModeAt = nowSeconds;
    }
}

void MaintainPlayerInventoryLabels(SDK::UWorld* world) {
    const bool enabled = gState.toggles["legacy.WBP_PlayerModels.Button_111"];
    if (!enabled) {
        DestroyWidgetTrackerMap(world, gState.playerInventoryLabels);
        return;
    }

    const auto callSequence = gNativeCallFailureSequence;
    const auto displayPlayers = V3DisplayPlayers(world);
    if (gNativeCallFailureSequence != callSequence) return;
    const SDK::FRotator rotation = TrackerFacingRotation(world);
    std::unordered_set<int> liveIds;
    for (const V3DisplayPlayer& player : displayPlayers) {
        const int id = player.index;
        liveIds.insert(id);

        auto [it, inserted] = gState.playerInventoryLabels.try_emplace(id);
        RuntimeState::NativeWidgetTracker& tracker = it->second;
        if (!native::IsLiveActor(tracker.shell, world)) {
            tracker = SpawnNativeWidgetTracker(
                world, kPlayerInventoryShellClass, kPlayerInventoryWidgetClass, id,
                SDK::FVector2D{2000.0f, 2000.0f},
                SDK::FVector{0.1f, 0.1f, 0.1f});
            if (!tracker.shell) continue;
            native::SetObjectProperty(tracker.shell, "InvWidget", tracker.widget);
        }

        // PlayerInvshow's twelve GetBrush bindings and GetText_0 consume this
        // exact BPCharacter_Demo reference. Keeping the original widget gives
        // the authored icons, colours, empty-slot behavior and player-name
        // formatting instead of flattening the inventory into TextRender text.
        SetWidgetObject(
            tracker.widget, "CURRENTBPCHARACTERDEMO", player.demo);
        tracker.followTarget = player.demo;
        tracker.followHeight = 75.0f;
        if (!player.demo) {
            if (tracker.component) tracker.component->RequestRedraw();
            continue;
        }

        SDK::FVector location = player.demo->K2_GetActorLocation();
        location.Z += 75.0f;
        tracker.shell->K2_SetActorLocationAndRotation(
            location, rotation, false, nullptr, true);
        if (tracker.component) tracker.component->RequestRedraw();
    }

    for (auto it = gState.playerInventoryLabels.begin();
         it != gState.playerInventoryLabels.end();) {
        if (!liveIds.contains(it->first)) {
            if (native::IsLiveActor(it->second.shell, world)) {
                it->second.shell->K2_DestroyActor();
            }
            it = gState.playerInventoryLabels.erase(it);
        } else {
            ++it;
        }
    }
}

bool HasActiveDisplayShellFollowers() noexcept {
    return gState.toggles["legacy.WBP_PlayerModels.Button_37"] ||
        gState.toggles["legacy.WBP_PlayerModels.Button_111"] ||
        gState.toggles["legacy.WBP_PlayerStart.Button_63"] ||
        !gState.playerNameLabels.empty() ||
        !gState.playerInventoryLabels.empty() ||
        !gState.playerStartLabels.empty();
}

void UpdateDisplayShellTransforms(SDK::UWorld* world) {
    if (!world || !HasActiveDisplayShellFollowers()) return;

    const SDK::FRotator rotation = TrackerFacingRotation(world);
    auto updateMap = [&](auto& trackers) {
        for (auto& [id, tracker] : trackers) {
            (void)id;
            SDK::AActor* shell = tracker.shell;
            SDK::AActor* target = tracker.followTarget;
            if (!semod::world::IsLiveActorInWorld(
                    shell, world, SDK::AActor::StaticClass())) {
                tracker.shell = nullptr;
                tracker.component = nullptr;
                tracker.widget = nullptr;
                tracker.followTarget = nullptr;
                continue;
            }
            if (!semod::world::IsLiveActorInWorld(
                    target, world, SDK::AActor::StaticClass())) {
                tracker.followTarget = nullptr;
                continue;
            }

            SDK::FVector location = target->K2_GetActorLocation();
            location.Z += tracker.followHeight;
            shell->K2_SetActorLocationAndRotation(
                location, rotation, false, nullptr, true);
        }
    };

    updateMap(gState.playerNameLabels);
    updateMap(gState.playerInventoryLabels);
    updateMap(gState.playerStartLabels);
}

void TriggerAntiCheatCallback(
    SDK::UWorld* world,
    native::PlayerHandle& player,
    const std::string& operation) {
    const std::string playerName = player.index >= 0
        ? native::PlayerName(player)
        : std::string("UnknownPlayer");
    const std::string steamId = player.index >= 0
        ? native::SteamId(player)
        : std::string("unknown_steam_id");

    // BP_AntiCheat_Callback.TriggerCheatMsg executes KickPlayer first, then
    // concatenates PlayerName + " 尝试 " + Opera and broadcasts a 3-second
    // HE_Subtitle sequence to every MP_PlayerController_C. Keep that exact
    // ordering while also exposing the same event to Python's violation list.
    if (player.index >= 0) {
        KickPlayerNative(world, player, "SEMOD V4 anti-cheat: " + operation);
    }
    // Use the same native::SteamId(PlayerHandle) value exposed by
    // QueryPlayerList(), then persist it in the existing SteamID blacklist so
    // a rejoin is rejected by the normal blacklist maintenance path.
    (void)AddSteamIdToBlacklist(steamId);
    // AddViolationMessage receives this structured record through
    // AddViolationRecord, preserving the legacy audit hook after the kick.
    AddViolationRecord(playerName, steamId, operation);
    BroadcastSubtitle(world, playerName + " 尝试 " + operation, 3.0f);
}


bool IsKeyDown(SDK::APlayerController* controller, const wchar_t* keyName) {
    if (!controller || !keyName || !*keyName) return false;
    SDK::FKey key{};
    key.KeyName = SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(keyName));
    return controller->IsInputKeyDown(key);
}

SDK::FVector NormalizeVector(const SDK::FVector& value) {
    const float sizeSquared = value.X * value.X + value.Y * value.Y + value.Z * value.Z;
    if (sizeSquared <= 1.0e-8f) return {};
    const float inverse = 1.0f / std::sqrt(sizeSquared);
    return {value.X * inverse, value.Y * inverse, value.Z * inverse};
}

SDK::FVector LongJumpInputDirection(SDK::APlayerController* controller) {
    if (!controller) return {};
    const SDK::FRotator rotation = controller->GetControlRotation();
    const SDK::FVector forward = SDK::UKismetMathLibrary::GetForwardVector(rotation);
    const SDK::FVector right = SDK::UKismetMathLibrary::GetRightVector(rotation);
    SDK::FVector direction{};
    if (IsKeyDown(controller, L"W")) direction = direction + forward;
    if (IsKeyDown(controller, L"S")) direction = direction - forward;
    if (IsKeyDown(controller, L"D")) direction = direction + right;
    // BP_SE_LONGJUMP.Get Input Direction contains an authored empty A-key
    // branch. Preserve it rather than silently fixing strafing left.
    if (IsKeyDown(controller, L"A")) {
        // Intentionally no operation.
    }
    if (IsKeyDown(controller, L"SpaceBar")) {
        direction = direction + SDK::FVector{0.0f, 0.0f, 1.0f};
    }
    if (IsKeyDown(controller, L"LeftControl")) {
        direction = direction - SDK::FVector{0.0f, 0.0f, 1.0f};
    }
    return NormalizeVector(direction);
}

float HorizontalSpeed(const SDK::FVector& velocity) {
    // GetHorizontalSpeed is authored as X*X + Y*Y; it deliberately does not
    // take a square root despite the function name.
    return velocity.X * velocity.X + velocity.Y * velocity.Y;
}

void SetReplicatedWalkSpeed(SDK::ABPCharacter_Demo_C* demo, float value) {
    if (!demo) return;
    demo->FlushNetDormancy();
    demo->WalkSpeed = value;
    SDK::FName propertyName = SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(L"WalkSpeed"));
    SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(demo, 24, propertyName);
    demo->OnRep_WalkSpeed();
}

void DisableNativeFlight(SDK::UWorld* world) {
    SDK::APawn* pawn = gState.flightPawn;
    SDK::APlayerController* controller = gState.flightController;
    if (!native::IsLiveActor(pawn, world)) {
        pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    }
    if (!native::IsLiveActor(controller, world)) {
        controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    }
    if (pawn) {
        pawn->SetReplicateMovement(true);
        pawn->SetActorEnableCollision(true);
        if (pawn->IsA(SDK::ACharacter::StaticClass())) {
            auto* character = static_cast<SDK::ACharacter*>(pawn);
            if (character->CharacterMovement) {
                character->CharacterMovement->SetMovementMode(
                    SDK::EMovementMode::MOVE_Walking, 0);
            }
        }
    }
    if (controller) controller->SetReplicateMovement(true);
    gState.flightEnabled = false;
    gState.flightPawn = nullptr;
    gState.flightController = nullptr;
}

bool EnableNativeFlight(SDK::UWorld* world) {
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
        ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
        : nullptr;
    if (!demo || !controller || !demo->CharacterMovement) {
        return false;
    }
    auto* character = static_cast<SDK::ACharacter*>(demo);

    // BP_SE_FLY_C.ReceiveBeginPlay: player 0 pawn/controller movement
    // replication off, movement mode None and pawn collision disabled.
    pawn->SetReplicateMovement(false);
    controller->SetReplicateMovement(false);
    character->CharacterMovement->SetMovementMode(SDK::EMovementMode::MOVE_None, 0);
    pawn->SetActorEnableCollision(false);
    gState.flightPawn = pawn;
    gState.flightController = controller;
    gState.flightEnabled = true;
    return true;
}

void ProcessNativeFlight(SDK::UWorld* world, float deltaSeconds) {
    if (!gState.flightEnabled) return;
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
        ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
        : nullptr;
    if (!demo || !controller ||
        pawn != gState.flightPawn || controller != gState.flightController) {
        DisableNativeFlight(world);
        return;
    }

    SDK::APlayerCameraManager* camera = controller->PlayerCameraManager;
    if (!camera) return;

    // BP_SE_FLY_C evaluates W/S/D/A/Space/Ctrl as six independent branches.
    // Each branch reads the pawn's current transform again, so simultaneous
    // keys produce six ordered NoHost_Teleport calls rather than one combined
    // direction. Horizontal movement is DeltaSeconds * Speed * Speed; the two
    // vertical branches are DeltaSeconds * 100 * Speed.
    const float dt = std::max(0.0f, deltaSeconds);
    const float horizontalDistance = dt * gState.flightSpeed * gState.flightSpeed;
    const float verticalDistance = dt * 100.0f * gState.flightSpeed;
    const SDK::FRotator rotation = pawn->K2_GetActorRotation();
    auto teleportDelta = [&](const SDK::FVector& delta) {
        const SDK::FVector destination = pawn->K2_GetActorLocation() + delta;
        (void)ExecuteNoHostTeleport(demo, destination, rotation);
    };

    if (IsKeyDown(controller, L"W")) {
        teleportDelta(camera->GetActorForwardVector() * horizontalDistance);
    }
    if (IsKeyDown(controller, L"S")) {
        teleportDelta(camera->GetActorForwardVector() * -horizontalDistance);
    }
    if (IsKeyDown(controller, L"D")) {
        teleportDelta(camera->GetActorRightVector() * horizontalDistance);
    }
    if (IsKeyDown(controller, L"A")) {
        teleportDelta(camera->GetActorRightVector() * -horizontalDistance);
    }
    if (IsKeyDown(controller, L"SpaceBar")) {
        teleportDelta(camera->GetActorUpVector() * verticalDistance);
    }
    if (IsKeyDown(controller, L"LeftControl")) {
        teleportDelta(camera->GetActorUpVector() * -verticalDistance);
    }
}

void ProcessModSettingsHotkeyFlight(
    SDK::UWorld* world,
    double nowSeconds) {
    if (!gState.modSettingsHotkeyFlyActive) return;
    if (nowSeconds > gState.modSettingsHotkeyFlyLeaseUntil) {
        // Python refreshes this short lease while the configured key is held.
        // A closed UI or broken pipe therefore cannot leave the DLL flying.
        gState.modSettingsHotkeyFlyActive = false;
        gState.modSettingsHotkeyFlySoundPending = false;
        return;
    }

    // The Python implementation refreshes a short held-key lease rather than
    // teleporting on every native pump tick.  A 30 ms movement slice keeps
    // the same continuous behavior but prevents a 100 Hz stream of expensive
    // NoHost_Teleport/RPC work from consuming the whole game frame.
    if (gState.lastModSettingsHotkeyFlyAt > 0.0 &&
        nowSeconds - gState.lastModSettingsHotkeyFlyAt < 0.03) {
        return;
    }
    gState.lastModSettingsHotkeyFlyAt = nowSeconds;

    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
        ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
        : nullptr;
    if (!controller || !demo) return;

    if (gState.modSettingsHotkeyFlySoundPending) {
        SDK::UObject* loaded = native::LoadObject("/Game/music/flysound.flysound");
        auto* sound = loaded && loaded->IsA(SDK::USoundBase::StaticClass())
            ? static_cast<SDK::USoundBase*>(loaded)
            : nullptr;
        if (sound) {
            SDK::UGameplayStatics::PlaySound2D(
                world, sound, 1.0f, 1.0f, 0.0f, nullptr, nullptr, false);
        }
        gState.modSettingsHotkeyFlySoundPending = false;
    }

    // Root ModActor.飞行: player pawn 0 eyes rotation -> forward vector,
    // multiplied by the integer 飞行距离, added to current pawn location;
    // actor rotation is passed to the exact NoHost_Teleport helper.
    SDK::FVector eyeLocation{};
    SDK::FRotator eyeRotation{};
    pawn->GetActorEyesViewPoint(&eyeLocation, &eyeRotation);
    const SDK::FVector forward =
        SDK::UKismetMathLibrary::GetForwardVector(eyeRotation);
    const SDK::FVector destination = pawn->K2_GetActorLocation() +
        forward * static_cast<float>(gState.hotkeyFlightDistance);
    (void)ExecuteNoHostTeleport(
        demo, destination, pawn->K2_GetActorRotation());
}

void ResetLongJumpRuntime() {
    gState.longJumpStoredDefaults = false;
    gState.longJumpPawn = nullptr;
    gState.longJumpStrictStage = 1;
    gState.longJumpStrictTicks = 0;
    gState.longJumpStrictBaseSpeed = 0.0f;
    gState.longJumpLastHorizontalVelocity = {};
}

void ProcessNativeLongJump(SDK::UWorld* world) {
    if (!gState.longJumpEnabled) return;
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
        ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
        : nullptr;
    if (!demo || !controller || !demo->CharacterMovement) {
        ResetLongJumpRuntime();
        return;
    }
    SDK::UCharacterMovementComponent* movement = demo->CharacterMovement;
    if (gState.longJumpPawn != demo) {
        ResetLongJumpRuntime();
        gState.longJumpPawn = demo;
    }

    // First BP_SE_LONGJUMP_C Tick only captures defaults and returns.
    if (!gState.longJumpStoredDefaults) {
        gState.longJumpDefaultWalkSpeed = demo->WalkSpeed;
        gState.longJumpDefaultSprintSpeed = demo->SprintSpeed;
        // The Blueprint stores WalkSpeed into DefaultMaxWalkSpeed as authored.
        gState.longJumpDefaultMaxWalkSpeed = demo->WalkSpeed;
        gState.longJumpStoredDefaults = true;
        return;
    }

    const SDK::FVector input = LongJumpInputDirection(controller);
    const bool inputIsZero =
        std::abs(input.X) <= 1.0e-4f &&
        std::abs(input.Y) <= 1.0e-4f &&
        std::abs(input.Z) <= 1.0e-4f;

    if (gState.longJumpNoInertia && inputIsZero) {
        movement->Velocity = {};
        gState.longJumpStrictBaseSpeed = 0.0f;
        gState.longJumpStrictStage = 1;
        return;
    }

    const float currentHorizontal = HorizontalSpeed(movement->Velocity);
    const bool onGround = movement->MovementMode == SDK::EMovementMode::MOVE_Walking;
    const bool falling = movement->MovementMode == SDK::EMovementMode::MOVE_Falling;

    if (onGround && !inputIsZero) {
        SetReplicatedWalkSpeed(demo, gState.longJumpSpeedCap);

        if (!demo->bPressedJump && gState.longJumpAutoJump &&
            gState.longJumpStrictStage <= 1) {
            demo->Jump();
        }
        gState.longJumpStrictBaseSpeed = std::max(
            gState.longJumpStrictBaseSpeed, currentHorizontal);

        if (demo->CanJump() && gState.longJumpStrictStage <= 1) {
            movement->Velocity.Z = movement->JumpZVelocity;
            gState.longJumpStrictBaseSpeed =
                std::max(currentHorizontal, gState.longJumpSpeedCap) *
                gState.longJumpGroundBoost;
            gState.longJumpStrictStage = 2;
        } else if (gState.longJumpStrictStage == 2) {
            const float overCap = currentHorizontal - gState.longJumpSpeedCap;
            gState.longJumpStrictBaseSpeed = currentHorizontal - overCap * 0.66f;
            gState.longJumpStrictStage = 3;
        } else {
            gState.longJumpStrictBaseSpeed = currentHorizontal /
                std::max(gState.longJumpDecay, 1.0f);
            gState.longJumpStrictStage = gState.longJumpAutoJump ? 1 : 3;
        }

        const float upper = gState.longJumpSpeedCap * gState.longJumpGroundBoost;
        gState.longJumpStrictBaseSpeed = std::clamp(
            gState.longJumpStrictBaseSpeed,
            gState.longJumpSpeedCap,
            std::max(gState.longJumpSpeedCap, upper));

        const float z = movement->Velocity.Z;
        if (gState.longJumpNoInertia) movement->Velocity = {0.0f, 0.0f, z};
        movement->Velocity = {
            input.X * gState.longJumpStrictBaseSpeed,
            input.Y * gState.longJumpStrictBaseSpeed,
            z};
        SDK::UKismetSystemLibrary::SetBoolPropertyByName(
            demo, FNameFromUtf8("bPressedJump"),
            IsKeyDown(controller, L"SpaceBar") || gState.longJumpAutoJump);
        gState.longJumpLastHorizontalVelocity = {
            movement->Velocity.X, movement->Velocity.Y, 0.0f};
        gState.longJumpStrictTicks = (gState.longJumpStrictTicks + 1) % 51;
        return;
    }

    if (falling && inputIsZero) {
        SetReplicatedWalkSpeed(demo, gState.longJumpSpeedCap);
        gState.longJumpStrictBaseSpeed = std::max(
            gState.longJumpSpeedCap, gState.longJumpStrictBaseSpeed);
        gState.longJumpStrictBaseSpeed -=
            gState.longJumpStrictBaseSpeed / std::max(gState.longJumpDecay, 1.0f);
        gState.longJumpStrictBaseSpeed = std::max(
            gState.longJumpSpeedCap, gState.longJumpStrictBaseSpeed);

        const float z = movement->Velocity.Z;
        if (gState.longJumpNoInertia) movement->Velocity = {0.0f, 0.0f, z};
        else movement->Velocity = {
            input.X * gState.longJumpStrictBaseSpeed,
            input.Y * gState.longJumpStrictBaseSpeed,
            z};
        SDK::UKismetSystemLibrary::SetBoolPropertyByName(
            demo, FNameFromUtf8("bPressedJump"),
            IsKeyDown(controller, L"SpaceBar") || gState.longJumpAutoJump);
        gState.longJumpLastHorizontalVelocity = {
            movement->Velocity.X, movement->Velocity.Y, 0.0f};
        return;
    }

    gState.longJumpStrictStage = 1;
    gState.longJumpStrictBaseSpeed = 0.0f;
    SDK::UKismetSystemLibrary::SetBoolPropertyByName(
        demo, FNameFromUtf8("bPressedJump"),
        IsKeyDown(controller, L"SpaceBar"));
    gState.longJumpLastHorizontalVelocity = {
        movement->Velocity.X, movement->Velocity.Y, 0.0f};
}

bool SkinStealerDoorYawAllowed(float yaw) {
    const int truncated = static_cast<int>(std::trunc(yaw));
    switch (truncated) {
    case 0:
    case 269:
    case 179:
    case 89:
    case -89:
    case -269:
    case -179:
    case -270:
    case -180:
    case -90:
    case 270:
    case 180:
    case 90:
        return true;
    default:
        return false;
    }
}

void ProcessSkinStealerDoors(SDK::UWorld* world, double nowSeconds) {
    if (!world || !gState.toggles["legacy.WBP_PlayerPlay.Button_1"]) return;
    // BP_SkinstCanOpenDoor_C.ReceiveBeginPlay uses IsServer(Self): clients
    // destroy the helper immediately, while the server starts a one-second
    // looping timer.  Keep the same gate instead of inferring authority from
    // a cached GameMode pointer.
    if (!SDK::UKismetSystemLibrary::IsServer(world)) return;
    if (nowSeconds - gState.lastSkinStealerDoorAt < 1.0) return;
    gState.lastSkinStealerDoorAt = nowSeconds;

    SDK::ACharacter* character = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
    if (!character) return;

    const SDK::FLinearColor red{1.0f, 0.0f, 0.0f, 1.0f};
    const SDK::FLinearColor green{0.0f, 1.0f, 0.0f, 1.0f};
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || !actor->IsA(SDK::ABP_SkinStealer_C::StaticClass())) continue;
        auto* skinStealer = static_cast<SDK::ABP_SkinStealer_C*>(actor);
        const SDK::FVector start = skinStealer->K2_GetActorLocation();
        const SDK::FVector forward = skinStealer->GetActorForwardVector();
        const SDK::FVector end = start + forward * 10000.0f;
        SDK::TArray<SDK::AActor*> ignored;
        ignored.Add(skinStealer);
        SDK::FHitResult hit{};
        if (!SDK::UKismetSystemLibrary::LineTraceSingle(
                world,
                start,
                end,
                SDK::ETraceTypeQuery::TraceTypeQuery2,
                false,
                ignored,
                SDK::EDrawDebugTrace::None,
                &hit,
                true,
                red,
                green,
                5.0f)) {
            continue;
        }
        SDK::AActor* hitActor = hit.Actor.Get();
        if (!hitActor || hitActor->Class != SDK::ABP_GarageDoor_C::StaticClass() ||
            hit.Distance >= 200.0f) {
            continue;
        }
        auto* door = static_cast<SDK::ABP_GarageDoor_C*>(hitActor);
        if (!door->StaticMesh ||
            !SkinStealerDoorYawAllowed(door->StaticMesh->K2_GetComponentRotation().Yaw)) {
            continue;
        }
        door->OnActorUsed(character);
    }
}

void RestoreOrCapturePlayerName(SDK::UWorld* world, native::PlayerHandle& player, bool enforce) {
    if (!world || !player.state) return;
    const int id = player.state ? player.state->PlayerId : player.index;
    const std::string current = native::PlayerName(player);
    if (!enforce) {
        gState.lockedPlayerNames.erase(id);
        return;
    }
    auto [it, inserted] = gState.lockedPlayerNames.emplace(id, current);
    if (!inserted && !it->second.empty() && current != it->second) {
        SetPlayerNameNative(world, player, it->second);
    }
}

void ApplyPersistentPlayerState(
    SDK::UWorld* world,
    native::PlayerHandle& player,
    bool newPawn) {
    if (!world) return;
    const int id = player.state ? player.state->PlayerId : player.index;

    if (!player.pawn) return;

    // Single-player and all-player infinite stamina are handled by their
    // exact button/timer paths. Do not overwrite them from this generic
    // per-player persistence loop.

    // Flight and long-jump are global local-player controller Blueprints in
    // the original project. Their exact native Tick replacements run once per
    // frame outside this per-player persistence loop.

}

void ApplyPersistentSelectedPlayerFeatures(
    SDK::UWorld* world,
    double nowSeconds) {
    if (!world ||
        (gState.lastPersistentTargetApplyAt > 0.0 &&
         nowSeconds - gState.lastPersistentTargetApplyAt < 0.25)) {
        return;
    }
    gState.lastPersistentTargetApplyAt = nowSeconds;

    auto applySelected = [&](const char* command, const auto& apply) {
        const auto toggle = gState.toggles.find(command);
        if (toggle == gState.toggles.end() || !toggle->second) return;
        const auto target = gState.persistentToggleTargets.find(command);
        if (target == gState.persistentToggleTargets.end()) return;
        const PersistentSelectedPlayer player =
            ResolvePersistentSelectedPlayer(world, target->second);
        if (player.demo) apply(player.demo);
    };

    applySelected("legacy.WBP_PlayerOPT.Button_28",
        [](SDK::ABPCharacter_Demo_C* demo) {
            if (demo->CharacterMovement) {
                demo->CharacterMovement->SetMovementMode(
                    SDK::EMovementMode::MOVE_None, 0);
            }
        });
    applySelected("legacy.WBP_PlayerOPT.Button_42",
        [](SDK::ABPCharacter_Demo_C* demo) {
            demo->SetActorHiddenInGame(true);
        });
    applySelected("legacy.WBP_PlayerModels.Button_31",
        [](SDK::ABPCharacter_Demo_C* demo) {
            constexpr float kBlueprintInfiniteStamina = 9.999999843067494e17f;
            demo->MaxStamina = kBlueprintInfiniteStamina;
            demo->Stamina = kBlueprintInfiniteStamina;
        });
    applySelected("legacy.WBP_PlayerModels.Button_116",
        [](SDK::ABPCharacter_Demo_C* demo) {
            demo->CanJumpscare = false;
            demo->CanKill = false;
        });
    if (SDK::UKismetSystemLibrary::IsServer(world)) {
        applySelected("legacy.WBP_PlayerModels.Button_30",
            [](SDK::ABPCharacter_Demo_C* demo) {
                if (!demo->CharacterMovement) return;
                demo->CharacterMovement->SetMovementMode(
                    SDK::EMovementMode::MOVE_Flying, 0);
                if (demo->CharacterMovement->UpdatedPrimitive) {
                    demo->CharacterMovement->UpdatedPrimitive->SetCollisionEnabled(
                        SDK::ECollisionEnabled::NoCollision);
                }
            });
    }

    // Track recording is also a persisted desired-state toggle. Only the
    // stable player target survives a world transition; the previous UWorld's
    // Pawn pointer is intentionally discarded and rebound here. If the player
    // has not spawned/joined yet, the normal 0.25-second selected-target
    // maintainer keeps retrying without switching to a different player.
    constexpr const char* kTrackRecordingCommand =
        "legacy.WBP_PlayerTracks.Button_80";
    const auto trackToggle = gState.toggles.find(kTrackRecordingCommand);
    if (trackToggle != gState.toggles.end() && trackToggle->second) {
        const auto target = gState.persistentToggleTargets.find(
            kTrackRecordingCommand);
        if (target != gState.persistentToggleTargets.end()) {
            const PersistentSelectedPlayer player =
                ResolvePersistentSelectedPlayer(world, target->second);
            const bool boundPawnIsLive =
                gState.recordingTrack &&
                native::IsLiveActor(gState.recordingPawn, world);
            if (!boundPawnIsLive) {
                gState.recordingTrack = false;
                gState.recordingPlayer = -1;
                gState.recordingPawn = nullptr;
                if (player.demo) {
                    gState.recordingTrack = true;
                    gState.recordingPlayer = player.index;
                    gState.recordingPawn = player.demo;
                    gState.lastTrackSample = 0.0;
                }
            }
        }
    } else {
        gState.recordingTrack = false;
        gState.recordingPlayer = -1;
        gState.recordingPawn = nullptr;
    }

    // Global switches that are authored as one-shot button writes also need
    // to be reasserted for newly spawned pawns after reconnect/map travel.
    if (gState.toggles["legacy.WBP_PlayerOPT.Button_118"]) {
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (demo && demo->CharacterMovement) {
                demo->CharacterMovement->SetMovementMode(
                    SDK::EMovementMode::MOVE_None, 0);
            }
        }
    }

    const auto replication =
        gState.toggles.find("legacy.WBP_PlayerPlay.Button_5");
    if (replication != gState.toggles.end()) {
        SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        SDK::APlayerController* controller =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        if (pawn) pawn->SetReplicateMovement(replication->second);
        if (controller) controller->SetReplicateMovement(replication->second);
    }

}

void MaintainThirdPersonCamera(SDK::UWorld* world) {
    if (!world || !gState.toggles["legacy.WBP_PlayerPlay.Button_30"]) return;

    const double nowSeconds = MonotonicSeconds();
    // Controller, pawn and camera-manager events can occur multiple times in
    // one render frame. Coalesce only that duplicate burst; never reduce a
    // 144 Hz camera to the 10/100 Hz maintenance cadence.
    if (gState.lastCameraTick > 0.0 && nowSeconds >= gState.lastCameraTick &&
        nowSeconds - gState.lastCameraTick < 0.002) {
        return;
    }
    const bool refreshBinding = gState.thirdPersonWorld != world ||
        !gState.thirdPersonPawn || !gState.thirdPersonController ||
        gState.lastThirdPersonResolveAt <= 0.0 ||
        nowSeconds < gState.lastThirdPersonResolveAt ||
        nowSeconds - gState.lastThirdPersonResolveAt >= 0.25;
    if (refreshBinding) {
        gState.thirdPersonWorld = world;
        gState.thirdPersonPawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        gState.thirdPersonController =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        gState.lastThirdPersonResolveAt = nowSeconds;
    }

    SDK::APawn* pawn = gState.thirdPersonPawn;
    SDK::APlayerController* controller = gState.thirdPersonController;
    if (!pawn || !controller) return;

    const SDK::FVector pawnLocation = pawn->K2_GetActorLocation();
    const SDK::FRotator controlRotation = controller->GetControlRotation();
    const SDK::FVector pawnScale = pawn->GetActorScale3D();

    // Actor liveness/world scans are intentionally not performed every frame.
    // World changes clear this pointer, and the whole call is already inside the
    // SEMOD_EX SEH boundary. The normal frame path is now just transform reads +
    // one K2_SetActorTransform, matching the old Blueprint camera actor Tick.
    if (!gState.thirdPersonCamera) {
        const SDK::FRotator pawnRotation = pawn->K2_GetActorRotation();
        gState.thirdPersonCamera = native::SpawnActor(
            world, "/Script/Engine.CameraActor", pawnLocation,
            pawnRotation, pawnScale, nullptr);
        if (!gState.thirdPersonCamera ||
            !gState.thirdPersonCamera->IsA(SDK::ACameraActor::StaticClass())) {
            gState.thirdPersonCamera = nullptr;
            return;
        }
        auto* cameraActor = static_cast<SDK::ACameraActor*>(gState.thirdPersonCamera);
        if (cameraActor->CameraComponent) {
            SDK::FHitResult relativeHit{};
            cameraActor->CameraComponent->K2_SetRelativeLocation(
                SDK::FVector{
                    -gState.thirdPersonDistance, 0.0f,
                    gState.thirdPersonHeight},
                false, &relativeHit, true);
        }
        controller->SetViewTargetWithBlend(
            gState.thirdPersonCamera, 0.0f,
            SDK::EViewTargetBlendFunction::VTBlend_Linear, 0.0f, true);
    }

    if (gState.thirdPersonAttachedPawn != pawn) {
        // Let UE's scene graph carry position between camera callbacks. We
        // still apply control rotation each render frame, but ordinary pawn
        // movement no longer waits for a Python/DLL maintenance interval.
        gState.thirdPersonCamera->K2_AttachToActor(
            pawn, SDK::FName{},
            SDK::EAttachmentRule::KeepWorld,
            SDK::EAttachmentRule::KeepWorld,
            SDK::EAttachmentRule::KeepWorld,
            false);
        gState.thirdPersonAttachedPawn = pawn;
    }

    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        pawnLocation, controlRotation, pawnScale);
    SDK::FHitResult hit{};
    gState.thirdPersonCamera->K2_SetActorTransform(
        transform, false, &hit, true);
    gState.lastCameraTick = nowSeconds;
}

void ProcessWelcomeMessages(
    SDK::UWorld* world,
    std::vector<native::PlayerHandle>& players,
    double nowSeconds) {
    if (!world || !gState.toggles["legacy.WBP_PlayerPlay.Button_2"]) return;

    auto playerKey = [](const native::PlayerHandle& player) {
        std::string key = native::SteamId(player);
        if (!key.empty()) return std::string("steam:") + key;
        if (player.state) {
            return std::string("id:") + std::to_string(player.state->PlayerId) +
                ":" + V3PlayerStateGetPlayerName(player.state);
        }
        return std::string("index:") + std::to_string(player.index);
    };

    std::unordered_set<std::string> present;
    present.reserve(players.size());
    for (const auto& player : players) {
        if (player.local) continue;
        const std::string key = playerKey(player);
        if (!key.empty()) present.insert(key);
    }

    // A level switch/reset sets welcomeEnableAt exactly once. Wait one full
    // second, snapshot everyone already present, and do not greet that baseline.
    if (!gState.welcomeRun) {
        if (gState.welcomeEnableAt <= 0.0) gState.welcomeEnableAt = nowSeconds;
        if (nowSeconds - gState.welcomeEnableAt < 1.0) return;
        gState.welcomedPlayers = std::move(present);
        gState.welcomePlayerCount = static_cast<int>(players.size());
        gState.welcomeRun = true;
        return;
    }

    SDK::USoundBase* sound = nullptr;
    for (const auto& player : players) {
        if (player.local) continue;
        const std::string key = playerKey(player);
        if (key.empty() || gState.welcomedPlayers.contains(key)) continue;
        if (!sound && !gState.welcomeSoundPath.empty()) {
            SDK::UObject* loaded = native::LoadObject(gState.welcomeSoundPath);
            if (loaded && loaded->IsA(SDK::USoundBase::StaticClass())) {
                sound = static_cast<SDK::USoundBase*>(loaded);
            }
        }
        const std::string playerName = V3PlayerStateGetPlayerName(player.state);
        BroadcastSubtitleWithSound(
            world,
            gState.welcomePrefix + "   " + playerName + "   " + gState.welcomeSuffix,
            3.0f,
            sound);
    }
    // Removing departed identities allows a genuine rejoin to be welcomed.
    gState.welcomedPlayers = std::move(present);
    gState.welcomePlayerCount = static_cast<int>(players.size());
}

void ProcessAntiCheat(SDK::UWorld* world) {
    if (!world) return;
    const bool preventKnife =
        gState.toggles["legacy.WBP_PlayerAntiCheat.Button_144"];
    const bool preventIllegal =
        gState.toggles["legacy.WBP_PlayerAntiCheat.Button_45"];
    const bool preventRename =
        gState.toggles["legacy.WBP_PlayerAntiCheat.Button_33"];
    if (!preventKnife && !preventIllegal && !preventRename) return;

    // Exact WBP_PlayerAntiCheat.销毁刀子 timer body (0.001 s): enumerate
    // BPCharacter_Demo_C, skip GetPlayerPawn(0), and only remove the exact
    // BP_Item_Knife_C class.  The Blueprint does not kick or subtitle here.
    SDK::APawn* localPawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    if (preventKnife) {
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (!demo || demo == localPawn || !demo->CurrentItem_Rep ||
                !demo->CurrentItem_Rep->Class) {
                continue;
            }
            if (demo->CurrentItem_Rep->Class->GetName() == "BP_Item_Knife_C") {
                native::PlayerHandle violationPlayer{};
                violationPlayer.pawn = demo;
                violationPlayer.state = demo->PlayerState;
                AddViolationRecord(
                    native::PlayerName(violationPlayer),
                    native::SteamId(violationPlayer),
                    "持有禁止的BP_Item_Knife_C，已移除物品");
                demo->DestroyEquipItem_SERVER();
                demo->InvRemoveCurrent(false);
            }
        }
    }

    // Exact WBP_PlayerAntiCheat.手持物品Actor CDO array. Array_Contains uses
    // exact UClass equality and the array intentionally contains a None slot,
    // therefore an empty hand is legal. The stable native representation uses
    // the generated short class names for the 26 non-null entries.
    static const std::unordered_set<std::string> kLegalHeldItemClasses = {
        "BP_Item_AlmondWater_C",
        "BP_EnergyBar_C",
        "BP_Juice_C",
        "BP_MothJelly_C",
        "BP_Liquid_Pain_C",
        "BP_Item_Chainsaw_C",
        "BP_Item_Crowbar_C",
        "BP_Rope_C",
        "BP_WalkieTalkie_C",
        "BP_FlareGun_C",
        "BP_Item_Flashlight_C",
        "BP_Scanner_C",
        "BP_Thermometer_C",
        "BP_Item_BugSpray_C",
        "BP_Diving_Helmet_C",
        "BP_Item_AlmondBottle_C",
        "BP_Item_Glowstick_C",
        "BP_Item_Glowstick_Blue_C",
        "BP_Item_Glowstick_Red_C",
        "BP_Item_Glowstick_Yellow_C",
        "BP_Item_Ticket_C",
        "BP_Item_Camera_C",
        "BP_Item_Firework_C",
        "BP_Item_Chainsaw_Fast_C",
        "BP_Item_Knife_C",
        "BP_Item_Toy_C",
    };

    if (preventIllegal) {
        // WBP_PlayerAntiCheat.Anticheat begins with a fresh
        // GetAllActorsOfClass(BPCharacter_Demo_C). Do not substitute the DLL
        // player table: unpossessed characters and test/dummy pawns are part of
        // the authored scan too.
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (!demo || !demo->CurrentItem_Rep || !demo->CurrentItem_Rep->Class) {
                continue;
            }
            SDK::UClass* itemClass = demo->CurrentItem_Rep->Class;
            const std::string className = itemClass->GetName();
            if (kLegalHeldItemClasses.contains(className)) continue;

            SDK::APlayerState* playerState = demo->PlayerState;
            const std::string playerName = playerState
                ? playerState->GetPlayerName().ToString()
                : std::string{};
            native::PlayerHandle violationPlayer{};
            violationPlayer.pawn = demo;
            violationPlayer.state = playerState;
            const std::string steamId = native::SteamId(violationPlayer);
            const std::string classDisplayName =
                SDK::UKismetSystemLibrary::GetClassDisplayName(itemClass).ToString();

            // Exact node order: DestroyEquipItem_SERVER -> destroy the
            // BPCharacter_Demo actor -> GetGameMode/MP_GameMode.KickPlayer.
            demo->DestroyEquipItem_SERVER();
            demo->K2_DestroyActor();
            SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
            if (gameMode && playerState &&
                gameMode->IsA(SDK::AMP_GameMode_C::StaticClass())) {
                static_cast<SDK::AMP_GameMode_C*>(gameMode)->KickPlayer(playerState);
            }
            (void)AddSteamIdToBlacklist(steamId);

            const std::string subtitle =
                "SEMOD检测到" + playerName + "刷非法物品" +
                classDisplayName + "，已进行飞踢处理。";
            AddViolationRecord(
                playerName, steamId, "刷非法物品 | " + classDisplayName);
            BroadcastSubtitle(world, subtitle, 3.0f);
        }

        // Do not remove UI_SignIn_C here. That authored widget temporarily
        // disables its Lobby parent and restores it from its own close graph.
        // RemoveFromParent bypassed that cleanup and left W_Lobby_PlayerList
        // permanently non-interactable after Python restored this toggle.
    }

    // Exact BP_SE_AntiSetname_C lifecycle/ReceiveTick path:
    // - BeginPlay destroys itself on non-server instances;
    // - versions >= 1.3 do nothing;
    // - each server Tick gets a fresh PlayerController actor array;
    // - index 0 is skipped;
    // - GetUniqueNetID/GetSteamPersonaName is compared with
    //   PlayerState.GetPlayerName;
    // - correction uses AdvancedSessions.SetPlayerName only.
    if (preventRename && SDK::UKismetSystemLibrary::IsServer(world) &&
        SupportsLegacyChineseRoomNameFix(nullptr)) {
        const auto controllers = V3PlayerControllers(world);
        for (std::size_t index = 1; index < controllers.size(); ++index) {
            SDK::APlayerController* controller = controllers[index];
            if (!controller || !controller->PlayerState) continue;

            SDK::FBPUniqueNetId uniqueId{};
            SDK::UAdvancedSessionsLibrary::GetUniqueNetID(controller, &uniqueId);
            const std::string expected =
                SDK::UAdvancedSteamFriendsLibrary::GetSteamPersonaName(
                    uniqueId).ToString();
            const std::string current =
                controller->PlayerState->GetPlayerName().ToString();
            if (current == expected) continue;

            const std::string subtitle =
                "SEMOD检测到  " + expected + "  尝试改名为  " + current +
                "  已撤销改名操作。";
            native::PlayerHandle violationPlayer{};
            violationPlayer.index = static_cast<int>(index);
            violationPlayer.controller = controller;
            violationPlayer.pawn = controller->K2_GetPawn();
            violationPlayer.state = controller->PlayerState;
            AddViolationRecord(
                expected, native::SteamId(violationPlayer),
                "尝试改名为 | " + current);
            BroadcastSubtitle(world, subtitle, 3.0f);
            SDK::UAdvancedSessionsLibrary::SetPlayerName(
                controller, FStringFromUtf8(expected));
        }
    }
}

void DisableFreeOcm(SDK::UWorld* world) {
    SDK::APlayerController* controller = gState.freeOcmController;
    if (!native::IsLiveActor(controller, world)) {
        controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    }

    if (gState.freeOcmHostMode) {
        // WBP_PlayerModels.FreeOcm host-off branch: UnPossess, possess the
        // stored player-0 pawn, EnableInput, then destroy BP_SEFREEOCM.
        if (controller) {
            controller->UnPossess();
            if (native::IsLiveActor(gState.freeOcmBackPawn, world)) {
                controller->Possess(gState.freeOcmBackPawn);
                gState.freeOcmBackPawn->EnableInput(controller);
            }
        }
        if (native::IsLiveActor(gState.freeOcmPawn, world)) {
            gState.freeOcmPawn->K2_DestroyActor();
        }
    } else {
        // BP_SE_FLY_FREEOCM.ReceiveEndPlay restores player 0 directly.  The
        // client branch never possesses a spectator pawn.
        SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        SDK::ACharacter* character = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
        if (pawn) pawn->SetReplicateMovement(true);
        if (controller) controller->SetReplicateMovement(true);
        if (character && character->CharacterMovement) {
            character->CharacterMovement->SetMovementMode(
                SDK::EMovementMode::MOVE_Walking, 0);
        }
        if (pawn) {
            pawn->SetActorEnableCollision(true);
            pawn->SetActorHiddenInGame(false);
        }
    }

    gState.freeOcmBackPawn = nullptr;
    gState.freeOcmPawn = nullptr;
    gState.freeOcmController = nullptr;
    gState.freeOcmHostMode = false;
}

bool EnableFreeOcm(SDK::UWorld* world) {
    SDK::APlayerController* controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    if (!controller || !pawn) return false;

    gState.freeOcmController = controller;
    gState.freeOcmBackPawn = pawn;
    gState.freeOcmHostMode = SDK::UKismetSystemLibrary::IsServer(world);

    if (gState.freeOcmHostMode) {
        // Host branch of WBP_PlayerModels.FreeOcm. BP_SEFREEOCM is replaced by
        // a native SpectatorPawn, but its authored Owner is still None and the
        // same complete player-0 transform is used.
        SDK::AActor* spawned = native::SpawnActor(
            world, "/Script/Engine.SpectatorPawn",
            pawn->K2_GetActorLocation(), pawn->K2_GetActorRotation(),
            pawn->GetActorScale3D(), nullptr);
        if (!spawned || !spawned->IsA(SDK::ASpectatorPawn::StaticClass())) {
            gState.freeOcmBackPawn = nullptr;
            gState.freeOcmController = nullptr;
            gState.freeOcmHostMode = false;
            return false;
        }
        gState.freeOcmPawn = static_cast<SDK::ASpectatorPawn*>(spawned);
        // BP_SEFREEOCM.BeginPlay plus the widget's post-spawn assignments.
        gState.freeOcmPawn->SetActorEnableCollision(false);
        gState.freeOcmPawn->SetActorHiddenInGame(true);
        controller->UnPossess();
        controller->Possess(gState.freeOcmPawn);
        // The original Blueprint now calls DisableInput on
        // GetPlayerCharacter(0). Because player 0 owns a SpectatorPawn, that
        // lookup is null and the call is intentionally a no-op.
        return true;
    }

    // Non-host branch replaces BP_SE_FLY_FREEOCM.ReceiveBeginPlay exactly.
    pawn->SetReplicateMovement(false);
    controller->SetReplicateMovement(false);
    SDK::ACharacter* character = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
    if (character && character->CharacterMovement) {
        character->CharacterMovement->SetMovementMode(
            SDK::EMovementMode::MOVE_None, 0);
    }
    pawn->SetActorEnableCollision(false);
    pawn->SetActorHiddenInGame(true);
    return true;
}

void ProcessFreeOcmMovement(SDK::UWorld* world, float deltaSeconds) {
    if (!world || !gState.toggles["legacy.WBP_PlayerModels.Button_8"] ||
        gState.freeOcmHostMode) {
        return;
    }

    SDK::APlayerController* controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    SDK::ACharacter* character = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
    if (!controller || !pawn || !character || !character->CharacterMovement) {
        return;
    }
    SDK::APlayerCameraManager* camera = controller->PlayerCameraManager;
    if (!camera) return;

    // BP_SE_FLY_FREEOCM has Speed=50 and evaluates all six keys independently.
    // Normal_Teleport ignores the supplied rotation and performs
    // K2_SetActorLocation(Sweep=false, Teleport=true).
    const float distance = std::max(0.0f, deltaSeconds) * 50.0f * 50.0f;
    auto move = [&](const SDK::FVector& delta) {
        SDK::FHitResult hit{};
        pawn->K2_SetActorLocation(
            pawn->K2_GetActorLocation() + delta, false, &hit, true);
    };
    if (IsKeyDown(controller, L"W")) move(camera->GetActorForwardVector() * distance);
    if (IsKeyDown(controller, L"S")) move(camera->GetActorForwardVector() * -distance);
    if (IsKeyDown(controller, L"D")) move(camera->GetActorRightVector() * distance);
    if (IsKeyDown(controller, L"A")) move(camera->GetActorRightVector() * -distance);
    if (IsKeyDown(controller, L"SpaceBar")) move(camera->GetActorUpVector() * distance);
    if (IsKeyDown(controller, L"LeftControl")) move(camera->GetActorUpVector() * -distance);
}

void ProcessFreeOcmInteraction(SDK::UWorld* world) {
    if (!world || !gState.toggles["legacy.WBP_PlayerModels.Button_8"] ||
        !gState.freeOcmHostMode) {
        return;
    }
    if (!native::IsLiveActor(gState.freeOcmPawn, world)) return;

    SDK::APlayerController* controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller || controller->K2_GetPawn() != gState.freeOcmPawn) return;

    SDK::FKey useKey{};
    useKey.KeyName = SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(L"F"));
    if (!controller->WasInputKeyJustPressed(useKey)) return;

    SDK::FHitResult hit{};
    if (!ActorCardCrosshairTrace(world, controller, &hit)) return;
    SDK::AActor* hitActor = hit.Actor.Get();
    if (!native::IsLiveActor(hitActor, world) ||
        !hitActor->IsA(SDK::AInteractableActor::StaticClass()) ||
        hit.Distance >= 200.0f) {
        return;
    }

    // BP_SEFREEOCM calls OnActorUsed(GetPlayerCharacter(0)) after the
    // controller has possessed a SpectatorPawn. Preserve the resulting null
    // object parameter instead of substituting the saved original pawn.
    SDK::ACharacter* instigator = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
    (void)native::InvokeObject(hitActor, "OnActorUsed", instigator);
}

void ProcessInfiniteInteraction(SDK::UWorld* world) {
    if (!world || !gState.toggles["legacy.WBP_PlayerModels.Button_4"]) return;
    SDK::APlayerController* controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller) return;
    SDK::FKey useKey{};
    useKey.KeyName = SDK::UKismetStringLibrary::Conv_StringToName(SDK::FString(L"F"));
    if (!controller->WasInputKeyJustPressed(useKey)) return;

    // BP_SE_LongInteract intentionally handles only hits farther than the
    // game's normal 200-unit range. Near interactions are left to the game so
    // one key press cannot execute the same interaction twice.
    SDK::FHitResult trace{};
    if (!ActorCardCrosshairTrace(world, controller, &trace) ||
        trace.Distance <= 200.0f) return;
    SDK::AActor* hit = trace.Actor.Get();
    if (!native::IsLiveActor(hit, world) ||
        !hit->IsA(SDK::AInteractableActor::StaticClass())) return;

    // The Blueprint calls OnActorUsed(GetPlayerCharacter(0)) at the moment of
    // interaction; do not substitute a cached/reordered player-table pawn.
    SDK::ACharacter* character = SDK::UGameplayStatics::GetPlayerCharacter(world, 0);
    (void)native::InvokeObject(hit, "OnActorUsed", character);
}


constexpr const char* kAllowMidgameJoinCommand =
    "legacy.SEMOD_GameControl.CheckBox_AllowMidJoin";
constexpr const char* kAntiLagSharedCommand =
    "legacy.SEMOD_AntiLag.Button_Shared";
constexpr const char* kAntiLagSelfCommand =
    "legacy.SEMOD_AntiLag.Button_Self";
constexpr const char* kProfanityTablePath =
    "/Game/Multiplayer/Chat/ProfanityFilterList.ProfanityFilterList";
constexpr const char* kDefaultProfanityTablePath =
    "/Game/Multiplayer/Chat/ProfanityFilterList.Default_ProfanityFilterList";

bool IsGameVersionAtLeast13(std::string* versionOut = nullptr) {
    const std::string version =
        SDK::UFancyPlatformUtilsLibrary::GetGameVersion().ToString();
    if (versionOut) *versionOut = version;
    if (version.empty()) return false;
    const std::string prefix =
        version.substr(0, std::min<std::size_t>(3, version.size()));
    try {
        return std::stof(prefix) >= 1.29999995f;
    } catch (...) {
        return false;
    }
}

bool ApplyAllowMidgameJoin(
    SDK::UWorld* world,
    bool canJoin,
    std::string* implementationOut = nullptr) {
    // Exact SEMODV3_CreditsMenu branch:
    // GetGameVersion -> Left(3) -> StringToFloat -> >= 1.3.
    std::string version;
    const bool modern = IsGameVersionAtLeast13(&version);

    if (modern) {
        // Exact modern ModActor::UpdateGameCanJoin implementation from the
        // source Blueprint: LoadAsset_Blocking on the Lobby_GS class default
        // object and invoke Lobby_GS_C::UpdateCanJoin(CanJoin).
        SDK::UObject* lobbyDefault = native::LoadObject(
            "/Game/Multiplayer/Lobby_GS.Default__Lobby_GS_C");
        SDK::UClass* lobbyClass = lobbyDefault
            ? SDK::ALobby_GS_C::StaticClass()
            : nullptr;
        if (!lobbyDefault || !lobbyClass || !lobbyDefault->IsA(lobbyClass)) {
            LogWarning(
                "Allow-midgame-join could not resolve Default__Lobby_GS_C (game version %s).",
                version.c_str());
            return false;
        }
        if (!native::InvokeBool(lobbyDefault, "UpdateCanJoin", canJoin)) {
            LogWarning("Allow-midgame-join failed to invoke Lobby_GS_C::UpdateCanJoin.");
            return false;
        }
        if (implementationOut) *implementationOut = "Lobby_GS_C::UpdateCanJoin";
    } else {
        // Exact legacy CreditsMenu branch (< 1.3): GetGameMode, cast to
        // MP_GameMode_C, then UpdateCanJoin(bool). The current SDK no longer
        // exposes that bool in the typed wrapper, so invoke the UFunction
        // dynamically to preserve the original Blueprint ABI for old builds.
        if (!world) return false;
        SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
        if (!gameMode || !gameMode->IsA(SDK::AMP_GameMode_C::StaticClass())) {
            return false;
        }
        if (!native::InvokeBool(gameMode, "UpdateCanJoin", canJoin)) {
            return false;
        }
        if (implementationOut) *implementationOut = "MP_GameMode_C::UpdateCanJoin";
    }

    gState.midJoinAppliedWorld = world;
    gState.midJoinAppliedValue = canJoin;
    gState.midJoinApplyValid = true;
    LogInfo(
        "Allow mid-game join applied: enabled=%s, game_version=%s, implementation=%s.",
        canJoin ? "true" : "false",
        version.empty() ? "unknown" : version.c_str(),
        implementationOut ? implementationOut->c_str() : (modern ? "Lobby_GS_C" : "MP_GameMode_C"));
    return true;
}

bool SupportsLegacyChineseRoomNameFix(std::string* versionOut) {
    const std::string version = SDK::UFancyPlatformUtilsLibrary::GetGameVersion().ToString();
    if (versionOut) *versionOut = version;
    if (version.empty()) return false;
    std::string prefix = version.substr(0, std::min<std::size_t>(3, version.size()));
    try {
        return std::stof(prefix) < 1.29999995f;
    } catch (...) {
        return false;
    }
}

void EnforceChineseRoomNameVersionGate() {
    if (gState.chineseRoomNameVersionGateChecked) return;

    std::string version;
    const bool supported = SupportsLegacyChineseRoomNameFix(&version);
    gState.chineseRoomNameVersionGateChecked = true;
    if (supported) return;

    const char* const command = "legacy.WBP_ModOPTSettings.CheckBox_2";
    auto it = gState.toggles.find(command);
    if (it != gState.toggles.end() && it->second) {
        // Versions >= 1.3 no longer need the legacy server-name repair.  If a
        // persisted older setting was still enabled, execute its authored
        // disable cleanup once and persist the cleared toggle.
        it->second = false;
        gState.pendingRoomNameWidgets.clear();
        gState.completedRoomNameWidgets.clear();
        gState.roomNameWorld = nullptr;
        gState.roomNameCursor = 0;
        steam_lobby::Reset();
        PersistNativeSettingsIfChanged(true);
        LogInfo(
            "Disabled legacy Chinese room-name fix for unsupported game version %s.",
            version.empty() ? "unknown" : version.c_str());
    }
}

bool IsLiveServerButtonProtected(SDK::UW_ServerButton_C* button) noexcept {
    __try {
        if (!button || !SDK::UObject::GObjects) return false;
        if (button->Index < 0 || button->Index >= SDK::UObject::GObjects->Num()) return false;
        return SDK::UObject::GObjects->GetByIndex(button->Index) == button &&
            button->IsA(SDK::UW_ServerButton_C::StaticClass());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint64_t ParseLobbyIdText(const std::string& text) {
    if (text.empty()) return 0;
    try {
        std::size_t parsed = 0;
        const std::uint64_t decimal = std::stoull(text, &parsed, 10);
        if (parsed == text.size()) return decimal;
    } catch (...) {
    }
    try {
        return std::stoull(text, nullptr, 16);
    } catch (...) {
        return 0;
    }
}

std::uint64_t ParseLobbyId(const SDK::FString& value) {
    return ParseLobbyIdText(value.ToString());
}

std::string SteamServerBrowserJson() {
    const auto& state = gState.steamServerBrowser;
    std::ostringstream out;
    out << "\"revision\":" << state.revision
        << ",\"backend\":\"steam\""
        << ",\"searching\":" << (state.searching ? "true" : "false")
        << ",\"joining\":" << (state.joining ? "true" : "false")
        << ",\"error\":\"" << JsonEscape(state.error) << "\""
        << ",\"transport\":\"Steam API / ISteamMatchmaking\""
        << ",\"search_max_results\":" << state.searchMaxResults
        << ",\"search_name\":\"" << JsonEscape(state.searchLobbyName) << "\""
        << ",\"search_min_max_players\":" << state.searchMinMaxPlayers
        << ",\"search_max_max_players\":" << state.searchMaxMaxPlayers
        << ",\"raw_result_count\":" << state.servers.size()
        << ",\"filtered_result_count\":" << state.servers.size()
        << ",\"servers\":[";
    for (std::size_t i = 0; i < state.servers.size(); ++i) {
        if (i) out << ',';
        const auto& entry = state.servers[i];
        const std::int64_t maxPlayers = entry.publishedMaxPlayers > 0
            ? entry.publishedMaxPlayers : std::max(0, entry.memberLimit);
        out << '{'
            << "\"backend\":\"steam\""
            << ",\"session_id\":\"" << entry.lobbyId << "\""
            << ",\"lobby_id\":\"" << entry.lobbyId << "\""
            << ",\"name\":\"" << JsonEscape(entry.lobbyName) << "\""
            << ",\"lobby_name\":\"" << JsonEscape(entry.lobbyName) << "\""
            << ",\"base_session_type\":\"" << JsonEscape(entry.baseSessionType) << "\""
            << ",\"platform\":\"" << JsonEscape(entry.platform) << "\""
            << ",\"connection\":\"" << JsonEscape(entry.connection) << "\""
            << ",\"current_players\":" << std::max(0, entry.memberCount)
            << ",\"max_players\":" << maxPlayers
            << ",\"real_max_members\":" << std::max(0, entry.memberLimit)
            << ",\"ping_ms\":" << entry.pingMs
            << ",\"build_id\":" << entry.buildId
            << ",\"crossplay\":" << (entry.crossplay ? "true" : "false")
            << ",\"private\":" << (entry.privateLobby ? "true" : "false")
            << ",\"join_allowed\":" << (entry.joinAllowed ? "true" : "false")
            << ",\"owner_name\":\"" << JsonEscape(entry.ownerName) << "\""
            << ",\"owner_id\":\"" << entry.ownerSteamId << "\""
            << ",\"owner_steam_id\":\"" << entry.ownerSteamId << "\""
            << ",\"address\":\"" << JsonEscape(entry.address) << "\""
            << ",\"extra\":" << (entry.extra ? "true" : "false")
            << '}';
    }
    out << "]";
    return out.str();
}

std::string NormalizeEosSessionLookupId(std::string value) {
    value = TrimAsciiWhitespace(std::move(value));
    for (char& ch : value) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte < 0x80) ch = static_cast<char>(std::tolower(byte));
    }
    return value;
}

bool EosGameJoinTargetMatchesId(const EosGameJoinState& join,
                                const std::string& candidate) {
    const std::string normalized = NormalizeEosSessionLookupId(candidate);
    if (normalized.empty()) return false;
    const auto matches = [&normalized](const std::string& target) {
        return !target.empty() &&
            NormalizeEosSessionLookupId(target) == normalized;
    };
    return matches(join.eosSessionId) ||
        matches(join.baseSessionId) ||
        matches(join.lobbyId);
}

std::string NormalizeEosOwnerIdentity(const std::string& value) {
    const std::string puid = ExtractEosProductUserId(value);
    if (!puid.empty()) return NormalizeEosSessionLookupId(puid);
    return NormalizeEosSessionLookupId(value);
}

bool EosGameJoinTargetMatchesOwner(const EosGameJoinState& join,
                                   const std::string& candidate) {
    if (join.ownerId.empty() || candidate.empty()) return false;
    const std::string target = NormalizeEosOwnerIdentity(join.ownerId);
    const std::string actual = NormalizeEosOwnerIdentity(candidate);
    return !target.empty() && target == actual;
}

bool EosGameJoinTextEquals(const std::string& lhs, const std::string& rhs) {
    if (lhs.empty() || rhs.empty()) return false;
    return NormalizeEosSessionLookupId(lhs) == NormalizeEosSessionLookupId(rhs);
}

struct EosGameJoinCandidateScore final {
    int score = -1;
    bool identityAnchor = false;
    std::string sessionId;
    std::string matchedBy;
};

EosGameJoinCandidateScore ScoreEosGameJoinCandidate(
    const EosGameJoinState& join,
    const SDK::FBlueprintSessionResult& result) {
    EosGameJoinCandidateScore scored;

    SDK::FString sessionIdText;
    SDK::UAdvancedSessionsLibrary::GetSessionID_AsString(result, &sessionIdText);
    scored.sessionId = TrimAsciiWhitespace(sessionIdText.ToString());

    SDK::TArray<SDK::FSessionPropertyKeyPair> settings;
    SDK::UAdvancedSessionsLibrary::GetExtraSettings(result, &settings);
    const std::string mappedId = CurrentSessionStringSetting(
        settings,
        {"EOSSESSIONID", "EosSessionId", "BASESESSIONID", "BaseSessionId",
         "SESSIONID", "SessionId", "LOBBYID", "LobbyId"});
    const std::string ownerRaw = CurrentSessionStringSetting(
        settings,
        {"OWNINGUSERID", "OwningUserId", "OWNERID", "OwnerID",
         "HOSTUSERID", "HostUserId"});
    const std::string ownerName = CurrentSessionStringSetting(
        settings,
        {"OWNINGUSERNAME", "OwningUserName", "OWNERNAME", "OwnerName",
         "HOSTNAME", "HostName"});
    const std::string lobbyCode = CurrentSessionStringSetting(
        settings, {"LOBBYCODE", "LobbyCode", "LobbyCode_s"});
    const std::string address = CurrentSessionStringSetting(
        settings, {"ADDRESS", "Address", "CONNECTSTRING", "ConnectString",
                   "CONNECTION", "Connection"});

    int buildId = 0;
    SDK::UAdvancedSessionsLibrary::GetUniqueBuildID(result, &buildId);

    int score = 0;
    if (EosGameJoinTargetMatchesId(join, scored.sessionId)) {
        score += 1000;
        scored.identityAnchor = true;
        scored.matchedBy = "session_id";
    }
    if (EosGameJoinTargetMatchesId(join, mappedId)) {
        score += 900;
        scored.identityAnchor = true;
        if (scored.matchedBy.empty()) scored.matchedBy = "mapped_session_id";
    }
    if (EosGameJoinTargetMatchesOwner(join, ownerRaw) ||
        EosGameJoinTargetMatchesOwner(join, address) ||
        EosGameJoinTargetMatchesOwner(join, scored.sessionId)) {
        score += 500;
        scored.identityAnchor = true;
        if (scored.matchedBy.empty()) scored.matchedBy = "owner_puid";
    }
    if (EosGameJoinTextEquals(join.lobbyCode, lobbyCode)) {
        score += 300;
        scored.identityAnchor = true;
        if (scored.matchedBy.empty()) scored.matchedBy = "lobby_code";
    }
    if (EosGameJoinTextEquals(join.address, address)) {
        score += 220;
        scored.identityAnchor = true;
        if (scored.matchedBy.empty()) scored.matchedBy = "address";
    }
    if (EosGameJoinTextEquals(join.ownerName, ownerName)) score += 80;
    if (join.buildId != 0 && buildId == join.buildId) score += 40;

    // Build/name alone are never sufficient: a fallback must still prove it
    // belongs to the selected EOS row through Session/Lobby/Owner/Address.
    if (!scored.identityAnchor) return scored;
    scored.score = score;
    if (scored.sessionId.empty()) scored.sessionId = mappedId;
    return scored;
}

void SetEosGameJoinError(std::string error) {
    auto& join = gState.eosGameJoin;
    join.searchingLiveSession = false;
    join.joining = false;
    join.searchFlow = nullptr;
    join.error = std::move(error);
    ++join.revision;
}

bool DispatchGameOwnedEosFancyJoin(
    SDK::UWorld* world,
    const SDK::FBlueprintSessionResult& result,
    const std::string& resolvedSessionId) {
    auto& join = gState.eosGameJoin;
    if (!world) {
        SetEosGameJoinError("eos_game_world_missing_before_join");
        return false;
    }
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller) {
        SetEosGameJoinError("eos_game_player_controller_missing_before_join");
        return false;
    }
    if (!SDK::UAdvancedSessionsLibrary::IsValidSession(result)) {
        SetEosGameJoinError("eos_game_live_session_result_invalid");
        return false;
    }

    // This is the important ownership boundary: FancyJoinSession resolves the
    // selected FBlueprintSessionResult through ETB's already initialized
    // OnlineSubsystemEOS.  The auxiliary EOS Platform is discovery/advertising
    // only and is never asked to join the gameplay lobby.
    SDK::UFancyJoinSessionCallbackProxy* proxy =
        SDK::UFancyJoinSessionCallbackProxy::FancyJoinSession(
            world,
            controller,
            result,
            FNameFromUtf8("GameSession"),
            FNameFromUtf8("CAN_JOIN"));
    if (!proxy) {
        SetEosGameJoinError("eos_game_fancy_join_proxy_create_failed");
        return false;
    }

    // Calling a Blueprint async-proxy factory from native code does not run
    // the proxy automatically. K2 normally emits Activate() for us; because
    // SEMOD invokes the factory directly we must do the same explicitly.
    // This keeps the actual JoinSession operation entirely inside the game's
    // already initialized OnlineSubsystemEOS instance.
    proxy->Activate();

    join.searchingLiveSession = false;
    join.joining = true;
    join.searchFlow = nullptr;
    join.joinDispatchedAt = MonotonicSeconds();
    join.startWorld = world;
    join.error.clear();
    ++join.revision;
    LogInfo(
        "EOS browser handoff to game OnlineSubsystemEOS: lobby=%s eos_session=%s base_session=%s resolved_session=%s.",
        join.lobbyId.c_str(), join.eosSessionId.c_str(),
        join.baseSessionId.c_str(), resolvedSessionId.c_str());
    return true;
}

bool HandleGameOwnedEosSearchSuccess(
    SDK::UWorld* world,
    SDK::UBP_FindSessionFlow_C* flow,
    const SDK::TArray<SDK::FBlueprintSessionResult>& results) {
    auto& join = gState.eosGameJoin;
    if (!join.searchingLiveSession || !flow || flow != join.searchFlow) {
        return false;
    }

    // First preserve the zero-risk exact-ID path. This avoids extra reflection
    // work for normal ETB/EOS sessions and SEMOD aliases whose mapped SessionId
    // is visible directly in the game-owned search result.
    for (int index = 0; index < results.Num(); ++index) {
        if (!results.IsValidIndex(index)) continue;
        const SDK::FBlueprintSessionResult& result = results[index];
        SDK::FString sessionIdText;
        SDK::UAdvancedSessionsLibrary::GetSessionID_AsString(result, &sessionIdText);
        const std::string sessionId = TrimAsciiWhitespace(sessionIdText.ToString());
        if (!EosGameJoinTargetMatchesId(join, sessionId)) continue;
        return DispatchGameOwnedEosFancyJoin(world, result, sessionId);
    }

    // EOS OSS does not guarantee that an auxiliary LobbyId is the same string
    // as the game's live SessionId. Score the live results using only metadata
    // that can prove identity of the selected row. Owner PUID / LobbyCode /
    // Address are valid identity anchors; BuildId and owner name merely refine
    // an already anchored candidate and can never select a room by themselves.
    int bestIndex = -1;
    EosGameJoinCandidateScore best;
    bool bestTied = false;
    for (int index = 0; index < results.Num(); ++index) {
        if (!results.IsValidIndex(index)) continue;
        const auto scored = ScoreEosGameJoinCandidate(join, results[index]);
        if (scored.score < 0) continue;
        if (bestIndex < 0 || scored.score > best.score) {
            bestIndex = index;
            best = scored;
            bestTied = false;
        } else if (scored.score == best.score) {
            bestTied = true;
        }
    }

    if (bestIndex >= 0 && !bestTied && results.IsValidIndex(bestIndex)) {
        LogInfo(
            "Game-owned EOS live search resolved browser row by %s: score=%d result=%d/%d lobby=%s owner=%s session=%s.",
            best.matchedBy.empty() ? "metadata" : best.matchedBy.c_str(),
            best.score, bestIndex, results.Num(), join.lobbyId.c_str(),
            join.ownerId.c_str(), best.sessionId.c_str());
        return DispatchGameOwnedEosFancyJoin(
            world, results[bestIndex], best.sessionId);
    }

    if (bestIndex >= 0 && bestTied) {
        LogWarning(
            "Game-owned EOS live search produced ambiguous metadata matches: score=%d results=%d lobby=%s owner=%s; refusing unsafe first-result join.",
            best.score, results.Num(), join.lobbyId.c_str(), join.ownerId.c_str());
    } else {
        LogWarning(
            "Game-owned EOS live search could not resolve selected browser row: results=%d lobby=%s eos_session=%s base_session=%s owner=%s code=%s.",
            results.Num(), join.lobbyId.c_str(), join.eosSessionId.c_str(),
            join.baseSessionId.c_str(), join.ownerId.c_str(), join.lobbyCode.c_str());
    }
    SetEosGameJoinError("eos_game_live_session_not_found");
    return true;
}

bool StartGameOwnedEosJoin(
    SDK::UWorld* world,
    const eos_lobby::ServerInfo& target) {
    auto& join = gState.eosGameJoin;
    if (!world || !world->OwningGameInstance) {
        SetEosGameJoinError("eos_game_world_or_game_instance_missing");
        return false;
    }
    if (!SDK::UGameplayStatics::GetPlayerController(world, 0)) {
        SetEosGameJoinError("eos_game_player_controller_missing");
        return false;
    }

    SDK::UObject* spawned = SDK::UGameplayStatics::SpawnObject(
        SDK::TSubclassOf<SDK::UObject>(SDK::UBP_FindSessionFlow_C::StaticClass()),
        world->OwningGameInstance);
    if (!spawned || !spawned->IsA(SDK::UBP_FindSessionFlow_C::StaticClass())) {
        SetEosGameJoinError("eos_game_find_session_flow_spawn_failed");
        return false;
    }
    auto* flow = static_cast<SDK::UBP_FindSessionFlow_C*>(spawned);

    join.searchingLiveSession = true;
    join.joining = false;
    join.requestStartedAt = MonotonicSeconds();
    join.joinDispatchedAt = 0.0;
    join.startWorld = world;
    join.searchFlow = flow;
    join.error.clear();
    join.resultKey = target.resultKey;
    join.lobbyId = target.lobbyId;
    join.eosSessionId = target.eosSessionId;
    join.baseSessionId = target.baseSessionId;
    join.lobbyCode = target.lobbyCode;
    join.lobbyName = target.lobbyName;
    join.ownerId = target.ownerId;
    join.ownerName = target.ownerName;
    join.address = target.address;
    join.buildId = target.buildId;
    ++join.revision;

    // Run the exact authored search flow. QueueFancyUserFlow gives the object a
    // subsystem owner/GC lifetime; BudgeFlow starts it promptly without any
    // synchronous wait in the Fluent UI request path.
    SDK::UFancyUserFlowSubsystem::QueueFancyUserFlow(world, flow);
    SDK::UFancyUserFlowSubsystem::BudgeFlow(world, flow);
    LogInfo(
        "EOS browser requested game-owned live session resolution: result=%s lobby=%s eos_session=%s base_session=%s.",
        join.resultKey.c_str(), join.lobbyId.c_str(),
        join.eosSessionId.c_str(), join.baseSessionId.c_str());
    return true;
}

void ProcessEosGameJoinMaintenance(SDK::UWorld* world, double nowSeconds) {
    auto& join = gState.eosGameJoin;
    if (!join.searchingLiveSession && !join.joining) return;

    if (join.startWorld && world && world != join.startWorld && join.joining) {
        join.joining = false;
        join.searchFlow = nullptr;
        join.error.clear();
        ++join.revision;
        LogInfo("Game-owned EOS join reached a new UWorld; join handoff completed.");
        return;
    }

    if (join.searchingLiveSession && join.requestStartedAt > 0.0 &&
        nowSeconds - join.requestStartedAt >= 15.0) {
        SetEosGameJoinError("eos_game_live_session_search_timeout");
        return;
    }
    if (join.joining && join.joinDispatchedAt > 0.0 &&
        nowSeconds - join.joinDispatchedAt >= 25.0) {
        SetEosGameJoinError("eos_game_fancy_join_timeout");
    }
}

std::string EosServerBrowserJson() {
    const eos_lobby::Snapshot state = eos_lobby::Service::Instance().GetSnapshot();
    const auto& gameJoin = gState.eosGameJoin;
    const bool joining = state.joining;
    const std::string error = state.error;
    const std::string transport =
        "EOS SDK direct discovery + UE console open EOS:{PUID}:GameNetDriver:26";
    std::ostringstream out;
    out << "\"revision\":" << (state.revision + gameJoin.revision)
        << ",\"backend\":\"eos\""
        << ",\"searching\":" << (state.searching ? "true" : "false")
        << ",\"joining\":" << (joining ? "true" : "false")
        << ",\"game_join_phase\":\"console_open\""
        << ",\"initialized\":" << (state.initialized ? "true" : "false")
        << ",\"authenticated\":" << (state.authenticated ? "true" : "false")
        << ",\"proxy_running\":" << (state.proxyRunning ? "true" : "false")
        << ",\"local_product_user_id\":\"" << JsonEscape(state.localProductUserId) << "\""
        << ",\"error\":\"" << JsonEscape(error) << "\""
        << ",\"transport\":\"" << JsonEscape(transport) << "\""
        << ",\"reserved_lobby_slots\":" << state.reservedLobbySlots
        << ",\"search_max_results\":" << state.searchMaxResults
        << ",\"search_name\":\"" << JsonEscape(state.searchLobbyName) << "\""
        << ",\"search_min_max_players\":" << state.searchMinMaxPlayers
        << ",\"search_max_max_players\":" << state.searchMaxMaxPlayers
        << ",\"raw_result_count\":" << state.rawSearchResultCount
        << ",\"copied_result_count\":" << state.copiedSearchResultCount
        << ",\"parsed_result_count\":" << state.parsedSearchResultCount
        << ",\"filtered_result_count\":" << state.servers.size()
        << ",\"servers\":[";
    for (std::size_t i = 0; i < state.servers.size(); ++i) {
        if (i) out << ',';
        const auto& entry = state.servers[i];
        out << '{'
            << "\"backend\":\"eos\""
            << ",\"session_id\":\"" << JsonEscape(
                entry.resultKey.empty() ? entry.lobbyId : entry.resultKey) << "\""
            << ",\"lobby_id\":\"" << JsonEscape(entry.lobbyId) << "\""
            << ",\"name\":\"" << JsonEscape(entry.lobbyName) << "\""
            << ",\"lobby_name\":\"" << JsonEscape(entry.lobbyName) << "\""
            << ",\"eos_session_id\":\"" << JsonEscape(entry.eosSessionId) << "\""
            << ",\"base_session_id\":\"" << JsonEscape(entry.baseSessionId) << "\""
            << ",\"lobby_code\":\"" << JsonEscape(entry.lobbyCode) << "\""
            << ",\"base_session_type\":\"" << JsonEscape(entry.baseSessionType) << "\""
            << ",\"platform\":\"" << JsonEscape(entry.platform) << "\""
            << ",\"connection\":\"" << JsonEscape(entry.connection) << "\""
            << ",\"current_players\":" << entry.currentPlayers
            << ",\"max_players\":" << entry.maxPlayers
            << ",\"real_max_members\":" << entry.realMaxMembers
            << ",\"ping_ms\":" << entry.pingMs
            << ",\"build_id\":" << entry.buildId
            << ",\"crossplay\":" << (entry.crossplay ? "true" : "false")
            << ",\"private\":" << (entry.privateLobby ? "true" : "false")
            << ",\"join_allowed\":" << (entry.joinAllowed ? "true" : "false")
            << ",\"owner_name\":\"" << JsonEscape(entry.ownerName) << "\""
            << ",\"owner_id\":\"" << JsonEscape(entry.ownerId) << "\""
            << ",\"address\":\"" << JsonEscape(entry.address) << "\""
            << ",\"extra\":" << (entry.extra ? "true" : "false")
            << ",\"managed\":" << (entry.managed ? "true" : "false")
            << '}';
    }
    out << "],\"managed_lobbies\":[";
    for (std::size_t i = 0; i < state.managedLobbies.size(); ++i) {
        if (i) out << ',';
        const auto& lobby = state.managedLobbies[i];
        out << '{'
            << "\"lobby_id\":\"" << JsonEscape(lobby.lobbyId) << "\""
            << ",\"lobby_name\":\"" << JsonEscape(lobby.lobbyName) << "\""
            << ",\"lobby_code\":\"" << JsonEscape(lobby.lobbyCode) << "\""
            << ",\"current_players\":" << lobby.currentPlayers
            << ",\"max_players\":" << lobby.maxPlayers
            << ",\"real_max_members\":" << lobby.realMaxMembers
            << ",\"state\":\"" << JsonEscape(lobby.state) << "\""
            << ",\"mapped_session_id\":\"" << JsonEscape(lobby.mappedSessionId) << "\""
            << ",\"mapped_owner_puid\":\"" << JsonEscape(lobby.mappedOwnerProductUserId) << "\""
            << ",\"mapped_address\":\"" << JsonEscape(lobby.mappedAddress) << "\""
            << '}';
    }
    out << ']';
    return out.str();
}

void StartSteamServerSearch(const steam_lobby::LobbySearchOptions& requested) {
    auto options = requested;
    options.maxResults = std::clamp(options.maxResults, 1, 9999);
    options.minMaxPlayers = std::clamp(options.minMaxPlayers, 0, 2100000000);
    options.maxMaxPlayers = std::clamp(options.maxMaxPlayers, 0, 2100000000);
    if (options.minMaxPlayers > 0 && options.maxMaxPlayers > 0 &&
        options.minMaxPlayers > options.maxMaxPlayers) {
        std::swap(options.minMaxPlayers, options.maxMaxPlayers);
    }

    auto& state = gState.steamServerBrowser;
    state.searching = true;
    state.error.clear();
    state.searchStartedAt = MonotonicSeconds();
    state.searchMaxResults = options.maxResults;
    state.searchLobbyName = options.lobbyName;
    state.searchMinMaxPlayers = options.minMaxPlayers;
    state.searchMaxMaxPlayers = options.maxMaxPlayers;
    ++state.revision;

    LogInfo(
        "Direct Steam native lobby search: max_results=%d name_exact=%s min_max_players=%d max_max_players=%d.",
        options.maxResults,
        options.lobbyName.empty() ? "<none>" : options.lobbyName.c_str(),
        options.minMaxPlayers, options.maxMaxPlayers);

    steam_lobby::RequestLobbyList(
        options,
        [](std::vector<steam_lobby::LobbyInfo> lobbies) {
            auto& current = gState.steamServerBrowser;
            current.servers = std::move(lobbies);
            current.searching = false;
            current.searchStartedAt = 0.0;
            current.error.clear();
            ++current.revision;
            LogInfo(
                "Direct Steam native lobby search complete: %zu lobbies, sdk_result_cap=%d.",
                current.servers.size(), current.searchMaxResults);
        });
}


void StartSteamServerJoin(std::uint64_t lobbyId) {
    auto& state = gState.steamServerBrowser;
    state.joining = true;
    state.error.clear();
    state.joinStartedAt = MonotonicSeconds();
    ++state.revision;
    steam_lobby::JoinLobby(lobbyId,
        [lobbyId](bool ok, std::string error, steam_lobby::LobbyInfo info) {
            auto& current = gState.steamServerBrowser;
            current.joining = false;
            current.joinStartedAt = 0.0;
            if (!ok) {
                current.error = error.empty() ? "steam_lobby_join_failed" : std::move(error);
            } else if (info.connectAddress.empty()) {
                current.error = "steam_lobby_connect_address_missing";
            } else {
                current.error.clear();
                current.pendingTravelLobbyId = lobbyId;
                current.pendingTravelAddress = std::move(info.connectAddress);
            }
            ++current.revision;
        });
}

bool TravelLocalPlayerToServer(SDK::UWorld* world, const std::string& address) {
    if (!world || address.empty()) return false;
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller) return false;

    // Reuse ETB's proven native console-travel entry.  The caller supplies the
    // exact transport URL (for example EOS:{PUID}:GameNetDriver:26); SEMOD only
    // executes `open <url>` through the local player controller and never
    // reconstructs a Blueprint SessionResult on this path.
    SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
        world, FStringFromUtf8("open " + address), controller);
    return true;
}

void ProcessServerBrowserPendingTravel(SDK::UWorld* world) {
    if (!world) return;

    auto& steam = gState.steamServerBrowser;
    if (!steam.pendingTravelAddress.empty()) {
        if (TravelLocalPlayerToServer(world, steam.pendingTravelAddress)) {
            LogInfo("Direct Steam lobby join travelling through SteamNetDriver: lobby=%llu address=%s.",
                static_cast<unsigned long long>(steam.pendingTravelLobbyId),
                steam.pendingTravelAddress.c_str());
            steam.pendingTravelAddress.clear();
            steam.pendingTravelLobbyId = 0;
            ++steam.revision;
        }
    }

    // EOS browser joins never consume an auxiliary lobby/loopback bridge here.
    // server.join dispatches the game-native `open EOS:{PUID}:GameNetDriver:26`
    // immediately on the UE game thread.
}

void ProcessChineseRoomNameFix(SDK::UWorld* world, double nowSeconds) {
    if (!world || !gState.toggles["legacy.WBP_ModOPTSettings.CheckBox_2"]) return;
    if (world->GetName().find("MainMenuMap") == std::string::npos) return;
    if (!SupportsLegacyChineseRoomNameFix()) return;

    if (gState.roomNameWorld != world) {
        gState.roomNameWorld = world;
        gState.roomNameCursor = 0;
        gState.pendingRoomNameWidgets.clear();
        gState.completedRoomNameWidgets.clear();
        steam_lobby::Reset();
    }

    steam_lobby::Tick();
    if (nowSeconds - gState.lastRoomNameScanAt < 0.05) return;
    gState.lastRoomNameScanAt = nowSeconds;

    SDK::TArray<SDK::UUserWidget*> widgets;
    SDK::UWidgetBlueprintLibrary::GetAllWidgetsOfClass(
        world,
        &widgets,
        SDK::TSubclassOf<SDK::UUserWidget>(SDK::UW_ServerButton_C::StaticClass()),
        false);
    if (widgets.Num() <= 0) return;

    const std::size_t total = static_cast<std::size_t>(widgets.Num());
    constexpr std::size_t kButtonsPerTick = 5;
    for (std::size_t handled = 0; handled < kButtonsPerTick; ++handled) {
        if (gState.roomNameCursor >= total) gState.roomNameCursor = 0;
        const int index = static_cast<int>(gState.roomNameCursor++);
        if (!widgets.IsValidIndex(index) || !widgets[index] ||
            !widgets[index]->IsA(SDK::UW_ServerButton_C::StaticClass())) continue;
        auto* button = static_cast<SDK::UW_ServerButton_C*>(widgets[index]);
        const std::uintptr_t identity = reinterpret_cast<std::uintptr_t>(button);
        if (gState.pendingRoomNameWidgets.contains(identity) ||
            gState.completedRoomNameWidgets.contains(identity) ||
            !button->TextBlock_ServerName) continue;

        SDK::UTextBlock* nameText = button->TextBlock_ServerName;
        SDK::FSlateFontInfo font = nameText->Font;
        font.Size = 20;
        nameText->SetFont(font);
        const std::string current = nameText->GetText().ToString();
        if (current.find('?') == std::string::npos) {
            gState.completedRoomNameWidgets.insert(identity);
            continue;
        }

        SDK::FString sessionId;
        SDK::UAdvancedSessionsLibrary::GetSessionID_AsString(button->SessionRef, &sessionId);
        const std::uint64_t lobbyId = ParseLobbyId(sessionId);
        if (lobbyId == 0) continue;

        gState.pendingRoomNameWidgets.insert(identity);
        steam_lobby::RequestLobbyHostName(lobbyId, [button, identity](const std::string& hostName) {
            gState.pendingRoomNameWidgets.erase(identity);
            if (hostName.empty() || !IsLiveServerButtonProtected(button) ||
                !button->TextBlock_ServerName) return;
            const std::string display = hostName + "'s game";
            button->TextBlock_ServerName->SetText(
                SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8(display)));
            gState.completedRoomNameWidgets.insert(identity);
            LogInfo("Fixed legacy room host display: lobby widget=%p host=%s.",
                static_cast<void*>(button), hostName.c_str());
        });
    }
}

void DestroyAllFlareProjectiles(SDK::UWorld* world) {
    if (!world) return;
    for (SDK::AActor* actor : WorldActors(world)) {
        if (actor && actor->IsA(SDK::ABP_FlareProjectile_C::StaticClass())) {
            actor->K2_DestroyActor();
        }
    }
}

SDK::AActor* SpawnFlareOtherPlayerController(SDK::UWorld* world) {
    if (!world || !world->AuthorityGameMode) return nullptr;
    if (native::IsLiveActor(gState.flareOtherPlayerController, world)) {
        (void)native::SetBoolProperty(
            gState.flareOtherPlayerController, kAllowEntityPropertyName,
            gState.canFlareEntities);
        return gState.flareOtherPlayerController;
    }
    gState.flareOtherPlayerController = nullptr;
    constexpr const char* kControllerClass =
        "/Game/Mods/SEMOD_P/SEMOD_V2/Other/"
        "BP_Flare_OtherPlayerFLY_Controller."
        "BP_Flare_OtherPlayerFLY_Controller_C";
    SDK::UClass* controllerClass = native::LoadClass(kControllerClass);
    if (!controllerClass) return nullptr;
    SDK::APawn* localPawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    const SDK::FVector location = localPawn
        ? localPawn->K2_GetActorLocation() : SDK::FVector{};
    const SDK::FRotator rotation = localPawn
        ? localPawn->K2_GetActorRotation() : SDK::FRotator{};
    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        location, rotation, SDK::FVector{1.0f, 1.0f, 1.0f});
    SDK::AActor* deferred = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
        world, controllerClass, transform,
        SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn, nullptr);
    if (!deferred) return nullptr;
    // This variable is ExposeOnSpawn in the source Blueprint.
    (void)native::SetBoolProperty(
        deferred, kAllowEntityPropertyName, gState.canFlareEntities);
    SDK::AActor* spawned = SDK::UGameplayStatics::FinishSpawningActor(
        deferred, transform);
    if (!spawned) return nullptr;
    gState.flareOtherPlayerController = spawned;
    return spawned;
}

void DestroyFlareOtherPlayerController(SDK::UWorld* world) {
    if (native::IsLiveActor(gState.flareOtherPlayerController, world)) {
        gState.flareOtherPlayerController->K2_DestroyActor();
    }
    gState.flareOtherPlayerController = nullptr;
}

void ProcessFlarePullController(SDK::UWorld* world, double nowSeconds) {
    (void)nowSeconds;
    if (!world || !gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_10"]) return;
    // The authored feature is implemented by this Blueprint controller Actor.
    // Never run the removed parallel native projectile-pull implementation.
    (void)SpawnFlareOtherPlayerController(world);
}



void ProcessWorldEffects(SDK::UWorld* world, double deltaSeconds, double nowSeconds) {
    if (!world) return;

    if (gState.toggles["legacy.WBP_PlayerPlay.Button"]) {
        // BP_ALLR.R runs every 0.01 seconds and adds MakeRotator(0,0,Speed)
        // to each BPCharacter_Demo.Mesh relative rotation. It rotates only the
        // visible costume mesh, not the Pawn's world transform.
        const float steps = static_cast<float>(
            std::max(1.0, deltaSeconds / kPersistentTickInterval));
        const SDK::FRotator delta{0.0f, gState.rotateSpeed * steps, 0.0f};
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (!demo || !demo->Mesh) continue;
            SDK::FHitResult hit{};
            demo->Mesh->K2_AddRelativeRotation(delta, false, &hit, false);
        }
    }


    // WBP_PlayerModels.烟花防炸人 exact timer semantics:
    // - the button invokes the delegate immediately;
    // - the delegate snapshots every BP_FireworkProjectile_C currently alive;
    // - a latent Delay(0.92) runs before that captured batch is destroyed;
    // - the delegate is also scheduled every 1.0 second while enabled.
    // Keep this separate from OtherMenu.Button_9 (BOOM), which is a one-shot
    // immediate destruction command and never becomes a persistent toggle.
    if (gState.toggles["legacy.WBP_PlayerModels.Button_53"]) {
        if (gState.lastFireworkScanAt <= 0.0 ||
            nowSeconds - gState.lastFireworkScanAt >= 1.0) {
            FireworkDestroyBatch batch;
            batch.destroyAt = nowSeconds + 0.9200000166893005;
            for (SDK::AActor* actor : WorldActors(world)) {
                if (!actor ||
                    !actor->IsA(SDK::ABP_FireworkProjectile_C::StaticClass())) {
                    continue;
                }
                batch.actors.push_back(actor);
            }
            gState.fireworkDestroyBatches.push_back(std::move(batch));
            gState.lastFireworkScanAt = nowSeconds;
        }

        for (auto it = gState.fireworkDestroyBatches.begin();
             it != gState.fireworkDestroyBatches.end();) {
            if (nowSeconds < it->destroyAt) {
                ++it;
                continue;
            }
            for (SDK::AActor* actor : it->actors) {
                if (native::IsLiveActor(actor, world) &&
                    actor->IsA(SDK::ABP_FireworkProjectile_C::StaticClass())) {
                    actor->K2_DestroyActor();
                }
            }
            it = gState.fireworkDestroyBatches.erase(it);
        }
    } else {
        gState.fireworkDestroyBatches.clear();
        gState.lastFireworkScanAt = 0.0;
    }

    ProcessFlarePullController(world, nowSeconds);



    if (gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_11"] &&
        nowSeconds - gState.lastInfiniteFireAt >= 0.01) {
        // Exact `无限开枪` timer body: only refresh an equipped BP_FlareGun_C.
        // It does not call UseItem and it does not affect other held items.
        SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
            ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
            : nullptr;
        if (demo && demo->CurrentItem_Rep && demo->CurrentItem_Rep->Class ==
                SDK::ABP_FlareGun_C::StaticClass()) {
            demo->DestroyEquipItem_SERVER();
            demo->SpawnEquipItem_SERVER(SDK::ABP_FlareGun_C::StaticClass());
        }
        gState.lastInfiniteFireAt = nowSeconds;
    }
}

void ResetDroppedItemScan(SDK::UWorld* world) {
    gState.droppedItemScanWorld = world;
    gState.droppedItemScanLevelIndex = 0;
    gState.droppedItemScanActorIndex = 0;
    gState.droppedItemScanCount = 0;
    gState.droppedItemScanActive = false;
    gState.droppedItemScanActors.clear();
    gState.lastDroppedItemScanSliceAt = 0.0;
}

void ProcessDroppedItemScan(SDK::UWorld* world, double nowSeconds) {
    if (!world) return;
    if (gState.droppedItemScanWorld != world) {
        ResetDroppedItemScan(world);
        gState.lastAntiRoomCrashAt = 0.0;
    }

    // Do not scan the entire world forever merely to refresh an informational
    // counter. Scan only while anti-room-crash is enabled or a UI snapshot has
    // explicitly requested a fresh count. UObject reads remain on game thread,
    // but the worker-served read cache means ordinary polling does not queue a
    // scan task every frame.
    const bool countRequested =
        gDroppedItemCountRequested.exchange(false, std::memory_order_acq_rel);
    if (!gState.antiRoomCrash && !gState.droppedItemScanActive && !countRequested) {
        return;
    }
    if (!gState.droppedItemScanActive) {
        if (nowSeconds - gState.lastAntiRoomCrashAt < 2.0 && !countRequested) return;
        gState.droppedItemScanLevelIndex = 0;
        gState.droppedItemScanActorIndex = 0;
        gState.droppedItemScanCount = 0;
        gState.droppedItemScanActors.clear();
        gState.droppedItemScanActive = true;
    }

    // Keep each game-thread slice bounded, but do not tie progress to the
    // once-per-four-maintenance-phases lane.  At idle this advances at 10 Hz;
    // high-frequency gameplay features are capped at 20 scan slices/second.
    // This makes a several-thousand-Actor map converge in roughly one to two
    // seconds without restoring the old one-frame GetAllActorsOfClass spike.
    if (gState.lastDroppedItemScanSliceAt > 0.0 &&
        nowSeconds >= gState.lastDroppedItemScanSliceAt &&
        nowSeconds - gState.lastDroppedItemScanSliceAt < 0.05) {
        return;
    }
    gState.lastDroppedItemScanSliceAt = nowSeconds;

    constexpr int kActorsPerPump = 256;
    int visited = 0;
    const int levelCount = std::clamp(world->Levels.Num(), 0, 4096);
    while (visited < kActorsPerPump &&
           gState.droppedItemScanLevelIndex < levelCount) {
        const int levelIndex = gState.droppedItemScanLevelIndex;
        if (!world->Levels.IsValidIndex(levelIndex)) {
            ++gState.droppedItemScanLevelIndex;
            gState.droppedItemScanActorIndex = 0;
            continue;
        }
        SDK::ULevel* level = world->Levels[levelIndex];
        if (!level || level->OwningWorld != world) {
            ++gState.droppedItemScanLevelIndex;
            gState.droppedItemScanActorIndex = 0;
            continue;
        }

        const int actorCount = std::clamp(level->Actors.Num(), 0, 1000000);
        while (visited < kActorsPerPump &&
               gState.droppedItemScanActorIndex < actorCount) {
            const int actorIndex = gState.droppedItemScanActorIndex++;
            ++visited;
            if (!level->Actors.IsValidIndex(actorIndex)) continue;
            SDK::AActor* actor = level->Actors[actorIndex];
            if (!actor || actor->IsDefaultObject() ||
                actor->bActorIsBeingDestroyed ||
                !actor->IsA(SDK::ABP_DroppedItem_C::StaticClass())) {
                continue;
            }
            ++gState.droppedItemScanCount;
            if (gState.antiRoomCrash) {
                gState.droppedItemScanActors.push_back(actor);
            }
        }
        if (gState.droppedItemScanActorIndex >= actorCount) {
            ++gState.droppedItemScanLevelIndex;
            gState.droppedItemScanActorIndex = 0;
        }
    }

    if (gState.droppedItemScanLevelIndex < levelCount) return;

    gState.currentItemCount = gState.droppedItemScanCount;
    if (gState.antiRoomCrash &&
        gState.currentItemCount > gState.itemLimit) {
        gState.pendingAntiRoomCrashDestroy =
            std::move(gState.droppedItemScanActors);
    } else {
        gState.droppedItemScanActors.clear();
    }
    gState.droppedItemScanActive = false;
    gState.lastAntiRoomCrashAt = nowSeconds;
    // ProcessDroppedItemScan runs before read-cache maintenance in Tick.  Arm
    // the runtime channel now so this completed count is published on the
    // same or the next bounded maintenance slice.
    RequestReadCacheRefresh(ReadRuntime);
}

void StopTrackPreview(SDK::UWorld* world) {
    if (native::IsLiveActor(gState.trackPreviewActor, world)) {
        gState.trackPreviewActor->K2_DestroyActor();
    }
    gState.trackPreviewActor = nullptr;
    gState.trackPreviewIndex = 0;
    gState.trackPreviewActive = false;
    gState.trackPreviewSpawnRetries = 0;
    gState.trackPreviewNextSpawnRetryAt = 0.0;
}

void StopTrackView(SDK::UWorld* world) {
    SDK::APawn* originalPawn = gState.trackOriginalPawn;
    SDK::APlayerController* controller = gState.trackViewerController;
    if (!native::IsLiveActor(controller, world)) {
        controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
    }

    // Restore possession before destroying the spectator. Destroying a still
    // possessed pawn first leaves the controller without a reliable return
    // target on some builds.
    if (controller) {
        controller->UnPossess();
        if (originalPawn && native::IsLiveActor(originalPawn, world)) {
            controller->Possess(originalPawn);
            originalPawn->EnableInput(controller);
        }
    }
    if (native::IsLiveActor(gState.trackSpectator, world)) {
        gState.trackSpectator->K2_DestroyActor();
    }

    gState.trackSpectator = nullptr;
    gState.trackOriginalPawn = nullptr;
    gState.trackViewerController = nullptr;
    gState.trackViewIndex = 0;
    gState.trackViewActive = false;
}

bool ApplyTrackPreviewTransform(
    SDK::AActor* actor,
    const SDK::FTransform& transform) {
    if (!actor) return false;
    SDK::FHitResult actorHit{};
    if (actor->K2_SetActorTransform(transform, false, &actorHit, true)) {
        return true;
    }
    SDK::USceneComponent* root = actor->RootComponent;
    if (!root) return false;
    root->SetMobility(SDK::EComponentMobility::Movable);
    SDK::FHitResult rootHit{};
    root->K2_SetWorldTransform(transform, false, &rootHit, true);
    return true;
}

SDK::AActor* SpawnTrackPreviewActor(SDK::UWorld* world) {
    if (!world) return nullptr;

    // WBP_PlayerTracks.Button_81 references the Blueprint asset object while
    // BeginDeferredActorSpawnFromClass receives its generated class.  Support
    // both object forms because cooked builds do not always resolve `_C`
    // through the same StaticLoadObject path.
    constexpr const char* kBackCameraAssetPath =
        "/Game/Mods/SEMOD_P/BACKCAM/BP_BackCAM.BP_BackCAM";
    constexpr const char* kBackCameraClassPath =
        "/Game/Mods/SEMOD_P/BACKCAM/BP_BackCAM.BP_BackCAM_C";

    // Load the exact Blueprint package first. A short-name FindClassFast can
    // resolve another BP_BackCAM_C if a different mod package was loaded first.
    SDK::UClass* actorClass = nullptr;
    SDK::UObject* authoredAsset = native::LoadObject(kBackCameraAssetPath);
    if (authoredAsset && authoredAsset->IsA(SDK::UBlueprint::StaticClass())) {
        actorClass = static_cast<SDK::UBlueprint*>(authoredAsset)->GeneratedClass.Get();
    } else if (authoredAsset && authoredAsset->IsA(SDK::UClass::StaticClass())) {
        actorClass = static_cast<SDK::UClass*>(authoredAsset);
    }
    if (!actorClass) {
        actorClass = SDK::UObject::FindClass(
            std::string("BlueprintGeneratedClass ") + kBackCameraClassPath);
    }
    if (!actorClass) actorClass = native::LoadClass(kBackCameraClassPath);
    if (!actorClass || !actorClass->IsSubclassOf(SDK::AActor::StaticClass())) {
        LogError(
            "Track execution could not resolve authored BP_BackCAM asset/class (%s / %s).",
            kBackCameraAssetPath, kBackCameraClassPath);
        return nullptr;
    }

    SDK::FVector spawnLocation{};
    SDK::FRotator spawnRotation{};
    SDK::FVector spawnScale{1.0f, 1.0f, 1.0f};
    if (!gState.moveHistory.empty()) {
        spawnLocation = gState.moveHistory.front().location;
        spawnRotation = gState.moveHistory.front().rotation;
        spawnScale = gState.moveHistory.front().scale;
        if (std::abs(spawnScale.X) < 0.001f ||
            std::abs(spawnScale.Y) < 0.001f ||
            std::abs(spawnScale.Z) < 0.001f) {
            spawnScale = SDK::FVector{1.0f, 1.0f, 1.0f};
        }
    }
    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        spawnLocation, spawnRotation, spawnScale);
    SDK::AActor* spawned = nullptr;
    SDK::AActor* deferred = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
        world, actorClass, transform,
        SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn, nullptr);
    if (deferred) {
        spawned = SDK::UGameplayStatics::FinishSpawningActor(deferred, transform);
    } else {
        // Some cooked Pawn classes reject the deferred Kismet path before their
        // Blueprint package is fully resolved. Retry with the same generated
        // BP_BackCAM_C class through the native helper instead of silently
        // claiming playback started with no actor.
        LogWarning(
            "Track execution deferred spawn failed; retrying BP_BackCAM_C through native SpawnActor.");
        spawned = native::SpawnActor(
            world, kBackCameraClassPath,
            spawnLocation, spawnRotation, spawnScale, nullptr);
    }
    if (!native::IsLiveActor(spawned, world)) {
        // Recover only an instance of the exact generated class. Never report
        // success because a same-short-name Blueprint from another package was
        // already present in the world.
        SDK::TArray<SDK::AActor*> exactInstances;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world, actorClass, &exactInstances);
        spawned = nullptr;
        for (int index = 0; index < exactInstances.Num(); ++index) {
            if (exactInstances.IsValidIndex(index) &&
                native::IsLiveActor(exactInstances[index], world)) {
                spawned = exactInstances[index];
                break;
            }
        }
    }
    if (!native::IsLiveActor(spawned, world) || spawned->Class != actorClass) {
        if (native::IsLiveActor(spawned, world)) spawned->K2_DestroyActor();
        LogError("Track execution produced no live instance of the exact authored BP_BackCAM_C class.");
        return nullptr;
    }

    // Button_81 never hides the actor (only the separate spectator-view path
    // does), so explicitly clear any inherited/cached hidden state.
    spawned->SetActorHiddenInGame(false);
    spawned->SetLifeSpan(0.0f);
    spawned->SetActorEnableCollision(false);
    spawned->SetReplicates(false);
    const auto visibleComponents = spawned->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(
            SDK::USceneComponent::StaticClass()));
    for (int index = 0; index < visibleComponents.Num(); ++index) {
        if (!visibleComponents.IsValidIndex(index) ||
            !visibleComponents[index] ||
            !visibleComponents[index]->IsA(SDK::USceneComponent::StaticClass())) {
            continue;
        }
        auto* scene = static_cast<SDK::USceneComponent*>(
            visibleComponents[index]);
        scene->SetMobility(SDK::EComponentMobility::Movable);
        scene->SetVisibility(true, true);
        scene->SetHiddenInGame(false, true);
    }

    SDK::UActorComponent* rawMesh = spawned->GetComponentByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(
            SDK::UStaticMeshComponent::StaticClass()));
    if (rawMesh && rawMesh->IsA(SDK::UStaticMeshComponent::StaticClass())) {
        auto* mesh = static_cast<SDK::UStaticMeshComponent*>(rawMesh);
        if (!mesh->StaticMesh) {
            SDK::UObject* sphere = native::LoadObject(
                "/Engine/BasicShapes/Sphere.Sphere");
            if (sphere && sphere->IsA(SDK::UStaticMesh::StaticClass())) {
                mesh->SetStaticMesh(static_cast<SDK::UStaticMesh*>(sphere));
            }
        }
        if (!mesh->GetMaterial(0)) {
            SDK::UObject* material = native::LoadObject(
                "/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
            if (material && material->IsA(SDK::UMaterialInterface::StaticClass())) {
                mesh->SetMaterial(0, static_cast<SDK::UMaterialInterface*>(material));
            }
        }
        mesh->SetVisibility(true, true);
        mesh->SetHiddenInGame(false, true);
    }
    if (!ApplyTrackPreviewTransform(spawned, transform)) {
        LogError("Spawned BP_BackCAM_C but could not apply its initial transform.");
        spawned->K2_DestroyActor();
        return nullptr;
    }
    LogInfo("Spawned visible authored track execution actor %s from %s.",
        spawned->GetName().c_str(), kBackCameraAssetPath);
    return spawned;
}

std::filesystem::path RuntimeDataPath(const char* folder) {
    wchar_t modulePath[MAX_PATH]{};
    GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), modulePath, MAX_PATH);
    std::filesystem::path base(modulePath);
    base = base.parent_path() / L"SEMOD_Free_Data" / folder;
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    return base;
}

std::filesystem::path NativePersistentSettingsPath() {
    return RuntimeDataPath("Settings") / L"native_runtime_state.tsv";
}

// These are all visible stateful controls whose *desired* state belongs to
// the user, not to a particular UWorld. Persisting the Boolean alone is not
// enough: ReapplyPersistentWorldFeatures() also reconstructs world-owned
// resources after travel/reset. PlayerTracks.Button_80 persists only its
// desired recording state plus a stable selected-player target; its raw Pawn
// pointer is always discarded on travel and rebound in the new world.
constexpr std::array<std::string_view, 54> kRestartPersistentToggleCommands{{
    "legacy.WBP_PlayerModels.Button_36",
    "legacy.WBP_PlayerAtt.Button_46",
    "legacy.WBP_PlayerAtt.Button_BlockServerMovement",
    "legacy.WBP_PlayerModels.Button_2",
    "legacy.WBP_PlayerModels.Button_39",
    "legacy.WBP_PlayerModels.Button_5",
    "legacy.WBP_PlayerModels.Button_9",
    "legacy.WBP_PlayerModels.Button_37",
    "legacy.WBP_PlayerModels.Button_53",
    "legacy.WBP_PlayerModels.Button_116",
    "legacy.WBP_PlayerModels.Button_111",
    "legacy.WBP_PlayerModels.Button_26",
    "legacy.WBP_PlayerModels.Button_119",
    "legacy.WBP_PlayerModels.Button_40",
    "legacy.WBP_PlayerModels.Button_4",
    "legacy.WBP_PlayerStart.Button_63",
    "legacy.WBP_PlayerTracks.Button_80",
    "legacy.WBP_PlayerPlay.Button_30",
    "legacy.WBP_PlayerPlay.Button",
    "legacy.WBP_PlayerPlay.Button_1",
    "legacy.WBP_PlayerPlay.Button_3",
    "legacy.WBP_PlayerPlay.Button_2",
    "legacy.WBP_PlayerPlay.Button_5",
    "legacy.WBP_PlayerPlay.CheckBox_2",
    "legacy.WBP_PlayerPlay.Button_6",
    vest_light_guard::kToggleCommand,
    "legacy.WBP_PlayerAntiCheat.Button_144",
    "legacy.WBP_PlayerAntiCheat.Button_45",
    "legacy.WBP_PlayerAntiCheat.Button_33",
    "legacy.WBP_PlayerAntiCheat.Button_PreventLobbyFreeze",
    "legacy.WBP_PlayerAntiCheat.Button_16",
    "legacy.WBP_MAPFUNC.Button_117",
    "legacy.WBP_MAPFUNC.Button_9",
    "legacy.WBP_ItemOpt.Button_4",
    "legacy.WBP_AMSE.CheckBox_111",
    "legacy.WBP_SEMOD_OtherMenu.Button_12",
    "legacy.WBP_SEMOD_OtherMenu.Button_96",
    "legacy.WBP_SEMOD_OtherMenu.Button",
    "legacy.WBP_SEMOD_OtherMenu.Button_10",
    "legacy.WBP_SEMOD_OtherMenu.CheckBox_415",
    "legacy.WBP_SEMOD_OtherMenu.Button_1",
    "legacy.WBP_SEMOD_OtherMenu.Button_2",
    "legacy.WBP_SEMOD_OtherMenu.Button_11",
    "legacy.WBP_ModOPTSettings.Button_60",
    "legacy.WBP_ModOPTSettings.CheckBox_4",
    "legacy.WBP_ModOPTSettings.CheckBox",
    "legacy.WBP_ModOPTSettings.CheckBox_2",
    "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers",
    "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayersAutoBlacklist",
    "legacy.WBP_ModOPTSettings.Button_103",
    "legacy.WBP_ModOPTSettings.Button_1",
    "legacy.SEMOD_AntiLag.Button_Shared",
    "legacy.SEMOD_AntiLag.Button_Self",
    "legacy.SEMOD_GameControl.CheckBox_AllowMidJoin",
}};

constexpr std::array<std::string_view, 8> kAdditionalPersistentStateCommands{{
    // Stateful legacy buttons whose source JSON did not mark them with the UI
    // `toggle` flag, plus the hidden spawn-physics checkbox. They already own
    // persistent DLL state and must receive the same immediate durable commit.
    "legacy.WBP_PlayerOPT.Button_118",
    "legacy.WBP_PlayerOPT.Button_28",
    "legacy.WBP_PlayerOPT.Button_42",
    "legacy.WBP_PlayerModels.Button_31",
    "legacy.WBP_PlayerModels.Button_30",
    "legacy.WBP_PlayerModels.Button_8",
    "legacy.WBP_SpawnActor.CheckBox_415",
    "legacy.WBP_ModOPTSettings.SpinBox_MaxRoomPlayers.OnValueChanged",
}};

bool IsRestartPersistentToggleCommand(std::string_view key) noexcept {
    if (std::find(
            kRestartPersistentToggleCommands.begin(),
            kRestartPersistentToggleCommands.end(), key) !=
        kRestartPersistentToggleCommands.end()) {
        return true;
    }
    return std::find(
        kAdditionalPersistentStateCommands.begin(),
        kAdditionalPersistentStateCommands.end(), key) !=
        kAdditionalPersistentStateCommands.end();
}

bool IsPersistableToggleKey(const std::string& key) {
    // Per-player keys contain '#<PlayerId>' and must never be replayed onto a
    // different player after reconnect/restart. Hidden native persistent
    // selected-player switches still use plain legacy keys, so retain the
    // broader legacy rule for storage while the visible toggle table above is
    // used for immediate durable commits and coverage tests.
    if (StartsWith(key, "legacy.WBP_PlayerAntiCheat."))
        return IsRestartPersistentToggleCommand(key);
    return StartsWith(key, "legacy.") && key.find('#') == std::string::npos;
}

std::string BuildNativePersistentSnapshot() {
    std::ostringstream out;
    out << "SEMOD4_NATIVE_RUNTIME_STATE_V1\n";

    const auto desiredToggleEnabled = [](const char* key) noexcept {
        const auto it = gState.toggles.find(key);
        return it != gState.toggles.end() && it->second;
    };

    std::vector<std::pair<std::string, bool>> toggles;
    toggles.reserve(gState.toggles.size());
    for (const auto& [key, value] : gState.toggles) {
        if (IsPersistableToggleKey(key)) toggles.emplace_back(key, value);
    }
    std::sort(toggles.begin(), toggles.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [key, value] : toggles) {
        out << "T\t" << std::quoted(key) << '\t' << (value ? 1 : 0) << '\n';
    }

    std::vector<std::pair<std::string, std::string>> targets(
        gState.persistentToggleTargets.begin(),
        gState.persistentToggleTargets.end());
    std::sort(targets.begin(), targets.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [command, target] : targets) {
        const auto toggle = gState.toggles.find(command);
        if (!IsPersistableToggleKey(command) || target.empty() ||
            toggle == gState.toggles.end() || !toggle->second) continue;
        out << "P\t" << std::quoted(command) << '\t'
            << std::quoted(target) << '\n';
    }

    std::vector<std::pair<std::string, float>> backups(
        gState.persistentToggleFloatBackups.begin(),
        gState.persistentToggleFloatBackups.end());
    std::sort(backups.begin(), backups.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [command, value] : backups) {
        const auto toggle = gState.toggles.find(command);
        if (!IsPersistableToggleKey(command) ||
            toggle == gState.toggles.end() || !toggle->second) continue;
        out << "R\t" << std::quoted(command) << '\t' << value << '\n';
    }

    out << "I\tplayerEspStencil\t" << gState.playerEspStencil << '\n'
        << "I\tentityEspColor\t" << gState.entityEspColor << '\n'
        << "I\titemLimit\t" << gState.itemLimit << '\n'
        << "I\thotkeyFlightDistance\t" << gState.hotkeyFlightDistance << '\n'
        << "I\tmaxPlayers\t" << gState.maxPlayers << '\n'
        << "I\tmaxJoinPlayers\t" << gState.maxJoinPlayers << '\n'
        << "I\tmaxRoomPlayers\t" << gState.maxRoomPlayers << '\n'
        << "F\tautomaticScale\t" << gState.automaticScale << '\n'
        << "F\tantiVoidZ\t" << gState.antiVoidZ << '\n'
        << "F\tflightSpeed\t" << gState.flightSpeed << '\n'
        << "F\tlongJumpSpeedCap\t" << gState.longJumpSpeedCap << '\n'
        << "F\tlongJumpGroundBoost\t" << gState.longJumpGroundBoost << '\n'
        << "F\tlongJumpDecay\t" << gState.longJumpDecay << '\n'
        << "F\tloopHintInterval\t" << gState.loopHintInterval << '\n'
        << "F\tloopHintDuration\t" << gState.loopHintDuration << '\n'
        << "F\tsoundVolume\t" << gState.soundVolume << '\n'
        << "F\tsoundPitch\t" << gState.soundPitch << '\n'
        << "F\ttimedMessageInterval\t" << gState.timedMessageInterval << '\n'
        << "F\ttimedMessageDuration\t" << gState.timedMessageDuration << '\n'
        << "F\trotateSpeed\t" << gState.rotateSpeed << '\n'
        << "F\tjumpHigh\t" << gState.jumpHigh << '\n'
        << "F\tthirdPersonDistance\t" << gState.thirdPersonDistance << '\n'
        << "F\tthirdPersonHeight\t" << gState.thirdPersonHeight << '\n'
        << "F\tsingleStaminaBackup\t" << gState.singleStaminaBackup << '\n'
        << "B\tlongJumpAutoJump\t" << (gState.longJumpAutoJump ? 1 : 0) << '\n'
        << "B\tlongJumpNoInertia\t" << (gState.longJumpNoInertia ? 1 : 0) << '\n'
        << "B\tcanFlareEntities\t" << (gState.canFlareEntities ? 1 : 0) << '\n'
        << "B\tmaxRoomPlayersLocked\t" << (gState.maxRoomPlayersLocked ? 1 : 0) << '\n'
        << "B\tmaxRoomPlayersAutoBlacklist\t"
        << (gState.maxRoomPlayersAutoBlacklist ? 1 : 0) << '\n'
        // These two compatibility rows used to serialize derived runtime
        // mirrors.  Persist the canonical desired toggle instead so a
        // transient world/runtime teardown can never contradict the T row and
        // turn a saved UI feature off on the next start.
        << "B\tentityEspEnabled\t"
        << (desiredToggleEnabled("legacy.WBP_ItemOpt.Button_4") ? 1 : 0) << '\n'
        << "B\tantiCheatHookEnabled\t"
        << (desiredToggleEnabled("legacy.WBP_PlayerAntiCheat.Button_16") ? 1 : 0) << '\n'
        << "S\tloopHintText\t" << std::quoted(gState.loopHintText) << '\n'
        << "S\ttimedMessageText\t" << std::quoted(gState.timedMessageText) << '\n'
        << "S\twelcomePrefix\t" << std::quoted(gState.welcomePrefix) << '\n'
        << "S\twelcomeSuffix\t" << std::quoted(gState.welcomeSuffix) << '\n'
        << "S\twelcomeSoundPath\t" << std::quoted(gState.welcomeSoundPath) << '\n';

    for (const std::string& preset : gState.messagePresets) {
        if (!preset.empty()) out << "C\t" << std::quoted(preset) << '\n';
    }
    for (const std::string& violation : gState.violationMessages) {
        if (!violation.empty()) out << "V\t" << std::quoted(violation) << '\n';
    }
    return out.str();
}

bool EnsureGameInstanceReference(
    SDK::UGameInstance* gameInstance,
    SDK::UObject* object) {
    if (!gameInstance || !object) return false;
    auto& references = gameInstance->ReferencedObjects;
    for (int index = 0; index < references.Num(); ++index) {
        if (references[index] == object) return true;
    }
    return references.Add(object);
}

bool ApplyAntiLagSelfToWorld(SDK::UWorld* world, std::string* error = nullptr) {
    if (!world) {
        if (error) *error = "active_game_world_not_ready";
        return false;
    }
    if (!gState.toggles[kAntiLagSelfCommand]) {
        FunctionHook::SetAntiLagSelfEnabled(false);
        gState.antiLagSelfAppliedWorld = nullptr;
        return true;
    }

    // Load by exact user-supplied asset/object paths. We deliberately do not
    // overwrite the opaque UStringTable shared-pointer layout: instead the
    // global ProcessEvent hook returns an empty key array for these exact table
    // FNames, which is functionally equivalent to a clear for Blueprint
    // profanity consumers without corrupting engine-owned FStringTable memory.
    SDK::UObject* table = native::LoadObject(kProfanityTablePath);
    SDK::UObject* defaultTable = native::LoadObject(kDefaultProfanityTablePath);
    if (!table || !table->IsA(SDK::UStringTable::StaticClass())) {
        if (error) *error = "profanity_string_table_not_loaded";
        return false;
    }
    if (!defaultTable) {
        if (error) *error = "default_profanity_filter_object_not_loaded";
        return false;
    }

    SDK::UGameInstance* gameInstance = world->OwningGameInstance;
    if (!gameInstance ||
        !gameInstance->IsA(SDK::UBP_MyGameInstance_C::StaticClass())) {
        if (error) *error = "bp_my_game_instance_not_ready";
        return false;
    }
    if (!EnsureGameInstanceReference(gameInstance, defaultTable)) {
        if (error) *error = "game_instance_reference_object_append_failed";
        return false;
    }

    gState.antiLagProfanityTable = table;
    gState.antiLagDefaultProfanityTable = defaultTable;
    FunctionHook::SetAntiLagProfanityTableNames(
        table->Name.ComparisonIndex,
        table->Name.Number,
        defaultTable->Name.ComparisonIndex,
        defaultTable->Name.Number);
    FunctionHook::SetAntiLagSelfEnabled(true);

    if (gState.antiLagSelfAppliedWorld != world) {
        LogInfo(
            "AntiLag self profanity suppression applied: table=%s default=%s referenced_by=%s.",
            table->GetName().c_str(), defaultTable->GetName().c_str(),
            gameInstance->GetName().c_str());
    }
    gState.antiLagSelfAppliedWorld = world;
    return true;
}


GameTaskResult ExecuteAntiLagCommand(
    const std::string& command,
    const std::string& request) {
    if (command == kAntiLagSharedCommand) {
        const bool previous = gState.toggles[command];
        const bool enabled = ToggleValue(command, request);
        std::string hookError;
        if (!FunctionHook::SetAntiLagSharedEnabled(enabled, &hookError)) {
            gState.toggles[command] = previous;
            return Fail(hookError.empty()
                ? "anti_lag_local_hook_transition_failed" : hookError);
        }
        return Ok(std::string("\"anti_lag_shared_enabled\":") +
            (enabled ? "true" : "false") +
            ",\"process_local_script_hook_enabled\":" +
            (FunctionHook::ProcessLocalScriptHookEnabled() ? "true" : "false") +
            ",\"normal_blocked_count\":" +
            std::to_string(FunctionHook::AntiLagNormalBlockedCount()) +
            ",\"local_blocked_count\":" +
            std::to_string(FunctionHook::AntiLagLocalBlockedCount()) +
            ",\"censor_bypass_count\":" +
            std::to_string(FunctionHook::AntiLagCensorBypassCount()));
    }

    if (command == kAntiLagSelfCommand) {
        const bool enabled = ToggleValue(command, request);
        if (!enabled) {
            FunctionHook::SetAntiLagSelfEnabled(false);
            gState.antiLagSelfAppliedWorld = nullptr;
            return Ok("\"anti_lag_self_enabled\":false,\"applied\":false");
        }

        // Keep the desired state persistent even while travel is rebuilding
        // the current UWorld/BP_MyGameInstance. The lifecycle reapply lane
        // retries the object/reference work once those objects are ready.
        ArmPersistentWorldReapply(0.0);
        SDK::UWorld* world = ExecutionWorld();
        std::string applyError;
        const bool applied = world && ApplyAntiLagSelfToWorld(world, &applyError);
        return Ok(std::string("\"anti_lag_self_enabled\":true") +
            ",\"applied\":" + (applied ? "true" : "false") +
            (applyError.empty()
                ? std::string{}
                : ",\"pending_reason\":\"" + JsonEscape(applyError) + "\""));
    }
    return Fail("unsupported_anti_lag_command");
}

void ApplyPersistentToggleMirrors() {
    const auto enabled = [](const char* key) {
        const auto it = gState.toggles.find(key);
        return it != gState.toggles.end() && it->second;
    };
    const char* const autoRespawnNew = "legacy.WBP_PlayerModels.Button_36";
    const char* const autoRespawnOld = "legacy.WBP_PlayerOPT.Button_36";
    if (!gState.toggles.contains(autoRespawnNew) &&
        gState.toggles.contains(autoRespawnOld)) {
        gState.toggles[autoRespawnNew] = gState.toggles[autoRespawnOld];
    }
    gState.toggles.erase(autoRespawnOld);

    const bool antiLagSharedRequested = enabled(kAntiLagSharedCommand);
    if (FunctionHook::AntiLagSharedEnabled() != antiLagSharedRequested) {
        std::string hookError;
        if (!FunctionHook::SetAntiLagSharedEnabled(
                antiLagSharedRequested, &hookError)) {
            // Never rewrite a durable user preference merely because startup
            // ordering temporarily made the hook unavailable. The desired
            // toggle stays true and later lifecycle reapply attempts can arm
            // the hook once UObject classes / module text are ready.
            LogWarning("AntiLag local hook restore pending: %s", hookError.c_str());
        }
    }
    FunctionHook::SetAntiLagSelfEnabled(enabled(kAntiLagSelfCommand));

    gState.autoRespawn = enabled(autoRespawnNew);
    gState.autoUnstick = enabled("legacy.WBP_PlayerModels.Button_40");
    gState.loopHint = enabled("legacy.WBP_PlayerModels.Button_2");
    gState.timedMessage = enabled("legacy.WBP_SEMOD_OtherMenu.Button_12");
    // Chat visibility is now restart-persistent as a desired state.  If the
    // key does not exist (fresh install / old state file), preserve the game's
    // authored default of visible instead of inventing a disabled value.
    if (gState.toggles.contains("legacy.WBP_SEMOD_OtherMenu.Button_96")) {
        gState.chatVisible = enabled("legacy.WBP_SEMOD_OtherMenu.Button_96");
    } else {
        gState.chatVisible = true;
    }
    gState.noFallDamage = enabled("legacy.WBP_MAPFUNC.Button_117");
    gState.skipBunkerAnimation = enabled("legacy.WBP_MAPFUNC.Button_9");
    gState.entityEsp = enabled("legacy.WBP_ItemOpt.Button_4");
    if (gState.toggles.contains(
            "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers")) {
        gState.maxRoomPlayersLocked = enabled(
            "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers");
    }
    if (gState.toggles.contains(
            "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayersAutoBlacklist")) {
        gState.maxRoomPlayersAutoBlacklist = enabled(
            "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayersAutoBlacklist");
    }
    PublishAdmissionPolicy();
    gState.antiRoomCrash = enabled("legacy.WBP_ModOPTSettings.Button_60");
    gState.flightEnabled = enabled("legacy.WBP_PlayerPlay.Button_3");
    gState.longJumpEnabled = enabled("legacy.WBP_PlayerPlay.Button_6");
    gState.automaticScaleEnabled = enabled("legacy.WBP_PlayerModels.Button_39");
    FunctionHook::SetServerMovementBlockEnabled(
        enabled("legacy.WBP_PlayerAtt.Button_BlockServerMovement"));
    gThirdPersonFrameHookEnabled.store(
        enabled("legacy.WBP_PlayerPlay.Button_30"),
        std::memory_order_release);
    if (gState.toggles.contains("legacy.WBP_AMSE.CheckBox_111")) {
        gState.amseAutoLoad = enabled("legacy.WBP_AMSE.CheckBox_111");
    }
    if (gState.toggles.contains("legacy.WBP_SEMOD_OtherMenu.CheckBox_415")) {
        gState.canFlareEntities =
            enabled("legacy.WBP_SEMOD_OtherMenu.CheckBox_415");
    }
    if (gState.toggles.contains("legacy.WBP_PlayerPlay.CheckBox_2")) {
        gState.longJumpAutoJump =
            enabled("legacy.WBP_PlayerPlay.CheckBox_2");
    }
    RefreshAntiCheatHookState();
    vest_light_guard::SetEnabled(enabled(vest_light_guard::kToggleCommand));
    FunctionHook::SetLobbyFreezeProtectionEnabled(
        enabled("legacy.WBP_PlayerAntiCheat.Button_PreventLobbyFreeze"));
}

void ArmPersistentWorldReapply(double delaySeconds) {
    const double now = MonotonicSeconds();
    if (!gState.persistentWorldReapplyPending) {
        gState.persistentWorldReapplyStartedAt = now;
        gState.persistentWorldReapplyPass = 0;
    }
    gState.persistentWorldReapplyPending = true;
    const double requestedAt = now + std::max(0.0, delaySeconds);
    if (gState.persistentWorldReapplyNextAt <= 0.0 ||
        requestedAt < gState.persistentWorldReapplyNextAt) {
        gState.persistentWorldReapplyNextAt = requestedAt;
    }
}

void ResetPersistentFeatureTimersForLifecycle() {
    if (vest_light_guard::Enabled()) vest_light_guard::RequestSweep();
    // Re-arm every authored timer/maintainer without changing the user's
    // authoritative toggle values. This is the native equivalent of recreating
    // the persistent Blueprint controller Actors after travel/reset.
    gState.lastNoFallDamageAt = 0.0;
    gState.lastAntiVoidAt = 0.0;
    gState.lastNoCollisionAt = 0.0;
    gState.lastAutoUnstickAt = 0.0;
    gState.lastHintAt = 0.0;
    gState.lastTimedMessageAt = 0.0;
    gState.lastAntiRoomCrashAt = 0.0;
    gState.lastTypewriterAt = 0.0;
    gState.lastRgbAt = 0.0;
    gState.lastInfiniteFireAt = 0.0;
    gState.lastWorldSweepAt = 0.0;
    gState.lastRoomNameScanAt = 0.0;
    gState.midJoinAppliedWorld = nullptr;
    gState.midJoinApplyValid = false;
    gState.lastSpawnDebugAt = 0.0;
    gState.lastDeathSlideAt = 0.0;
    gState.lastDeathSlideResolveAt = 0.0;
    gState.deathSlideResolveComplete = false;
    gState.lastThirdPersonResolveAt = 0.0;
    gState.lastPlayerEspAt = 0.0;
    gState.lastEntityEspAt = 0.0;
    gState.lastEspReconcileAt = 0.0;
    gState.espReconcilePending = gState.entityEsp ||
        gState.toggles["legacy.WBP_PlayerModels.Button_26"];
    gState.lastAllStaminaAt = 0.0;
    gState.lastAutomaticScaleAt = 0.0;
    gState.lastFireworkScanAt = 0.0;
    gState.lastGodModeAt = 0.0;
    gState.lastGodModeAttackAt = 0.0;
    gState.lastAuthoritativeMovementAt = 0.0;
    gState.lastAntiCheatAt = 0.0;
    gState.lastPlayerNameLabelAt = 0.0;
    gState.lastDisplayTransformAt = 0.0;
    gState.lastInventoryLabelAt = 0.0;
    gState.lastPlayerStartLabelAt = 0.0;
    gState.lastPlayerMaintenanceAt = 0.0;
    gState.lastSkinStealerDoorAt = 0.0;
    gState.lastBunkerVoteAt = 0.0;
    gState.lastMaxPlayersActorEnsureAt = 0.0;
    gState.lastAddPlayerActorEnsureAt = 0.0;
    gState.lastPersistentTargetApplyAt = 0.0;
}

void EnsureNativePersistentSettingsLoaded() {
    if (gState.persistentSettingsLoaded) return;
    gState.persistentSettingsLoaded = true;

    // Migrate the pre-unified DLL AMSE autoload switch/entries first. A toggle
    // stored in native_runtime_state.tsv is parsed afterwards and therefore
    // remains authoritative when both files exist.
    LoadAMSEAutoLoadConfig();
    std::ifstream file(NativePersistentSettingsPath(), std::ios::binary);
    if (!file) {
        gState.lastPersistentSnapshot = BuildNativePersistentSnapshot();
        return;
    }
    std::string header;
    if (!std::getline(file, header) ||
        header != "SEMOD4_NATIVE_RUNTIME_STATE_V1") {
        gState.lastPersistentSnapshot = BuildNativePersistentSnapshot();
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        std::istringstream row(line);
        char type = '\0';
        row >> type;
        if (row.peek() == '\t') row.get();
        if (type == 'T') {
            std::string key;
            int value = 0;
            if (!(row >> std::quoted(key))) continue;
            if (row.peek() == '\t') row.get();
            if ((row >> value) && IsPersistableToggleKey(key)) {
                gState.toggles[key] = value != 0;
            }
            continue;
        }
        if (type == 'P') {
            std::string command;
            std::string target;
            if (!(row >> std::quoted(command))) continue;
            if (row.peek() == '\t') row.get();
            if ((row >> std::quoted(target)) &&
                IsPersistableToggleKey(command) && !target.empty()) {
                gState.persistentToggleTargets[command] = std::move(target);
            }
            continue;
        }
        if (type == 'R') {
            std::string command;
            float value = 0.0f;
            if (!(row >> std::quoted(command))) continue;
            if (row.peek() == '\t') row.get();
            if ((row >> value) && std::isfinite(value) &&
                IsPersistableToggleKey(command)) {
                gState.persistentToggleFloatBackups[command] = value;
            }
            continue;
        }
        if (type == 'C' || type == 'M' || type == 'V') {
            std::string value;
            if (!(row >> std::quoted(value)) || value.empty()) continue;
            if (type == 'C') gState.messagePresets.push_back(std::move(value));
            else if (type == 'V') {
                gState.violationMessages.push_back(std::move(value));
                constexpr std::size_t kMaxViolationMessages = 256;
                if (gState.violationMessages.size() > kMaxViolationMessages) {
                    gState.violationMessages.erase(
                        gState.violationMessages.begin(),
                        gState.violationMessages.begin() + static_cast<std::ptrdiff_t>(
                            gState.violationMessages.size() - kMaxViolationMessages));
                }
            }
            // M rows are legacy message-content blacklist data. The feature
            // was removed; consume and ignore them for forward compatibility.
            continue;
        }

        std::string key;
        if (!std::getline(row, key, '\t')) continue;
        if (type == 'I') {
            int value = 0;
            if (!(row >> value)) continue;
            if (key == "playerEspStencil") gState.playerEspStencil = std::clamp(value, 1, 255);
            else if (key == "entityEspColor") gState.entityEspColor = std::clamp(value, 0, 254);
            else if (key == "itemLimit") gState.itemLimit = std::max(1, value);
            else if (key == "hotkeyFlightDistance") gState.hotkeyFlightDistance = value;
            else if (key == "maxPlayers") gState.maxPlayers = value;
            else if (key == "maxJoinPlayers") gState.maxJoinPlayers = std::clamp(value, 1, 255);
            else if (key == "maxRoomPlayers") gState.maxRoomPlayers = std::clamp(value, 1, 255);
        } else if (type == 'F') {
            float value = 0.0f;
            if (!(row >> value) || !std::isfinite(value)) continue;
            if (key == "automaticScale") gState.automaticScale = value;
            else if (key == "antiVoidZ") gState.antiVoidZ = value;
            else if (key == "flightSpeed") gState.flightSpeed = std::max(0.0f, value);
            else if (key == "longJumpSpeedCap") gState.longJumpSpeedCap = std::max(0.0f, value);
            else if (key == "longJumpGroundBoost") gState.longJumpGroundBoost = value;
            else if (key == "longJumpDecay") gState.longJumpDecay = value;
            else if (key == "loopHintInterval") gState.loopHintInterval = std::max(0.05f, value);
            else if (key == "loopHintDuration") gState.loopHintDuration = std::max(0.0f, value);
            else if (key == "soundVolume") gState.soundVolume = value;
            else if (key == "soundPitch") gState.soundPitch = value;
            else if (key == "timedMessageInterval") gState.timedMessageInterval = std::max(0.05f, value);
            else if (key == "timedMessageDuration") gState.timedMessageDuration = std::max(0.0f, value);
            else if (key == "rotateSpeed") gState.rotateSpeed = value;
            else if (key == "jumpHigh") gState.jumpHigh = value;
            else if (key == "thirdPersonDistance") gState.thirdPersonDistance = value;
            else if (key == "thirdPersonHeight") gState.thirdPersonHeight = value;
            else if (key == "singleStaminaBackup") gState.singleStaminaBackup = value;
        } else if (type == 'B') {
            int value = 0;
            if (!(row >> value)) continue;
            if (key == "longJumpAutoJump") gState.longJumpAutoJump = value != 0;
            else if (key == "longJumpNoInertia") gState.longJumpNoInertia = value != 0;
            else if (key == "canFlareEntities") gState.canFlareEntities = value != 0;
            else if (key == "maxRoomPlayersLocked") {
                gState.maxRoomPlayersLocked = value != 0;
                gState.toggles["legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers"] =
                    gState.maxRoomPlayersLocked;
            } else if (key == "maxRoomPlayersAutoBlacklist") {
                gState.maxRoomPlayersAutoBlacklist = value != 0;
                gState.toggles[
                    "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayersAutoBlacklist"] =
                    gState.maxRoomPlayersAutoBlacklist;
            } else if (key == "entityEspEnabled") {
                constexpr const char* kEntityEspToggle =
                    "legacy.WBP_ItemOpt.Button_4";
                // T rows are the canonical desired-state representation. The
                // B row is retained only to read older files which predate the
                // unified toggle table; never let the compatibility duplicate
                // override an explicit T row.
                if (!gState.toggles.contains(kEntityEspToggle)) {
                    gState.toggles[kEntityEspToggle] = value != 0;
                }
            } else if (key == "antiCheatHookEnabled") {
                constexpr const char* kAntiCheatHookToggle =
                    "legacy.WBP_PlayerAntiCheat.Button_16";
                if (!gState.toggles.contains(kAntiCheatHookToggle)) {
                    gState.toggles[kAntiCheatHookToggle] = value != 0;
                }
            }
            // Legacy chatVisible rows are consumed but deliberately ignored.
            else if (key == "chatVisible") gState.chatVisible = true;
        } else if (type == 'S') {
            std::string value;
            if (!(row >> std::quoted(value))) continue;
            if (key == "loopHintText") gState.loopHintText = std::move(value);
            else if (key == "timedMessageText") gState.timedMessageText = std::move(value);
            else if (key == "welcomePrefix") gState.welcomePrefix = std::move(value);
            else if (key == "welcomeSuffix") gState.welcomeSuffix = std::move(value);
            else if (key == "welcomeSoundPath") gState.welcomeSoundPath = std::move(value);
        }
    }

    for (auto it = gState.persistentToggleTargets.begin();
         it != gState.persistentToggleTargets.end();) {
        const auto toggle = gState.toggles.find(it->first);
        if (toggle == gState.toggles.end() || !toggle->second) {
            gState.persistentToggleFloatBackups.erase(it->first);
            it = gState.persistentToggleTargets.erase(it);
        } else {
            ++it;
        }
    }
    ApplyPersistentToggleMirrors();
    ResetPersistentFeatureTimersForLifecycle();
    ArmPersistentWorldReapply();
    gState.lastPersistentSnapshot = BuildNativePersistentSnapshot();
    LogInfo("Loaded native persistent feature state from SEMOD_Free_Data\\Settings.");
}

struct PersistentWriteJob final {
    std::filesystem::path path;
    std::string snapshot;
    std::uint64_t serial = 0;
};

bool WritePersistentSnapshotAtomically(
    const std::filesystem::path& path,
    const std::string& snapshot,
    const std::filesystem::path& temporary) noexcept {
    std::error_code directoryError;
    std::filesystem::create_directories(path.parent_path(), directoryError);
    if (directoryError) return false;

    HANDLE file = CreateFileW(
        temporary.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    bool ok = true;
    std::size_t offset = 0;
    while (offset < snapshot.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
            snapshot.size() - offset,
            static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        DWORD written = 0;
        if (!WriteFile(file, snapshot.data() + offset, chunk, &written, nullptr) ||
            written != chunk) {
            ok = false;
            break;
        }
        offset += written;
    }
    if (ok && !FlushFileBuffers(file)) ok = false;
    CloseHandle(file);

    if (ok) {
        ok = MoveFileExW(
            temporary.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!ok) {
        DeleteFileW(temporary.c_str());
    }
    return ok;
}

void PublishPersistenceWriteResult(bool success, std::uint64_t serial) noexcept {
    const std::uint64_t latest =
        gLatestPersistenceWriteSerial.load(std::memory_order_acquire);
    if (serial != 0 && serial < latest) return;
    if (success) {
        gPersistenceWriteFailed.store(false, std::memory_order_release);
        return;
    }
    gPersistenceWriteFailureCount.fetch_add(1, std::memory_order_relaxed);
    gPersistenceWriteFailed.store(true, std::memory_order_release);
}

DWORD WINAPI WritePersistentSnapshotWorker(void* parameter) noexcept {
    std::unique_ptr<PersistentWriteJob> job(
        static_cast<PersistentWriteJob*>(parameter));
    auto finish = []() noexcept {
        std::lock_guard<std::mutex> jobsLock(gPersistenceJobsMutex);
        if (gPersistenceJobsInFlight > 0) --gPersistenceJobsInFlight;
        gPersistenceJobsCondition.notify_all();
    };
    if (!job) {
        PublishPersistenceWriteResult(false, 0);
        finish();
        return 0;
    }

    bool success = true;
    {
        std::lock_guard<std::mutex> lock(gPersistenceWriteMutex);
        // Thread-pool jobs may start out of order. Never let an older snapshot
        // overwrite a newer one after the game thread has already moved on.
        if (job->serial <
            gLatestPersistenceWriteSerial.load(std::memory_order_acquire)) {
            finish();
            return 0;
        }
        const std::filesystem::path temporary =
            job->path.wstring() + L".tmp." + std::to_wstring(job->serial);
        success = WritePersistentSnapshotAtomically(
            job->path, job->snapshot, temporary);
    }
    PublishPersistenceWriteResult(success, job->serial);
    if (!success) {
        LogWarning(
            "Native persistent settings write failed (serial=%llu failure_count=%llu); retry armed.",
            static_cast<unsigned long long>(job->serial),
            static_cast<unsigned long long>(
                gPersistenceWriteFailureCount.load(std::memory_order_relaxed)));
    }
    finish();
    return 0;
}

void WaitForPersistentWrites() noexcept {
    std::unique_lock<std::mutex> lock(gPersistenceJobsMutex);
    gPersistenceJobsCondition.wait(lock, [] {
        return gPersistenceJobsInFlight == 0;
    });
}

bool WritePersistentSnapshotSynchronously(
    const std::filesystem::path& path,
    const std::string& snapshot) {
    std::lock_guard<std::mutex> lock(gPersistenceWriteMutex);
    const std::filesystem::path temporary = path.wstring() + L".tmp.flush";
    const bool success = WritePersistentSnapshotAtomically(
        path, snapshot, temporary);
    PublishPersistenceWriteResult(success, 0);
    return success;
}

void PersistNativeSettingsIfChanged(bool force, bool synchronous) {
    if (!gState.persistentSettingsLoaded) return;

    // Async write failure must invalidate the optimistic snapshot. Otherwise a
    // failed rename/write leaves lastPersistentSnapshot equal to the desired
    // state forever and every later call incorrectly decides there is nothing
    // left to save. Consume the worker failure on the game thread and retry.
    if (gPersistenceWriteFailed.exchange(false, std::memory_order_acq_rel)) {
        gState.persistentStateDirty = true;
        gState.lastPersistentSnapshot.clear();
    }
    if (!force && !gState.persistentStateDirty) return;

    // Snapshot construction is paid only after a mutating command. File I/O
    // remains on a worker except for the final shutdown flush.
    const std::string snapshot = BuildNativePersistentSnapshot();
    if (!force && snapshot == gState.lastPersistentSnapshot) {
        gState.persistentStateDirty = false;
        return;
    }

    const auto path = NativePersistentSettingsPath();
    gState.lastPersistentSnapshot = snapshot;
    gState.persistentStateDirty = false;
    if (synchronous) {
        WaitForPersistentWrites();
        if (!WritePersistentSnapshotSynchronously(path, snapshot)) {
            gState.persistentStateDirty = true;
            gState.lastPersistentSnapshot.clear();
        }
        return;
    }

    const std::uint64_t serial =
        gPersistenceWriteSerial.fetch_add(1, std::memory_order_relaxed) + 1;
    gLatestPersistenceWriteSerial.store(serial, std::memory_order_release);
    auto* job = new (std::nothrow) PersistentWriteJob{path, snapshot, serial};
    if (!job) {
        PublishPersistenceWriteResult(false, serial);
        gState.persistentStateDirty = true;
        gState.lastPersistentSnapshot.clear();
        return;
    }
    {
        std::lock_guard<std::mutex> jobsLock(gPersistenceJobsMutex);
        ++gPersistenceJobsInFlight;
    }
    if (!QueueUserWorkItem(
            WritePersistentSnapshotWorker,
            job,
            WT_EXECUTEDEFAULT)) {
        delete job;
        PublishPersistenceWriteResult(false, serial);
        gState.persistentStateDirty = true;
        gState.lastPersistentSnapshot.clear();
        std::lock_guard<std::mutex> jobsLock(gPersistenceJobsMutex);
        if (gPersistenceJobsInFlight > 0) --gPersistenceJobsInFlight;
        gPersistenceJobsCondition.notify_all();
    }
}

std::filesystem::path NativeBlacklistPath() {
    return RuntimeDataPath("Settings") / L"player_blacklist.txt";
}

std::filesystem::path LegacyBlueprintBlacklistPath() {
    // One-time compatibility import only. All future reads/writes use the
    // DLL-owned player_blacklist.txt path; the legacy file is removed after
    // a successful migration.
    return RuntimeDataPath("Settings") / L"SEMODKEY_BlackList.txt";
}

std::string EncodeNativeSlotName(const std::string& value) {
    // SaveGame slot names accept Unicode and punctuation. A filesystem-backed
    // native replacement must not collapse distinct names (the old
    // non-alnum-to-'_' sanitizer made e.g. 中文/中文? collide), so encode every
    // UTF-8 byte reversibly.
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded = "slot_";
    encoded.reserve(5 + value.size() * 2);
    for (unsigned char byte : value) {
        encoded.push_back(kHex[(byte >> 4) & 0x0F]);
        encoded.push_back(kHex[byte & 0x0F]);
    }
    if (value.empty()) encoded += "EMPTY";
    return encoded;
}

std::filesystem::path NativeTrackPath(const std::string& slotName) {
    return RuntimeDataPath("Tracks") / (EncodeNativeSlotName(slotName) + ".txt");
}

std::filesystem::path LegacySanitizedTrackPath(const std::string& slotName) {
    std::string legacy = slotName;
    for (char& c : legacy) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
            c = '_';
        }
    }
    return RuntimeDataPath("Tracks") / (legacy + ".txt");
}

bool SaveNativeBlacklist();

void EnsureNativeBlacklistLoaded() {
    if (gState.blacklistLoaded) return;
    gState.blacklistLoaded = true;
    gState.blacklistSteamIds.clear();

    const auto nativePath = NativeBlacklistPath();
    auto sourcePath = nativePath;
    bool migrateLegacyFile = false;
    std::ifstream file(sourcePath, std::ios::binary);
    if (!file) {
        sourcePath = LegacyBlueprintBlacklistPath();
        file = std::ifstream(sourcePath, std::ios::binary);
        migrateLegacyFile = static_cast<bool>(file);
    }
    if (!file) { PublishAdmissionPolicy(); return; }

    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // Preserve legacy entries for display; native matching canonicalizes IDs.
        gState.blacklistSteamIds.push_back(line);
    }
    file.close();

    PublishAdmissionPolicy();
    if (migrateLegacyFile && SaveNativeBlacklist()) {
        std::error_code ec;
        std::filesystem::remove(sourcePath, ec);
    }
}

bool SaveNativeBlacklist() {
    std::string snapshot;
    for (const auto& value : gState.blacklistSteamIds) { snapshot += value; snapshot += '\n'; }
    const auto path = NativeBlacklistPath();
    if (!WritePersistentSnapshotAtomically(path,snapshot,path.wstring()+L".tmp.admission")) return false;
    PublishAdmissionPolicy();
    return true;
}

bool AddSteamIdToBlacklist(const std::string& steamId) {
    const std::string value = admission::CanonicalSteamId(steamId);
    if (value.empty()) {
        return false;
    }

    EnsureNativeBlacklistLoaded();
    if (std::find(
            gState.blacklistSteamIds.begin(),
            gState.blacklistSteamIds.end(),
            value) != gState.blacklistSteamIds.end()) {
        return true;
    }

    gState.blacklistSteamIds.push_back(value);
    if (!SaveNativeBlacklist()) {
        gState.blacklistSteamIds.pop_back();
        return false;
    }
    InvalidateMutableReadCaches();
    return true;
}

// Preserve an explicit administrator ban of somebody already in the room.
// This runs only after a successful manual addition, never as join polling.
void RemoveMemberAfterManualBan(SDK::UWorld* world,const std::string& steamId) {
    if (!world || !world->AuthorityGameMode || !world->NetDriver ||
        world->NetDriver->ServerConnection) return;
    auto players = native::Players(world);
    for (auto& player : players) {
        if (player.local || !native::IsLiveActor(player.controller,world)) continue;
        if (admission::CanonicalSteamId(native::SteamId(player)) == steamId) {
            KickPlayerNative(world,player,"You are not allowed to join this room.");
        }
    }
}

std::string SoftObjectReferencePath(const SDK::UObject* object) {
    if (!object) return {};
    const std::string fullName = object->GetFullName();
    const std::size_t separator = fullName.find(' ');
    return separator == std::string::npos
        ? fullName
        : fullName.substr(separator + 1);
}

std::string SanitizeRuntimeFileName(std::string name, const char* fallback) {
    if (name.empty()) name = fallback ? fallback : "SEMOD";
    for (char& ch : name) {
        const unsigned char value = static_cast<unsigned char>(ch);
        if (!std::isalnum(value) && ch != '_' && ch != '-') ch = '_';
    }
    return name.empty() ? std::string(fallback ? fallback : "SEMOD") : name;
}


constexpr std::size_t kMaximumAMSEMetadataProperties = 8192;
constexpr std::size_t kMaximumAMSEMetadataArrayBytes = 4 * 1024 * 1024;

bool HasPropertyFlag(const SDK::FProperty* property, SDK::EPropertyFlags flag) {
    return property &&
        (property->PropertyFlags & static_cast<std::uint64_t>(flag)) != 0;
}

std::string BytesToHex(const void* data, std::size_t size) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    if (!data || size == 0) return {};
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::string out;
    out.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out[i * 2] = kHex[(bytes[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[bytes[i] & 0x0F];
    }
    return out;
}

bool HexToBytes(const std::string& text, std::vector<std::uint8_t>* out) {
    if (!out || (text.size() % 2) != 0) return false;
    auto value = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + ch - 'a';
        if (ch >= 'A' && ch <= 'F') return 10 + ch - 'A';
        return -1;
    };
    out->clear();
    out->reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int hi = value(text[i]);
        const int lo = value(text[i + 1]);
        if (hi < 0 || lo < 0) {
            out->clear();
            return false;
        }
        out->push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string EncodeAMSEStringList(const std::vector<std::string>& values) {
    std::string out = std::to_string(values.size()) + ":";
    for (const std::string& value : values) {
        out += std::to_string(value.size());
        out.push_back(':');
        out.append(value);
    }
    return out;
}

bool DecodeAMSEStringList(
    const std::string& encoded,
    std::vector<std::string>* values,
    std::size_t maximumCount = 100000) {
    if (!values) return false;
    values->clear();
    std::size_t cursor = 0;
    auto readSize = [&](std::size_t* result) -> bool {
        if (!result || cursor >= encoded.size()) return false;
        const std::size_t delimiter = encoded.find(':', cursor);
        if (delimiter == std::string::npos || delimiter == cursor) return false;
        std::size_t value = 0;
        for (std::size_t i = cursor; i < delimiter; ++i) {
            const char ch = encoded[i];
            if (ch < '0' || ch > '9') return false;
            const std::size_t digit = static_cast<std::size_t>(ch - '0');
            if (value > (std::numeric_limits<std::size_t>::max() - digit) / 10) {
                return false;
            }
            value = value * 10 + digit;
        }
        cursor = delimiter + 1;
        *result = value;
        return true;
    };

    std::size_t count = 0;
    if (!readSize(&count) || count > maximumCount) return false;
    values->reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t length = 0;
        if (!readSize(&length) || length > encoded.size() - cursor) return false;
        values->emplace_back(encoded.substr(cursor, length));
        cursor += length;
    }
    return cursor == encoded.size();
}

bool IsSafeAMSEBinaryProperty(const SDK::FProperty* property) {
    if (!property || !property->ClassPrivate || property->ElementSize <= 0) return false;
    const std::string type = property->ClassPrivate->Name.ToString();
    if (type == "BoolProperty" || type == "ByteProperty" || type == "EnumProperty" ||
        type == "FloatProperty" || type == "DoubleProperty" ||
        type == "Int8Property" || type == "Int16Property" || type == "IntProperty" ||
        type == "Int64Property" || type == "UInt16Property" ||
        type == "UInt32Property" || type == "UInt64Property") {
        return true;
    }
    if (type != "StructProperty") return false;
    if (!HasPropertyFlag(property, SDK::EPropertyFlags::IsPlainOldData) ||
        !HasPropertyFlag(property, SDK::EPropertyFlags::NoDestructor)) {
        return false;
    }
    const std::uint64_t flags = property->PropertyFlags;
    const std::uint64_t unsafe =
        static_cast<std::uint64_t>(SDK::EPropertyFlags::ContainsInstancedReference) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::InstancedReference) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::SubobjectReference) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::UObjectWrapper);
    return (flags & unsafe) == 0;
}

SDK::FProperty* FindReflectedProperty(SDK::UObject* object, const std::string& name) {
    if (!object || !object->Class || name.empty()) return nullptr;
    for (SDK::UStruct* type = object->Class; type; type = type->Super) {
        for (SDK::FField* field = type->ChildProperties; field; field = field->Next) {
            if (field->Name.ToString() == name) {
                return static_cast<SDK::FProperty*>(field);
            }
        }
    }
    return nullptr;
}

thread_local std::unordered_map<std::string, SDK::AActor*> gAMSEActorRestoreRemap;

template <typename T> struct AMSEOwnedArray final {
    SDK::TArray<T>& array;
    ~AMSEOwnedArray() { array.Free(); }
};

std::string AMSECanonicalLoadedPath(std::string path) {
    // Accept full SDK names and UE copy-reference syntax as well as soft paths.
    const auto quote = path.find('\'');
    if (quote != std::string::npos && path.back() == '\'')
        path = path.substr(quote + 1, path.size() - quote - 2);
    else if (const auto space = path.find(' '); space != std::string::npos)
        path.erase(0, space + 1);
    if (!path.empty() && path.front() != '/' && path.find('.') != std::string::npos)
        path = "/Script/" + path;
    // SDK GetFullName uses dots for every outer. A UE soft path uses a colon
    // after the top-level asset (Map.Map:PersistentLevel.Actor.Component).
    if (path.find(':') == std::string::npos) {
        const auto asset = path.find('.');
        const auto subobject = asset == std::string::npos ? asset : path.find('.', asset + 1);
        if (subobject != std::string::npos) path[subobject] = ':';
    }
    return path;
}

SDK::UObject* AMSEFindLoadedObject(const std::string& path) {
    if (path.empty()) return nullptr;
    const auto canonical = AMSECanonicalLoadedPath(path);
    const auto colon = canonical.find(':');
    SDK::TSoftObjectPtr<SDK::UObject> reference{};
    reference.WeakPtr.ObjectIndex = -1;
    reference.ObjectID.AssetPathName = FNameFromUtf8(canonical.substr(0, colon));
    if (colon != std::string::npos)
        reference.ObjectID.SubPathString = FStringFromUtf8(canonical.substr(colon + 1));
    // The engine's SoftObject.Get() resolves its hash tables. Dumper8's Get()
    // only reads WeakPtr and does not resolve paths. No LoadSynchronous call.
    return SDK::UKismetSystemLibrary::Conv_SoftObjectReferenceToObject(reference);
}

SDK::UClass* AMSEFindLoadedClass(const std::string& path) {
    auto* object = AMSEFindLoadedObject(path);
    return object && object->IsA(SDK::UClass::StaticClass())
        ? static_cast<SDK::UClass*>(object) : nullptr;
}

SDK::UClass* AMSEClassReference(const std::string& path) {
    return path.empty() ? nullptr : native::LoadClass(path);
}

SDK::UObject* ResolveAMSESelfObject(SDK::AActor* actor, const std::string& name) {
    if (!actor || name.empty()) return nullptr;
    if (actor->GetName() == name) return actor;
    auto components = actor->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UActorComponent::StaticClass()));
    AMSEOwnedArray<SDK::UActorComponent*> release{components};
    for (int i = 0; i < components.Num(); ++i) {
        if (!components.IsValidIndex(i)) continue;
        SDK::UActorComponent* component = components[i];
        if (component && component->GetName() == name) return component;
    }
    return nullptr;
}

SDK::AActor* ResolveAMSEActorReference(SDK::UWorld* world, const std::string& path) {
    if (!world || path.empty()) return nullptr;
    const std::string wantedName = [&]() {
        std::string value = path;
        const std::size_t dot = value.find_last_of('.');
        if (dot != std::string::npos && dot + 1 < value.size()) value = value.substr(dot + 1);
        const std::size_t colon = value.find_last_of(':');
        if (colon != std::string::npos && colon + 1 < value.size()) value = value.substr(colon + 1);
        return value;
    }();
    if (auto it = gAMSEActorRestoreRemap.find(path);
        it != gAMSEActorRestoreRemap.end() && native::IsLiveActor(it->second, world)) {
        return it->second;
    }
    if (auto it = gAMSEActorRestoreRemap.find(wantedName);
        it != gAMSEActorRestoreRemap.end() && native::IsLiveActor(it->second, world)) {
        return it->second;
    }
    for (SDK::AActor* actor : native::WorldActors(world)) {
        if (!actor) continue;
        const std::string softPath = SoftObjectReferencePath(actor);
        if (softPath == path || actor->GetFullName() == path ||
            actor->GetName() == path || actor->GetName() == wantedName) {
            return actor;
        }
    }
    SDK::UObject* object = native::LoadObject(path);
    return object && object->IsA(SDK::AActor::StaticClass())
        ? static_cast<SDK::AActor*>(object) : nullptr;
}

SDK::UObject* ResolveAMSEObjectReference(
    SDK::UWorld* world,
    SDK::AActor* selfActor,
    const std::string& value) {
    if (value.empty()) return nullptr;
    constexpr std::string_view selfPrefix = "SELF:";
    if (value.rfind(selfPrefix.data(), 0) == 0) {
        return ResolveAMSESelfObject(selfActor, value.substr(selfPrefix.size()));
    }
    if (SDK::AActor* actor = ResolveAMSEActorReference(world, value)) return actor;
    return native::LoadObject(value);
}

std::string AMSEObjectReferenceValue(SDK::AActor* rootActor, SDK::UObject* object) {
    if (!object) return {};
    for (SDK::UObject* outer = object; outer; outer = outer->Outer) {
        if (outer == rootActor) return "SELF:" + object->GetName();
    }
    return SoftObjectReferencePath(object);
}

bool CaptureAMSEProperty(
    SDK::AActor* rootActor,
    SDK::UObject* object,
    SDK::UStruct* ownerType,
    SDK::FProperty* property,
    AMSEPropertySnapshot* out) {
    if (!object || !ownerType || !property || !out || !property->ClassPrivate) return false;
    const auto flags = property->PropertyFlags;
    const auto rejected = static_cast<std::uint64_t>(SDK::EPropertyFlags::Transient) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::DuplicateTransient) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::EditorOnly) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::SkipSerialization) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::Parm) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::ReturnParm);
    if ((flags & rejected) != 0 || property->Offset < 0 || property->ElementSize <= 0) {
        return false;
    }

    out->ownerClass = ownerType->GetName();
    out->name = property->Name.ToString();
    const std::string type = property->ClassPrivate->Name.ToString();
    const auto* base = reinterpret_cast<const std::uint8_t*>(object) + property->Offset;

    if (type == "BoolProperty") {
        const auto* boolean = static_cast<SDK::FBoolProperty*>(property);
        const auto* address = base + boolean->ByteOffset;
        out->type = "BoolProperty";
        out->value = ((*address & boolean->ByteMask) != 0) ? "1" : "0";
        return true;
    }
    if (type == "NameProperty") {
        out->type = type;
        out->value = reinterpret_cast<const SDK::FName*>(base)->ToString();
        return true;
    }
    if (type == "StrProperty") {
        out->type = type;
        out->value = reinterpret_cast<const SDK::FString*>(base)->ToString();
        return true;
    }
    if (type == "TextProperty") {
        const auto* text = reinterpret_cast<const SDK::FText*>(base);
        out->type = type;
        out->value = text->TextData ? text->ToString() : std::string{};
        return true;
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" ||
        type == "ClassProperty") {
        auto* referenced = *reinterpret_cast<SDK::UObject* const*>(base);
        out->type = type;
        out->value = AMSEObjectReferenceValue(rootActor, referenced);
        return true;
    }
    if (type == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        SDK::FProperty* inner = arrayProperty->InnerProperty;
        if (!inner || !inner->ClassPrivate || inner->ElementSize <= 0) return false;
        struct RawArray { const void* data; std::int32_t num; std::int32_t max; };
        const auto* array = reinterpret_cast<const RawArray*>(base);
        if (array->num < 0 || array->num > 100000 || array->max < array->num ||
            (array->num > 0 && !array->data)) return false;

        const std::string innerType = inner->ClassPrivate->Name.ToString();
        if (innerType == "ObjectProperty" || innerType == "ObjectPropertyBase" ||
            innerType == "ClassProperty") {
            std::vector<std::string> references;
            references.reserve(static_cast<std::size_t>(array->num));
            auto* objects = static_cast<SDK::UObject* const*>(array->data);
            for (std::int32_t i = 0; i < array->num; ++i) {
                references.push_back(AMSEObjectReferenceValue(rootActor, objects[i]));
            }
            out->type = innerType == "ClassProperty" ? "ClassArray" : "ObjectArray";
            out->value = EncodeAMSEStringList(references);
            return true;
        }
        if (innerType == "NameProperty") {
            std::vector<std::string> names;
            names.reserve(static_cast<std::size_t>(array->num));
            auto* source = static_cast<const SDK::FName*>(array->data);
            for (std::int32_t i = 0; i < array->num; ++i) {
                names.push_back(source[i].ToString());
            }
            out->type = "NameArray";
            out->value = EncodeAMSEStringList(names);
            return true;
        }
        if (!IsSafeAMSEBinaryProperty(inner)) return false;
        const std::size_t bytes = static_cast<std::size_t>(array->num) *
            static_cast<std::size_t>(inner->ElementSize);
        if (bytes > kMaximumAMSEMetadataArrayBytes) return false;
        out->type = "PODArray:" + innerType + ":" +
            std::to_string(inner->ElementSize);
        out->value = std::to_string(array->num) + ":" + BytesToHex(array->data, bytes);
        return true;
    }
    if (type == "StructProperty" && IsSafeAMSEBinaryProperty(property)) {
        auto* structProperty = static_cast<SDK::FStructProperty*>(property);
        const std::string structName = structProperty->Struct
            ? structProperty->Struct->GetName() : "Unknown";
        const std::size_t bytes = static_cast<std::size_t>(property->ElementSize) *
            static_cast<std::size_t>(std::max(1, property->ArrayDim));
        if (bytes > 4096) return false;
        out->type = "PODStruct:" + structName + ":" + std::to_string(bytes);
        out->value = BytesToHex(base, bytes);
        return true;
    }

    const bool numericLike = type == "ByteProperty" || type == "EnumProperty" ||
        type == "FloatProperty" || type == "DoubleProperty" ||
        type == "Int8Property" || type == "Int16Property" ||
        type == "IntProperty" || type == "Int64Property" ||
        type == "UInt16Property" || type == "UInt32Property" ||
        type == "UInt64Property";
    if (numericLike && property->ElementSize <= 16) {
        const std::size_t bytes = static_cast<std::size_t>(property->ElementSize) *
            static_cast<std::size_t>(std::max(1, property->ArrayDim));
        if (bytes > 4096) return false;
        out->type = "RAW:" + type + ":" + std::to_string(bytes);
        out->value = BytesToHex(base, bytes);
        return true;
    }
    return false;
}

std::vector<AMSEPropertySnapshot> CaptureAMSEProperties(
    SDK::AActor* rootActor,
    SDK::UObject* object,
    const char* stopBeforeClass) {
    std::vector<AMSEPropertySnapshot> result;
    if (!object || !object->Class) return result;
    std::unordered_set<std::string> seen;
    for (SDK::UStruct* type = object->Class; type; type = type->Super) {
        if (stopBeforeClass && type->GetName() == stopBeforeClass) break;
        for (SDK::FField* field = type->ChildProperties; field; field = field->Next) {
            if (result.size() >= kMaximumAMSEMetadataProperties) return result;
            auto* property = static_cast<SDK::FProperty*>(field);
            const std::string propertyName = property->Name.ToString();
            if (!seen.insert(propertyName).second) continue;
            AMSEPropertySnapshot snapshot;
            if (CaptureAMSEProperty(rootActor, object, type, property, &snapshot)) {
                result.push_back(std::move(snapshot));
            }
        }
    }
    return result;
}

bool ApplyAMSEProperty(
    SDK::UWorld* world,
    SDK::AActor* rootActor,
    SDK::UObject* object,
    const AMSEPropertySnapshot& snapshot) {
    if (!object || snapshot.name.empty()) return false;
    SDK::FProperty* property = FindReflectedProperty(object, snapshot.name);
    if (!property || !property->ClassPrivate || property->Offset < 0 || property->ElementSize <= 0) return false;
    const auto rejected = static_cast<std::uint64_t>(SDK::EPropertyFlags::Transient) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::DuplicateTransient) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::EditorOnly) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::SkipSerialization) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::Parm) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::ReturnParm);
    if (property->PropertyFlags & rejected) return false;
    const std::string actualType = property->ClassPrivate->Name.ToString();
    auto* base = reinterpret_cast<std::uint8_t*>(object) + property->Offset;
    const SDK::FName propertyName = FNameFromUtf8(snapshot.name);

    if (snapshot.type == "BoolProperty" && actualType == "BoolProperty") {
        SDK::UKismetSystemLibrary::SetBoolPropertyByName(
            object, propertyName, snapshot.value == "1" || snapshot.value == "true");
        return true;
    }
    if (snapshot.type == "NameProperty" && actualType == "NameProperty") {
        SDK::UKismetSystemLibrary::SetNamePropertyByName(
            object, propertyName, FNameFromUtf8(snapshot.value));
        return true;
    }
    if (snapshot.type == "StrProperty" && actualType == "StrProperty") {
        SDK::UKismetSystemLibrary::SetStringPropertyByName(
            object, propertyName, FStringFromUtf8(snapshot.value));
        return true;
    }
    if (snapshot.type == "TextProperty" && actualType == "TextProperty") {
        SDK::UKismetSystemLibrary::SetTextPropertyByName(
            object, propertyName,
            SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8(snapshot.value)));
        return true;
    }
    if ((snapshot.type == "ObjectProperty" || snapshot.type == "ObjectPropertyBase") &&
        (actualType == "ObjectProperty" || actualType == "ObjectPropertyBase")) {
        auto* value = ResolveAMSEObjectReference(world, rootActor, snapshot.value);
        auto* expected = static_cast<SDK::FObjectPropertyBase*>(property)->PropertyClass;
        if (value && expected && !value->IsA(expected)) return false;
        SDK::UKismetSystemLibrary::SetObjectPropertyByName(object, propertyName, value);
        return true;
    }
    if (snapshot.type == "ClassProperty" && actualType == "ClassProperty") {
        SDK::UClass* value = AMSEClassReference(snapshot.value);
        auto* expected = static_cast<SDK::FClassProperty*>(property)->MetaClass;
        if (value && expected && !value->IsSubclassOf(expected)) return false;
        SDK::UKismetSystemLibrary::SetClassPropertyByName(
            object, propertyName, SDK::TSubclassOf<SDK::UObject>(value));
        return true;
    }
    if ((snapshot.type == "ObjectArray" || snapshot.type == "ClassArray" ||
         snapshot.type == "NameArray") && actualType == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        SDK::FProperty* inner = arrayProperty->InnerProperty;
        if (!inner || !inner->ClassPrivate || inner->ElementSize <= 0) return false;
        const std::string innerType = inner->ClassPrivate->Name.ToString();
        const bool objectArray = snapshot.type == "ObjectArray" &&
            (innerType == "ObjectProperty" || innerType == "ObjectPropertyBase");
        const bool classArray = snapshot.type == "ClassArray" && innerType == "ClassProperty";
        const bool nameArray = snapshot.type == "NameArray" && innerType == "NameProperty";
        if (!objectArray && !classArray && !nameArray) return false;

        std::vector<std::string> values;
        if (!DecodeAMSEStringList(snapshot.value, &values)) return false;
        const std::size_t elementSize = nameArray ? sizeof(SDK::FName) : sizeof(SDK::UObject*);
        if (static_cast<std::size_t>(inner->ElementSize) != elementSize) return false;
        const std::size_t bytes = values.size() * elementSize;
        if (bytes > kMaximumAMSEMetadataArrayBytes) return false;
        // Resolve and validate every reference BEFORE reallocating or changing
        // a live array. A missing asset must leave the original value intact.
        std::vector<SDK::UObject*> references;
        if (!nameArray) {
            references.reserve(values.size());
            for (const auto& path : values) {
                auto* value = classArray ? static_cast<SDK::UObject*>(AMSEClassReference(path))
                    : ResolveAMSEObjectReference(world, rootActor, path);
                auto* expected = classArray ? static_cast<SDK::FClassProperty*>(inner)->MetaClass
                    : static_cast<SDK::FObjectPropertyBase*>(inner)->PropertyClass;
                if (value && expected && (classArray ? !static_cast<SDK::UClass*>(value)->IsSubclassOf(expected)
                    : !value->IsA(expected))) return false;
                references.push_back(value);
            }
        }
        struct RawArray { void* data; std::int32_t num; std::int32_t max; };
        auto* array = reinterpret_cast<RawArray*>(base);
        if (bytes == 0) {
            array->num = 0;
            return true;
        }
        void* memory = SDK::FMemory::Realloc(array->data, bytes, 0);
        if (!memory) return false;
        array->data = memory;
        array->num = static_cast<std::int32_t>(values.size());
        array->max = array->num;
        if (nameArray) {
            auto* names = static_cast<SDK::FName*>(memory);
            for (std::size_t i = 0; i < values.size(); ++i) names[i] = FNameFromUtf8(values[i]);
        } else {
            auto* objects = static_cast<SDK::UObject**>(memory);
            for (std::size_t i = 0; i < values.size(); ++i) {
                objects[i] = references[i];
            }
        }
        return true;
    }
    if (snapshot.type.rfind("PODArray:", 0) == 0 && actualType == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        SDK::FProperty* inner = arrayProperty->InnerProperty;
        if (!inner || !IsSafeAMSEBinaryProperty(inner)) return false;
        if (!inner->ClassPrivate || snapshot.type != "PODArray:" + inner->ClassPrivate->Name.ToString() +
            ":" + std::to_string(inner->ElementSize)) return false;
        const std::size_t delimiter = snapshot.value.find(':');
        if (delimiter == std::string::npos) return false;
        int count = 0;
        try { count = std::stoi(snapshot.value.substr(0, delimiter)); }
        catch (...) { return false; }
        if (count < 0 || count > 1000000) return false;
        std::vector<std::uint8_t> bytes;
        if (!HexToBytes(snapshot.value.substr(delimiter + 1), &bytes)) return false;
        const std::size_t expected = static_cast<std::size_t>(count) *
            static_cast<std::size_t>(inner->ElementSize);
        if (bytes.size() != expected || expected > kMaximumAMSEMetadataArrayBytes) return false;
        struct RawArray { void* data; std::int32_t num; std::int32_t max; };
        auto* array = reinterpret_cast<RawArray*>(base);
        if (expected == 0) {
            array->num = 0;
            return true;
        }
        void* memory = SDK::FMemory::Realloc(array->data, expected, 0);
        if (!memory) return false;
        std::memcpy(memory, bytes.data(), expected);
        array->data = memory;
        array->num = count;
        array->max = count;
        return true;
    }
    if ((snapshot.type.rfind("PODStruct:", 0) == 0 ||
         snapshot.type.rfind("RAW:", 0) == 0)) {
        std::vector<std::uint8_t> bytes;
        if (!HexToBytes(snapshot.value, &bytes)) return false;
        const std::size_t available = static_cast<std::size_t>(property->ElementSize) *
            static_cast<std::size_t>(std::max(1, property->ArrayDim));
        if (bytes.size() != available || available > 4096) return false;
        if (snapshot.type.rfind("PODStruct:", 0) == 0) {
            if (actualType != "StructProperty" || !IsSafeAMSEBinaryProperty(property)) return false;
            auto* structure = static_cast<SDK::FStructProperty*>(property);
            const std::string name = structure->Struct ? structure->Struct->GetName() : "Unknown";
            if (snapshot.type != "PODStruct:" + name + ":" + std::to_string(available)) return false;
        } else {
            const bool numeric = actualType == "ByteProperty" || actualType == "EnumProperty" ||
                actualType == "FloatProperty" || actualType == "DoubleProperty" ||
                actualType == "Int8Property" || actualType == "Int16Property" ||
                actualType == "IntProperty" || actualType == "Int64Property" ||
                actualType == "UInt16Property" || actualType == "UInt32Property" || actualType == "UInt64Property";
            // Reject RAW-tag spoofing of UObject/FString/container memory.
            if (!numeric || snapshot.type != "RAW:" + actualType + ":" + std::to_string(available)) return false;
        }
        std::memcpy(base, bytes.data(), bytes.size());
        return true;
    }
    return false;
}

AMSEActorMetadata CaptureAMSEActorState(SDK::AActor* actor) {
    AMSEActorMetadata metadata;
    if (!actor) return metadata;
    metadata.captured = true;
    metadata.replicates = actor->bReplicates != 0;
    metadata.replicateMovement = actor->bReplicateMovement != 0;
    metadata.hidden = actor->bHidden != 0;
    metadata.collisionEnabled = actor->GetActorEnableCollision();
    metadata.tickEnabled = actor->IsActorTickEnabled();
    metadata.canBeDamaged = actor->bCanBeDamaged != 0;
    metadata.tickInterval = actor->GetActorTickInterval();
    metadata.initialLifeSpan = actor->InitialLifeSpan;
    metadata.customTimeDilation = actor->CustomTimeDilation;
    metadata.netCullDistanceSquared = actor->NetCullDistanceSquared;
    metadata.netUpdateFrequency = actor->NetUpdateFrequency;
    metadata.minNetUpdateFrequency = actor->MinNetUpdateFrequency;
    metadata.netPriority = actor->NetPriority;
    metadata.inputPriority = actor->InputPriority;
    metadata.netDormancy = static_cast<int>(actor->NetDormancy);
    metadata.spawnCollisionHandling = static_cast<int>(actor->SpawnCollisionHandlingMethod);
    metadata.ownerPath = SoftObjectReferencePath(actor->GetOwner());
    metadata.instigatorPath = SoftObjectReferencePath(actor->GetInstigator());
    metadata.attachParentPath = SoftObjectReferencePath(actor->GetAttachParentActor());
    metadata.attachSocketName = actor->GetAttachParentSocketName().ToString();
    for (int i = 0; i < actor->Tags.Num(); ++i) {
        if (actor->Tags.IsValidIndex(i)) metadata.tags.push_back(actor->Tags[i].ToString());
    }
    return metadata;
}

AMSEComponentSnapshot CaptureAMSEComponentState(SDK::UActorComponent* component) {
    AMSEComponentSnapshot snapshot;
    snapshot.name = component->GetName();
    snapshot.classPath = native::ClassPath(component);
    snapshot.stateCaptured = true;
    snapshot.active = component->IsActive();
    snapshot.autoActivate = component->bAutoActivate != 0;
    snapshot.tickEnabled = component->IsComponentTickEnabled();
    snapshot.replicates = component->bReplicates != 0;
    snapshot.tickInterval = component->GetComponentTickInterval();
    for (int tagIndex = 0; tagIndex < component->ComponentTags.Num(); ++tagIndex) {
        if (component->ComponentTags.IsValidIndex(tagIndex)) {
            snapshot.tags.push_back(component->ComponentTags[tagIndex].ToString());
        }
    }

    snapshot.sceneComponent = component->IsA(SDK::USceneComponent::StaticClass());
    if (snapshot.sceneComponent) {
        auto* scene = static_cast<SDK::USceneComponent*>(component);
        snapshot.relativeTransform = SDK::UKismetMathLibrary::MakeTransform(
            scene->RelativeLocation, scene->RelativeRotation, scene->RelativeScale3D);
        if (SDK::USceneComponent* parent = scene->GetAttachParent()) {
            snapshot.attachParentComponentName = parent->GetName();
        }
        snapshot.attachSocketName = scene->GetAttachSocketName().ToString();
        snapshot.absoluteLocation = scene->bAbsoluteLocation != 0;
        snapshot.absoluteRotation = scene->bAbsoluteRotation != 0;
        snapshot.absoluteScale = scene->bAbsoluteScale != 0;
        snapshot.visible = scene->IsVisible();
        snapshot.hiddenInGame = scene->bHiddenInGame != 0;
        snapshot.mobility = static_cast<int>(scene->Mobility);
    }

    snapshot.primitiveComponent = component->IsA(SDK::UPrimitiveComponent::StaticClass());
    if (snapshot.primitiveComponent) {
        auto* primitive = static_cast<SDK::UPrimitiveComponent*>(component);
        const SDK::FName noBone{};
        snapshot.simulatingPhysics = primitive->IsSimulatingPhysics(noBone);
        snapshot.physicsLinearVelocity = primitive->GetPhysicsLinearVelocity(noBone);
        snapshot.physicsAngularVelocity = primitive->GetPhysicsAngularVelocityInDegrees(noBone);
    }
    return snapshot;
}

AMSEActorMetadata CaptureAMSEActorMetadata(SDK::AActor* actor) {
    AMSEActorMetadata metadata = CaptureAMSEActorState(actor);
    if (!actor) return metadata;
    metadata.properties = CaptureAMSEProperties(actor, actor, "Actor");
    auto components = actor->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UActorComponent::StaticClass()));
    AMSEOwnedArray<SDK::UActorComponent*> release{components};
    for (int i = 0; i < components.Num(); ++i) {
        if (!components.IsValidIndex(i) || !components[i]) continue;
        auto snapshot = CaptureAMSEComponentState(components[i]);
        snapshot.properties = CaptureAMSEProperties(actor, components[i], "ActorComponent");
        metadata.components.push_back(std::move(snapshot));
    }
    return metadata;
}



#include "AMSEReflectedProperties.inl"

void ApplyAMSEActorMetadata(
    SDK::UWorld* world,
    SDK::AActor* actor,
    const AMSEActorMetadata& metadata) {
    if (!world || !actor) return;
    if (!metadata.captured) {
        for(const auto& property:metadata.reflectedProperties)(void)ApplyAMSEReflectedProperty(world,actor,property);
        return;
    }
    actor->SetReplicates(metadata.replicates);
    actor->SetReplicateMovement(metadata.replicateMovement);
    actor->SetActorHiddenInGame(metadata.hidden);
    actor->SetActorEnableCollision(metadata.collisionEnabled);
    actor->SetActorTickEnabled(metadata.tickEnabled);
    actor->SetActorTickInterval(metadata.tickInterval);
    actor->bCanBeDamaged = metadata.canBeDamaged ? 1 : 0;
    actor->InitialLifeSpan = metadata.initialLifeSpan;
    actor->CustomTimeDilation = metadata.customTimeDilation;
    actor->NetCullDistanceSquared = metadata.netCullDistanceSquared;
    actor->NetUpdateFrequency = metadata.netUpdateFrequency;
    actor->MinNetUpdateFrequency = metadata.minNetUpdateFrequency;
    actor->NetPriority = metadata.netPriority;
    actor->InputPriority = metadata.inputPriority;
    actor->SetNetDormancy(static_cast<SDK::ENetDormancy>(metadata.netDormancy));
    actor->SpawnCollisionHandlingMethod =
        static_cast<SDK::ESpawnActorCollisionHandlingMethod>(metadata.spawnCollisionHandling);
    actor->Tags.Clear();
    for (const std::string& tag : metadata.tags) actor->Tags.Add(FNameFromUtf8(tag));

    for (const AMSEPropertySnapshot& property : metadata.properties) {
        (void)ApplyAMSEProperty(world, actor, actor, property);
    }

    auto components = actor->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UActorComponent::StaticClass()));
    AMSEOwnedArray<SDK::UActorComponent*> release{components};
    for (const AMSEComponentSnapshot& saved : metadata.components) {
        SDK::UActorComponent* target = nullptr;
        for (int i = 0; i < components.Num(); ++i) {
            if (!components.IsValidIndex(i)) continue;
            SDK::UActorComponent* component = components[i];
            if (component && component->GetName() == saved.name) {
                target = component;
                break;
            }
        }
        if (!target) continue;
        if (saved.stateCaptured) {
            target->SetAutoActivate(saved.autoActivate);
            target->SetActive(saved.active, true);
            target->SetComponentTickInterval(saved.tickInterval);
            target->SetComponentTickEnabled(saved.tickEnabled);
            target->SetIsReplicated(saved.replicates);
            target->ComponentTags.Clear();
            for (const std::string& tag : saved.tags) {
                target->ComponentTags.Add(FNameFromUtf8(tag));
            }
        }
        if (saved.sceneComponent && target->IsA(SDK::USceneComponent::StaticClass())) {
            auto* scene = static_cast<SDK::USceneComponent*>(target);
            if (saved.stateCaptured) {
                scene->SetMobility(static_cast<SDK::EComponentMobility>(saved.mobility));
                scene->SetAbsolute(
                    saved.absoluteLocation, saved.absoluteRotation, saved.absoluteScale);
            }
            if (!saved.attachParentComponentName.empty()) {
                SDK::USceneComponent* savedParent = nullptr;
                for (int parentIndex = 0; parentIndex < components.Num(); ++parentIndex) {
                    if (!components.IsValidIndex(parentIndex)) continue;
                    SDK::UActorComponent* candidate = components[parentIndex];
                    if (candidate && candidate->GetName() == saved.attachParentComponentName &&
                        candidate->IsA(SDK::USceneComponent::StaticClass())) {
                        savedParent = static_cast<SDK::USceneComponent*>(candidate);
                        break;
                    }
                }
                if (savedParent && savedParent != scene) {
                    scene->K2_AttachTo(
                        savedParent, FNameFromUtf8(saved.attachSocketName),
                        SDK::EAttachLocation::KeepRelativeOffset, false);
                }
            }
            SDK::FHitResult hit{};
            scene->K2_SetRelativeTransform(saved.relativeTransform, false, &hit, true);
            if (saved.stateCaptured) {
                scene->SetVisibility(saved.visible, false);
                scene->SetHiddenInGame(saved.hiddenInGame, false);
            }
        }
        for (const AMSEPropertySnapshot& property : saved.properties) {
            (void)ApplyAMSEProperty(world, actor, target, property);
        }
        if (saved.stateCaptured && saved.primitiveComponent &&
            target->IsA(SDK::UPrimitiveComponent::StaticClass())) {
            auto* primitive = static_cast<SDK::UPrimitiveComponent*>(target);
            const SDK::FName noBone{};
            primitive->SetSimulatePhysics(saved.simulatingPhysics);
            if (saved.simulatingPhysics) {
                primitive->SetPhysicsLinearVelocity(
                    saved.physicsLinearVelocity, false, noBone);
                primitive->SetPhysicsAngularVelocityInDegrees(
                    saved.physicsAngularVelocity, false, noBone);
            }
        }
    }

    // Cross-Actor references are applied last, after every AMSE Actor has been
    // spawned, so Owner/Instigator links can resolve records later in the file.
    if (!metadata.ownerPath.empty()) {
        actor->SetOwner(ResolveAMSEActorReference(world, metadata.ownerPath));
    }
    if (!metadata.instigatorPath.empty()) {
        SDK::AActor* target = ResolveAMSEActorReference(world, metadata.instigatorPath);
        actor->Instigator = target && target->IsA(SDK::APawn::StaticClass())
            ? static_cast<SDK::APawn*>(target) : nullptr;
    }
    if (!metadata.attachParentPath.empty()) {
        if (SDK::AActor* parent =
                ResolveAMSEActorReference(world, metadata.attachParentPath)) {
            actor->K2_AttachToActor(
                parent, FNameFromUtf8(metadata.attachSocketName),
                SDK::EAttachmentRule::KeepWorld, SDK::EAttachmentRule::KeepWorld,
                SDK::EAttachmentRule::KeepWorld, false);
        }
    }
    for(const auto& property:metadata.reflectedProperties)(void)ApplyAMSEReflectedProperty(world,actor,property);
    actor->ForceNetUpdate();
}

// Object identity is the complete instance soft path, never the class path.
// Do not remove level/subobject suffixes: different instances of one class
// must survive import, save and repeated loads independently.
std::string AMSEObjectPath(std::string value) {
    const auto first=value.find_first_not_of(" \t\r\n");
    if(first==std::string::npos)return {};
    value=value.substr(first,value.find_last_not_of(" \t\r\n")-first+1);
    const auto quote=value.find('\'');
    if(quote!=std::string::npos && value.back()=='\'')value=value.substr(quote+1,value.size()-quote-2);
    const auto space=value.find(' ');
    if(space!=std::string::npos && space+1<value.size())value=value.substr(space+1);
    std::string lower=value;for(auto& c:lower)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
    const auto level=lower.find(".persistentlevel.");if(level!=std::string::npos)value[level]=':';
    const bool sdkPath=lower.find(".persistentlevel.")!=std::string::npos || lower.find(":persistentlevel.")!=std::string::npos;
    return !value.empty() && (value.front()=='/' || sdkPath) && value.find(':')!=std::string::npos?value:std::string{};
}
std::string AMSEObjectKey(const std::string& value) {
    auto path=AMSEObjectPath(value);
    for(auto& c:path)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
    return path;
}
void DeduplicateAMSERecords(std::vector<AMSERecord>& records,SDK::UWorld* world=nullptr) {
    std::unordered_map<std::string,std::size_t> seen;
    std::vector<AMSERecord> unique;unique.reserve(records.size());
    for(auto& record:records) {
        if(world && native::IsLiveActor(record.actor,world))record.sourcePath=SoftObjectReferencePath(record.actor);
        auto key=AMSEObjectKey(record.sourcePath);if(key.empty())key=AMSEObjectKey(record.name);
        if(!key.empty()) {
            const auto [it,inserted]=seen.emplace(key,unique.size());
            if(!inserted){auto& original=unique[it->second];if(!record.name.empty())original.referenceAliases.push_back(record.name);if(!record.sourcePath.empty())original.referenceAliases.push_back(record.sourcePath);continue;}
        }
        unique.push_back(std::move(record));
    }
    records=std::move(unique);
}
// Receipts contain paths only, never stale UObject pointers. They are cleared
// on travel and resolved against a single snapshot of the current world's
// actors, so no asset loading or global UObject scan is needed to deduplicate.
std::unordered_map<std::string,std::string> gAMSEInstanceReceipts;

// Serializes AMSE data. A null world serializes only the
// captured values; it never refreshes or touches a live UObject.
std::string BoundActorTemplatePath(SDK::AActor* actor);

bool WriteNativeAMSEDocument(std::ostream& file, std::vector<AMSERecord>& records,
    const std::vector<std::string>& deletes, const std::vector<AMSEMoveRecord>& moves,
    SDK::UWorld* world = nullptr) {
    file << std::setprecision(std::numeric_limits<float>::max_digits10);
    file << "SEMOD_AMSE_NATIVE_V4\n";
    for (std::size_t recordIndex = 0; recordIndex < records.size(); ++recordIndex) {
        AMSERecord& record = records[recordIndex];
        SDK::FTransform transform = record.transform;
        if (world && record.actor && native::IsLiveActor(record.actor, world)) {
            if(record.templatePath.empty())record.templatePath=BoundActorTemplatePath(record.actor);
            transform = SDK::UKismetMathLibrary::MakeTransform(
                record.actor->K2_GetActorLocation(),
                record.actor->K2_GetActorRotation(),
                record.actor->GetActorScale3D());
            record.transform = transform;
            auto reflected=std::move(record.metadata.reflectedProperties);
            record.metadata = CaptureAMSEActorMetadata(record.actor);
            record.metadata.reflectedProperties=std::move(reflected);
        }
        SDK::FVector location{};
        SDK::FRotator rotation{};
        SDK::FVector scale{1.0f, 1.0f, 1.0f};
        SDK::UKismetMathLibrary::BreakTransform(transform, &location, &rotation, &scale);
        file << "A\t" << std::quoted(record.classPath) << '\t'
             << std::quoted(record.name) << '\t'
             << location.X << '\t' << location.Y << '\t' << location.Z << '\t'
             << rotation.Pitch << '\t' << rotation.Yaw << '\t' << rotation.Roll << '\t'
             << scale.X << '\t' << scale.Y << '\t' << scale.Z << '\n';
        if(world && native::IsLiveActor(record.actor,world))record.sourcePath=SoftObjectReferencePath(record.actor);
        if(!record.sourcePath.empty() || !record.persistentId.empty() || !record.templatePath.empty()) {
            const auto editor=std::string("{\"sourcePath\":\"")+JsonEscape(record.sourcePath)+"\",\"id\":\""+JsonEscape(record.persistentId)+"\",\"templatePath\":\""+JsonEscape(record.templatePath)+"\"}";
            file << "E\t" << recordIndex << '\t' << std::quoted(BytesToHex(editor.data(),editor.size())) << '\n';
        }

        const AMSEActorMetadata& metadata = record.metadata;
        for(const auto& property:metadata.reflectedProperties) {
            file << "J\t" << recordIndex << '\t' << std::quoted(property.componentName) << '\t'
                << std::quoted(property.ownerFullName) << '\t' << std::quoted(property.name) << '\t'
                << std::quoted(property.type) << '\t' << property.arrayIndex << '\t'
                << std::quoted(BytesToHex(property.value.data(),property.value.size())) << '\t'
                << std::quoted(BytesToHex(property.schema.data(),property.schema.size())) << '\t'
                << std::quoted(BytesToHex(property.original.data(),property.original.size())) << '\n';
        }
        if (metadata.captured) {
            file << "S\t" << recordIndex << '\t'
                 << metadata.replicates << '\t' << metadata.replicateMovement << '\t'
                 << metadata.hidden << '\t' << metadata.collisionEnabled << '\t'
                 << metadata.tickEnabled << '\t' << metadata.canBeDamaged << '\t'
                 << metadata.tickInterval << '\t' << metadata.initialLifeSpan << '\t'
                 << metadata.customTimeDilation << '\t' << metadata.netCullDistanceSquared << '\t'
                 << metadata.netUpdateFrequency << '\t' << metadata.minNetUpdateFrequency << '\t'
                 << metadata.netPriority << '\t' << metadata.inputPriority << '\t'
                 << metadata.netDormancy << '\t' << metadata.spawnCollisionHandling << '\t'
                 << std::quoted(metadata.ownerPath) << '\t'
                 << std::quoted(metadata.instigatorPath) << '\n';
            file << "R\t" << recordIndex << '\t'
                 << std::quoted(metadata.attachParentPath) << '\t'
                 << std::quoted(metadata.attachSocketName) << '\n';
            for (const std::string& tag : metadata.tags) {
                file << "T\t" << recordIndex << '\t' << std::quoted(tag) << '\n';
            }
            for (const AMSEPropertySnapshot& property : metadata.properties) {
                file << "P\t" << recordIndex << '\t'
                     << std::quoted(property.ownerClass) << '\t'
                     << std::quoted(property.name) << '\t'
                     << std::quoted(property.type) << '\t'
                     << std::quoted(BytesToHex(property.value.data(), property.value.size())) << '\n';
            }
            for (std::size_t componentIndex = 0;
                 componentIndex < metadata.components.size(); ++componentIndex) {
                const AMSEComponentSnapshot& component = metadata.components[componentIndex];
                SDK::FVector relLocation{};
                SDK::FRotator relRotation{};
                SDK::FVector relScale{1.0f, 1.0f, 1.0f};
                SDK::UKismetMathLibrary::BreakTransform(
                    component.relativeTransform, &relLocation, &relRotation, &relScale);
                file << "C\t" << recordIndex << '\t' << componentIndex << '\t'
                     << std::quoted(component.name) << '\t'
                     << std::quoted(component.classPath) << '\t'
                     << component.sceneComponent << '\t'
                     << relLocation.X << '\t' << relLocation.Y << '\t' << relLocation.Z << '\t'
                     << relRotation.Pitch << '\t' << relRotation.Yaw << '\t' << relRotation.Roll << '\t'
                     << relScale.X << '\t' << relScale.Y << '\t' << relScale.Z << '\t'
                     << component.stateCaptured << '\t' << component.active << '\t'
                     << component.autoActivate << '\t' << component.tickEnabled << '\t'
                     << component.replicates << '\t' << component.tickInterval << '\t'
                     << component.absoluteLocation << '\t' << component.absoluteRotation << '\t'
                     << component.absoluteScale << '\t' << component.visible << '\t'
                     << component.hiddenInGame << '\t' << component.mobility << '\t'
                     << component.primitiveComponent << '\t' << component.simulatingPhysics << '\t'
                     << component.physicsLinearVelocity.X << '\t'
                     << component.physicsLinearVelocity.Y << '\t'
                     << component.physicsLinearVelocity.Z << '\t'
                     << component.physicsAngularVelocity.X << '\t'
                     << component.physicsAngularVelocity.Y << '\t'
                     << component.physicsAngularVelocity.Z << '\t'
                     << std::quoted(component.attachParentComponentName) << '\t'
                     << std::quoted(component.attachSocketName) << '\n';
                for (const std::string& tag : component.tags) {
                    file << "G\t" << recordIndex << '\t' << componentIndex << '\t'
                         << std::quoted(tag) << '\n';
                }
                for (const AMSEPropertySnapshot& property : component.properties) {
                    file << "Q\t" << recordIndex << '\t' << componentIndex << '\t'
                         << std::quoted(property.ownerClass) << '\t'
                         << std::quoted(property.name) << '\t'
                         << std::quoted(property.type) << '\t'
                         << std::quoted(BytesToHex(property.value.data(), property.value.size())) << '\n';
                }
            }
        }
    }
    for (const std::string& pathValue : deletes) {
        file << "D\t" << std::quoted(pathValue) << '\n';
    }
    for (const AMSEMoveRecord& move : moves) {
        SDK::FVector location{};
        SDK::FRotator rotation{};
        SDK::FVector scale{1.0f, 1.0f, 1.0f};
        SDK::UKismetMathLibrary::BreakTransform(
            move.transform, &location, &rotation, &scale);
        file << "M\t" << std::quoted(move.actorPath) << '\t'
             << location.X << '\t' << location.Y << '\t' << location.Z << '\t'
             << rotation.Pitch << '\t' << rotation.Yaw << '\t' << rotation.Roll << '\t'
             << scale.X << '\t' << scale.Y << '\t' << scale.Z << '\n';
    }
    return static_cast<bool>(file);
}

bool SaveNativeAMSEFile(const std::filesystem::path& path, SDK::UWorld* world) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    auto records=gState.amseRecords;
    DeduplicateAMSERecords(records,world);
    return WriteNativeAMSEDocument(file, records,
        gState.amseDeleteActors, gState.amseMoveRecords, world);
}

bool AMSEApplyBoundTransform(SDK::AActor* actor,const SDK::FTransform& transform);

#include "MapActorTemplate.inl"

bool ApplyNativeAMSERecords(SDK::UWorld* world) {
    if (!world) return false;
    bool anyAction = false;

    DeduplicateAMSERecords(gState.amseRecords);
    std::unordered_map<std::string,SDK::AActor*> existing;
    for(auto* actor:native::WorldActors(world))if(native::IsLiveActor(actor,world))existing.emplace(AMSEObjectKey(SoftObjectReferencePath(actor)),actor);
    auto resolve=[&](const AMSERecord& record)->SDK::AActor* {
        auto key=AMSEObjectKey(record.sourcePath);if(key.empty())key=AMSEObjectKey(record.name);
        auto found=existing.find(key);if(!key.empty()&&found!=existing.end())return found->second;
        const auto receipt=gAMSEInstanceReceipts.find(record.instanceKey);
        if(receipt!=gAMSEInstanceReceipts.end()){found=existing.find(receipt->second);if(found!=existing.end())return found->second;}
        return nullptr;
    };
    // Validate all matched identities before making any game changes.
    for(const auto& record:gState.amseRecords)if(auto* actor=resolve(record))if(native::ClassPath(actor)!=record.classPath)return false;
    std::unordered_map<const AMSERecord*,SDK::AActor*> templates;
    for(const auto& record:gState.amseRecords)if(!record.templatePath.empty()&&!resolve(record)){
        auto* type=AMSEFindLoadedClass(record.classPath);if(!type)return false;
        templates[&record]=ResolveActorTemplate(world,type,record.templatePath);
    }
    for(const auto& path:gState.amseDeleteActors)if(auto* source=ResolveAMSEActorReference(world,path)){
        RequireActorTemplateDeletable(source);
        for(const auto& entry:templates)if(entry.second==source)throw std::runtime_error("actor_template_source_required_by_copy");
    }
    gAMSEActorRestoreRemap.clear();
    for (AMSERecord& record : gState.amseRecords) {
        record.actor=resolve(record);
        if(!record.actor) {
            SDK::FVector location{},scale{1.0f,1.0f,1.0f};SDK::FRotator rotation{};
            SDK::UKismetMathLibrary::BreakTransform(record.transform,&location,&rotation,&scale);
            record.actor=native::SpawnActor(world,record.classPath,location,rotation,scale,nullptr);
            if(record.actor&&!record.templatePath.empty()){
                try{BindActorTemplate(world,record.actor,templates.at(&record));ConfigureActorTemplateNetwork(record.actor);}
                catch(...){record.actor->K2_DestroyActor();record.actor=nullptr;throw;}
            }
        }
        if(record.actor) {
            anyAction=true;
            const auto path=SoftObjectReferencePath(record.actor),key=AMSEObjectKey(path);
            existing[key]=record.actor;
            if(!record.instanceKey.empty())gAMSEInstanceReceipts[record.instanceKey]=key;
            if(!record.name.empty())gAMSEActorRestoreRemap[record.name]=record.actor;
            if(!record.sourcePath.empty())gAMSEActorRestoreRemap[record.sourcePath]=record.actor;
            for(const auto& alias:record.referenceAliases)gAMSEActorRestoreRemap[alias]=record.actor;
        }
    }

    // Pass 2: restore Actor flags, Blueprint/native variables, component
    // transforms/variables and references after every saved actor exists.
    for (AMSERecord& record : gState.amseRecords) {
        if (!record.actor) continue;
        ApplyAMSEActorMetadata(world, record.actor, record.metadata);
        if(HasActorTemplate(record.actor))ConfigureActorTemplateNetwork(record.actor);
    }
    gAMSEActorRestoreRemap.clear();
    // Root-component snapshot restoration may change world transforms. Commit
    // the saved world transforms afterwards, with parents before children.
    std::vector<std::pair<int,AMSERecord*>> transforms;
    for(auto& record:gState.amseRecords)if(record.actor && native::IsLiveActor(record.actor,world)) {
        int depth=0;std::unordered_set<SDK::AActor*> parents{record.actor};
        for(auto* parent=record.actor->GetAttachParentActor();parent;parent=parent->GetAttachParentActor()) {
            if(!native::IsLiveActor(parent,world) || !parents.insert(parent).second || ++depth>256)return false;
        }
        transforms.emplace_back(depth,&record);
    }
    std::stable_sort(transforms.begin(),transforms.end(),[](const auto& a,const auto& b){return a.first<b.first;});
    for(const auto& entry:transforms)if(!AMSEApplyBoundTransform(entry.second->actor,entry.second->transform))return false;

    for (const std::string& pathValue : gState.amseDeleteActors) {
        SDK::AActor* actor = ResolveAMSEActorReference(world, pathValue);
        if (!actor) continue;
        actor->SetReplicates(false);
        actor->K2_DestroyActor();
        anyAction = true;
    }
    for (const AMSEMoveRecord& move : gState.amseMoveRecords) {
        SDK::AActor* actor = ResolveAMSEActorReference(world, move.actorPath);
        if (!actor) continue;
        SDK::FHitResult hit{};
        actor->K2_SetActorTransform(move.transform, false, &hit, true);
        actor->ForceNetUpdate();
        anyAction = true;
    }
    return anyAction ||
        (gState.amseRecords.empty() && gState.amseDeleteActors.empty() &&
         gState.amseMoveRecords.empty());
}

bool ParseNativeAMSEDocument(std::istream& file, std::vector<AMSERecord>& records,
    std::vector<std::string>& deletes, std::vector<AMSEMoveRecord>& moves, bool editorUnit = false) {
    std::size_t editorRows = 0;
    std::string firstLine;
    if (!std::getline(file, firstLine)) return false;
    records.clear();
    deletes.clear();
    moves.clear();

    if (firstLine == "SEMOD_AMSE_NATIVE_V4" ||
        firstLine == "SEMOD_AMSE_NATIVE_V3") {
        const bool encodedPropertyPayloads = firstLine == "SEMOD_AMSE_NATIVE_V4";
        std::string line;
        while (std::getline(file, line)) {
            if (line.empty()) continue;
            if (editorUnit && (++editorRows > 4096 || line.size() > (1u << 20))) return false;
            std::istringstream row(line);
            char type = '\0';
            row >> type;
            if (row.peek() == '\t') row.get();
            if (editorUnit && type != 'A' && type != 'E' && type != 'S' && type != 'R' && type != 'T' && type != 'P' && type != 'C' && type != 'G' && type != 'Q' && type != 'J') return false;
            if (type == 'A') {
                if (editorUnit && !records.empty()) return false;
                AMSERecord record;
                SDK::FVector location{};
                SDK::FRotator rotation{};
                SDK::FVector scale{1.0f, 1.0f, 1.0f};
                if (!(row >> std::quoted(record.classPath))) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> std::quoted(record.name))) { if (editorUnit) return false; continue; }
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> location.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Z)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Pitch)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Yaw)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Roll)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Z)) { if (editorUnit) return false; continue; }
                record.transform = SDK::UKismetMathLibrary::MakeTransform(
                    location, rotation, scale);
                records.push_back(std::move(record));
            } else if (type == 'E') {
                std::size_t index=0;std::string encoded;std::vector<std::uint8_t> decoded;
                if(!(row>>index>>std::quoted(encoded)) || index>=records.size() || encoded.size()>(1u<<20) || !HexToBytes(encoded,&decoded))return false;
                const std::string editor(decoded.begin(),decoded.end());
                records[index].sourcePath=ReadString(editor,"sourcePath");
                records[index].templatePath=ReadString(editor,"templatePath");
                if(records[index].templatePath.size()>4096)return false;
                const auto id=ReadString(editor,"id");
                if(id.size()<=80 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos)records[index].persistentId=id;
            } else if (type == 'S') {
                std::size_t index = 0;
                if (!(row >> index) || index >= records.size()) { if (editorUnit) return false; continue; }
                AMSEActorMetadata& metadata = records[index].metadata;
                metadata.captured = true;
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); row >> metadata.replicates;
                tab(); row >> metadata.replicateMovement;
                tab(); row >> metadata.hidden;
                tab(); row >> metadata.collisionEnabled;
                tab(); row >> metadata.tickEnabled;
                tab(); row >> metadata.canBeDamaged;
                tab(); row >> metadata.tickInterval;
                tab(); row >> metadata.initialLifeSpan;
                tab(); row >> metadata.customTimeDilation;
                tab(); row >> metadata.netCullDistanceSquared;
                tab(); row >> metadata.netUpdateFrequency;
                tab(); row >> metadata.minNetUpdateFrequency;
                tab(); row >> metadata.netPriority;
                tab(); row >> metadata.inputPriority;
                tab(); row >> metadata.netDormancy;
                tab(); row >> metadata.spawnCollisionHandling;
                tab(); row >> std::quoted(metadata.ownerPath);
                tab(); row >> std::quoted(metadata.instigatorPath);
                if (editorUnit && row.fail()) return false;
            } else if (type == 'R') {
                std::size_t index = 0;
                if (!(row >> index) || index >= records.size()) { if (editorUnit) return false; continue; }
                auto& metadata = records[index].metadata;
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> std::quoted(metadata.attachParentPath))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(metadata.attachSocketName))) { if (editorUnit) return false; continue; }
            } else if (type == 'T') {
                std::size_t index = 0;
                if (!(row >> index) || index >= records.size()) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                std::string tag;
                if (row >> std::quoted(tag)) {
                    if (editorUnit && records[index].metadata.tags.size() >= 1024) return false;
                    records[index].metadata.tags.push_back(std::move(tag));
                }
            } else if (type == 'J') {
                std::size_t index=0; AMSEReflectedPropertySnapshot property;
                std::string value,schema,original,extra;
                if(!(row>>index) || index>=records.size() ||
                    !(row>>std::quoted(property.componentName)>>std::quoted(property.ownerFullName)>>std::quoted(property.name)
                        >>std::quoted(property.type)>>property.arrayIndex>>std::quoted(value)>>std::quoted(schema)>>std::quoted(original)) ||
                    (row>>extra) || property.arrayIndex<0 || property.arrayIndex>65535 || property.name.empty() ||
                    property.name.size()>1024 || property.componentName.size()>4096 || property.ownerFullName.size()>4096 ||
                    value.size()>(512u<<10) || schema.size()>(128u<<10) || original.size()>(512u<<10)) return false;
                auto decode=[](const std::string& source,std::string& target){std::vector<std::uint8_t> bytes;if(!HexToBytes(source,&bytes))return false;target.assign(bytes.begin(),bytes.end());return true;};
                if(!decode(value,property.value)||!decode(schema,property.schema)||!decode(original,property.original))return false;
                auto& properties=records[index].metadata.reflectedProperties;
                if(properties.size()>=4096 || (editorUnit&&!properties.empty()))return false;
                properties.push_back(std::move(property));
            } else if (type == 'P') {
                std::size_t index = 0;
                if (!(row >> index) || index >= records.size()) { if (editorUnit) return false; continue; }
                AMSEPropertySnapshot property;
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> std::quoted(property.ownerClass))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.name))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.type))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.value))) { if (editorUnit) return false; continue; }
                if (encodedPropertyPayloads) {
                    std::vector<std::uint8_t> decoded;
                    if (!HexToBytes(property.value, &decoded)) { if (editorUnit) return false; continue; }
                    property.value.assign(decoded.begin(), decoded.end());
                }
                if (editorUnit && !records[index].metadata.properties.empty()) return false;
                records[index].metadata.properties.push_back(std::move(property));
            } else if (type == 'C') {
                std::size_t actorIndex = 0;
                std::size_t componentIndex = 0;
                if (!(row >> actorIndex) || actorIndex >= records.size()) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> componentIndex)) { if (editorUnit) return false; continue; }
                if (editorUnit && componentIndex != 0) return false;
                AMSEComponentSnapshot component;
                SDK::FVector location{};
                SDK::FRotator rotation{};
                SDK::FVector scale{1.0f, 1.0f, 1.0f};
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> std::quoted(component.name))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(component.classPath))) { if (editorUnit) return false; continue; }
                tab(); row >> component.sceneComponent;
                tab(); if (!(row >> location.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Z)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Pitch)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Yaw)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Roll)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Z)) { if (editorUnit) return false; continue; }
                component.relativeTransform = SDK::UKismetMathLibrary::MakeTransform(
                    location, rotation, scale);
                if (encodedPropertyPayloads) {
                    bool stateOk = true;
                    auto readState = [&](auto& value) {
                        tab();
                        if (!(row >> value)) stateOk = false;
                    };
                    readState(component.stateCaptured);
                    readState(component.active);
                    readState(component.autoActivate);
                    readState(component.tickEnabled);
                    readState(component.replicates);
                    readState(component.tickInterval);
                    readState(component.absoluteLocation);
                    readState(component.absoluteRotation);
                    readState(component.absoluteScale);
                    readState(component.visible);
                    readState(component.hiddenInGame);
                    readState(component.mobility);
                    readState(component.primitiveComponent);
                    readState(component.simulatingPhysics);
                    readState(component.physicsLinearVelocity.X);
                    readState(component.physicsLinearVelocity.Y);
                    readState(component.physicsLinearVelocity.Z);
                    readState(component.physicsAngularVelocity.X);
                    readState(component.physicsAngularVelocity.Y);
                    readState(component.physicsAngularVelocity.Z);
                    tab(); if (!(row >> std::quoted(component.attachParentComponentName))) stateOk = false;
                    tab(); if (!(row >> std::quoted(component.attachSocketName))) stateOk = false;
                    if (!stateOk) { if (editorUnit) return false; component.stateCaptured = false; }
                }
                auto& components = records[actorIndex].metadata.components;
                if (componentIndex > 100000) { if (editorUnit) return false; continue; }
                if (components.size() <= componentIndex) components.resize(componentIndex + 1);
                components[componentIndex] = std::move(component);
            } else if (type == 'G') {
                std::size_t actorIndex = 0;
                std::size_t componentIndex = 0;
                if (!(row >> actorIndex) || actorIndex >= records.size()) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> componentIndex)) { if (editorUnit) return false; continue; }
                if (editorUnit && componentIndex != 0) return false;
                auto& components = records[actorIndex].metadata.components;
                if (componentIndex >= components.size()) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                std::string tag;
                if (row >> std::quoted(tag)) {
                    if (editorUnit && components[componentIndex].tags.size() >= 1024) return false;
                    components[componentIndex].tags.push_back(std::move(tag));
                }
            } else if (type == 'Q') {
                std::size_t actorIndex = 0;
                std::size_t componentIndex = 0;
                if (!(row >> actorIndex) || actorIndex >= records.size()) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> componentIndex)) { if (editorUnit) return false; continue; }
                if (editorUnit && componentIndex != 0) return false;
                auto& components = records[actorIndex].metadata.components;
                if (componentIndex >= components.size()) { if (editorUnit) return false; continue; }
                AMSEPropertySnapshot property;
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> std::quoted(property.ownerClass))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.name))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.type))) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> std::quoted(property.value))) { if (editorUnit) return false; continue; }
                if (encodedPropertyPayloads) {
                    std::vector<std::uint8_t> decoded;
                    if (!HexToBytes(property.value, &decoded)) { if (editorUnit) return false; continue; }
                    property.value.assign(decoded.begin(), decoded.end());
                }
                if (editorUnit && !components[componentIndex].properties.empty()) return false;
                components[componentIndex].properties.push_back(std::move(property));
            } else if (type == 'D') {
                std::string value;
                if (row >> std::quoted(value)) deletes.push_back(std::move(value));
            } else if (type == 'M') {
                AMSEMoveRecord move;
                SDK::FVector location{};
                SDK::FRotator rotation{};
                SDK::FVector scale{1.0f, 1.0f, 1.0f};
                if (!(row >> std::quoted(move.actorPath))) { if (editorUnit) return false; continue; }
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> location.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Z)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Pitch)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Yaw)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Roll)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Z)) { if (editorUnit) return false; continue; }
                move.transform = SDK::UKismetMathLibrary::MakeTransform(
                    location, rotation, scale);
                moves.push_back(std::move(move));
            }
        }
    } else if (firstLine == "SEMOD_AMSE_NATIVE_V2") {
        // V2 compatibility: Actor transforms + delete paths + location-only
        // move records are upgraded in memory to V4.  Metadata defaults are
        // constructor values and will be fully captured on the next save.
        std::string line;
        while (std::getline(file, line)) {
            if (line.empty()) continue;
            if (editorUnit && (++editorRows > 4096 || line.size() > (1u << 20))) return false;
            std::istringstream row(line);
            char type = '\0';
            row >> type;
            if (row.peek() == '\t') row.get();
            if (editorUnit && type != 'A' && type != 'S' && type != 'R' && type != 'T' && type != 'P' && type != 'C' && type != 'G' && type != 'Q') return false;
            if (type == 'A') {
                if (editorUnit && !records.empty()) return false;
                AMSERecord record;
                SDK::FVector location{};
                SDK::FRotator rotation{};
                SDK::FVector scale{1.0f, 1.0f, 1.0f};
                if (!(row >> std::quoted(record.classPath))) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> std::quoted(record.name))) { if (editorUnit) return false; continue; }
                auto tab = [&]() { if (row.peek() == '\t') row.get(); };
                tab(); if (!(row >> location.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> location.Z)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Pitch)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Yaw)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> rotation.Roll)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.X)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Y)) { if (editorUnit) return false; continue; }
                tab(); if (!(row >> scale.Z)) { if (editorUnit) return false; continue; }
                record.transform = SDK::UKismetMathLibrary::MakeTransform(location, rotation, scale);
                records.push_back(std::move(record));
            } else if (type == 'D') {
                std::string value;
                if (row >> std::quoted(value)) deletes.push_back(std::move(value));
            } else if (type == 'M') {
                AMSEMoveRecord move;
                SDK::FVector destination{};
                if (!(row >> std::quoted(move.actorPath))) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> destination.X)) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> destination.Y)) { if (editorUnit) return false; continue; }
                if (row.peek() == '\t') row.get();
                if (!(row >> destination.Z)) { if (editorUnit) return false; continue; }
                move.transform = SDK::UKismetMathLibrary::MakeTransform(
                    destination, SDK::FRotator{}, SDK::FVector{1.0f, 1.0f, 1.0f});
                moves.push_back(std::move(move));
            }
        }
    } else {
        // Backward compatibility with the first native rewrite's tab-separated
        // ActorClass/ActorTransform records.  These are upgraded to V4 in
        // memory and gain full metadata the next time the user saves them.
        std::vector<std::string> lines{firstLine};
        std::string line;
        while (std::getline(file, line)) lines.push_back(std::move(line));
        for (const std::string& legacyLine : lines) {
            std::istringstream row(legacyLine);
            AMSERecord record;
            SDK::FVector location{};
            SDK::FRotator rotation{};
            SDK::FVector scale{1.0f, 1.0f, 1.0f};
            bool destroyRecord = false;
            bool moveRecord = false;
            if (!std::getline(row, record.classPath, '\t')) { if (editorUnit) return false; continue; }
            if (!std::getline(row, record.name, '\t')) { if (editorUnit) return false; continue; }
            if (!(row >> location.X)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> location.Y)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> location.Z)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> rotation.Pitch)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> rotation.Yaw)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> rotation.Roll)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> scale.X)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> scale.Y)) { if (editorUnit) return false; continue; } row.ignore(1);
            if (!(row >> scale.Z)) { if (editorUnit) return false; continue; } row.ignore(1);
            row >> destroyRecord; row.ignore(1); row >> moveRecord;
            record.transform = SDK::UKismetMathLibrary::MakeTransform(location, rotation, scale);
            if (!destroyRecord && !moveRecord) records.push_back(std::move(record));
        }
    }

    return true;
}

bool LoadNativeAMSEFile(const std::filesystem::path& path, SDK::UWorld* world, bool applyRecords) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::vector<AMSERecord> records;
    std::vector<std::string> deletes;
    std::vector<AMSEMoveRecord> moves;
    if (!ParseNativeAMSEDocument(file, records, deletes, moves)) return false;
    // Stable fallback for V2/V3/V4 files without editor IDs. Repeated load
    // of the same file reuses its previously spawned instances in this world.
    auto fileKey=path.lexically_normal().generic_string();
    for(auto& c:fileKey)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
    for(std::size_t i=0;i<records.size();++i)records[i].instanceKey=records[i].persistentId.empty()?"file:"+fileKey+"|"+std::to_string(i)+"|"+records[i].name:"id:"+records[i].persistentId;
    DeduplicateAMSERecords(records);
    gState.amseRecords = std::move(records);
    gState.amseDeleteActors = std::move(deletes);
    gState.amseMoveRecords = std::move(moves);
    return !applyRecords || ApplyNativeAMSERecords(world);
}

#include "AMSEObjectSupport.inl"

bool AMSEApplyBoundTransform(SDK::AActor* actor,const SDK::FTransform& transform) {
    if(!native::IsLiveActor(actor,ExecutionWorld()))return false;
    if(!actor->RootComponent)return true;
    AMSEMobilityScope mobility(actor->RootComponent);
    SDK::FHitResult hit{};
    const bool changed=actor->K2_SetActorTransform(transform,false,&hit,true);
    if(changed && native::IsLiveActor(actor,ExecutionWorld()))actor->ForceNetUpdate();
    return changed;
}

std::vector<SDK::AActor*> ActorsBetweenAMSEPoints(SDK::UWorld* world) {
    std::vector<SDK::AActor*> result;
    if (!world || !gState.savedLocations.contains(-100) ||
        !gState.savedLocations.contains(-101)) return result;
    const SDK::FVector a = gState.savedLocations[-100];
    const SDK::FVector b = gState.savedLocations[-101];
    const SDK::FVector low{
        std::min(a.X, b.X), std::min(a.Y, b.Y), std::min(a.Z, b.Z)};
    const SDK::FVector high{
        std::max(a.X, b.X), std::max(a.Y, b.Y), std::max(a.Z, b.Z)};
    for (SDK::AActor* actor : WorldActors(world)) {
        if (!actor || actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
        const SDK::FVector location = actor->K2_GetActorLocation();
        if (location.X < low.X || location.X > high.X ||
            location.Y < low.Y || location.Y > high.Y ||
            location.Z < low.Z || location.Z > high.Z) continue;
        result.push_back(actor);
    }
    return result;
}


std::filesystem::path AMSEAutoLoadConfigPath() {
    return RuntimeDataPath("AMSE") / "autoload.tsv";
}

bool SaveAMSEAutoLoadConfig() {
    const auto path = AMSEAutoLoadConfigPath();
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << "SEMOD_AMSE_AUTOLOAD_V1\n";
    file << "E\t" << (gState.amseAutoLoad ? 1 : 0) << '\n';
    for (const AutoLoadRecord& entry : gState.autoLoads) {
        file << "A\t" << std::quoted(entry.saveName) << '\t'
             << std::quoted(entry.mapName) << '\n';
    }
    return static_cast<bool>(file);
}

void LoadAMSEAutoLoadConfig() {
    if (gState.amseAutoLoadConfigLoaded) return;
    gState.amseAutoLoadConfigLoaded = true;
    gState.autoLoads.clear();
    std::ifstream file(AMSEAutoLoadConfigPath(), std::ios::binary);
    if (!file) return;
    std::string firstLine;
    if (!std::getline(file, firstLine) ||
        firstLine != "SEMOD_AMSE_AUTOLOAD_V1") return;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        std::istringstream row(line);
        char type = '\0';
        row >> type;
        if (row.peek() == '\t') row.get();
        if (type == 'E') {
            int enabled = 0;
            if (row >> enabled) gState.amseAutoLoad = enabled != 0;
        } else if (type == 'A') {
            AutoLoadRecord entry;
            if (!(row >> std::quoted(entry.saveName))) continue;
            if (row.peek() == '\t') row.get();
            if (!(row >> std::quoted(entry.mapName))) continue;
            gState.autoLoads.push_back(std::move(entry));
        }
    }
    gState.toggles["legacy.WBP_AMSE.CheckBox_111"] = gState.amseAutoLoad;
    ++gState.autoLoadRevision;
}

std::string RuntimeWorldIdentity(SDK::UWorld* world) {
    if (!world) return {};
    // UWorld normally changes on travel, but seamless/server travel can retain
    // a world object while replacing the persistent level. Include the current
    // level name so every map transition invalidates world-owned resources.
    std::string identity = world->GetName();
    identity.push_back('|');
    identity += SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
    return identity;
}

void ResetWorldBoundRuntimeState(
    SDK::UWorld* world,
    const std::string& worldIdentity) {
    gState.lastWorld = world;
    gState.lastPersistentLevel = world ? world->PersistentLevel : nullptr;
    gState.persistentLifecycleController = nullptr;
    gState.persistentLifecyclePawn = nullptr;
    gState.lastPersistentLifecycleBindingCheckAt = 0.0;
    gState.lastWorldName = worldIdentity;
    gState.lastWorldIdentityCheckAt = 0.0;
    ++gState.worldLifecycleRevision;
    ClearActorTemplates();
    gAMSEInstanceReceipts.clear();
    // Do not reset startupTravel* here.  This function is called for every
    // world/persistent-level rebind, including transient travel boundaries.
    // The startup skip animation action is session-scoped and must be consumed
    // at most once per injected DLL process.
    gState.startupTravelWorld = world;

    // These pointers belong to the previous UWorld. Never call into them after
    // travel; dropping them is safer and the old world owns their destruction.
    gState.entityClassCache.Clear();
    if (!world || gState.entityIndexWorld != world ||
        gState.entityIndexLevel != world->PersistentLevel) {
        gState.entityActorIndex.Clear();
        gState.entityIndexWorld = nullptr;
        gState.entityIndexLevel = nullptr;
        gState.entityIndexCursor = {};
        gState.entityIndexReady = false;
        gState.entityIndexScanning = false;
        gState.entityIndexLevelShape.clear();
        gState.entityIndexThreadId = 0;
    }
    // The dispatcher can drain a command before this world's first Tick. Keep
    // only a job explicitly queued for the incoming world AND persistent level.
    const bool keepIncomingCleanup = world && gState.entityCleanupPending &&
        gState.entityCleanupWorld == world &&
        gState.entityCleanupLevel == world->PersistentLevel;
    if (!keepIncomingCleanup) {
        gState.entityCleanupWorld = nullptr;
        gState.entityCleanupLevel = nullptr;
        gState.entityCleanupTargets.clear();
        gState.entityCleanupDeactivateTargets.clear();
        gState.entityCleanupLastDestroyAt = 0;
        gState.entityCleanupNeedsDiscovery = false;
        gState.entityCleanupDiscoveryPassesRemaining = 0;
        gState.entityCleanupPending = false;
        gState.entityCleanupDestroyed = 0;
    }
    gState.espPostProcessVolume = nullptr;
    gState.espMaterialInstance = nullptr;
    gState.espMaterial = nullptr;
    gState.espMaterialPath.clear();
    gState.playerNameLabels.clear();
    gState.playerInventoryLabels.clear();
    gState.playerStartLabels.clear();
    gState.freeOcmPawn = nullptr;
    gState.freeOcmBackPawn = nullptr;
    gState.freeOcmController = nullptr;
    gState.freeOcmHostMode = false;
    // Do not mutate the authoritative switch here. Free OCM is world-owned and
    // must be reconstructed from its persisted enabled state after travel.
    gState.thirdPersonCamera = nullptr;
    gState.thirdPersonBackViewTarget = nullptr;
    gState.thirdPersonWorld = nullptr;
    gState.thirdPersonPawn = nullptr;
    gState.thirdPersonAttachedPawn = nullptr;
    gState.thirdPersonController = nullptr;
    gState.lastThirdPersonResolveAt = 0.0;
    gState.recordingTrack = false;
    gState.recordingPlayer = -1;
    gState.recordingPawn = nullptr;
    gState.lastTrackSample = 0.0;
    gState.trackPreviewActor = nullptr;
    gState.trackPreviewActive = false;
    gState.slowMaintenancePhase = 0;
    gState.trackPreviewIndex = 0;
    gState.trackPreviewSpawnRetries = 0;
    gState.trackPreviewNextSpawnRetryAt = 0.0;
    gState.trackSpectator = nullptr;
    gState.trackOriginalPawn = nullptr;
    gState.trackViewerController = nullptr;
    gState.trackViewActive = false;
    gState.trackViewIndex = 0;
    gState.flareOtherPlayerController = nullptr;
    gState.maxPlayersForceActor = nullptr;
    gState.lastMaxPlayersActorEnsureAt = 0.0;
    gState.addPlayerWActor = nullptr;
    gState.lastAddPlayerActorEnsureAt = 0.0;
    gState.aiNavMeshLevel = nullptr;
    gState.viewModeViewport = nullptr;
    gState.viewportViewModeOffset = 0;
    gState.viewportViewModeCommandStep = 0;
    gState.welcomedPlayers.clear();
    gState.welcomeEnableAt =
        gState.toggles["legacy.WBP_PlayerPlay.Button_2"]
            ? MonotonicSeconds() : 0.0;
    gState.welcomeRun = false;
    gState.welcomePlayerCount = 0;
    gState.lastKnownPawns.clear();
    gState.lastSafeLocations.clear();
    gState.originalPlayerScales.clear();
    gState.originalGravityScales.clear();
    gState.originalJumpCounts.clear();
    gState.originalAirControls.clear();
    gState.protectedPlayerNames.clear();
    gState.lockedPlayerNames.clear();
    gState.originalPlayerNames.clear();
    gState.pendingRoomNameWidgets.clear();
    gState.completedRoomNameWidgets.clear();
    gState.roomNameWorld = nullptr;
    gState.roomNameCursor = 0;
    gState.typewriterOriginalName.clear();
    gState.typewriterCursor = 0;
    gState.typewriterShrinking = true;
    gState.rgbCostumeIndex = 0;
    gState.costumeDisplayNames.clear();
    gState.costumeObjects.clear();
    gState.costumeObjectPaths.clear();
    gState.lastCostumeCatalogRefreshAt = 0.0;
    gState.lastChatVisibilityAt = 0.0;
    gState.lastBunkerVoteAt = 0.0;
    gState.flightEnabled = false;
    gState.flightPawn = nullptr;
    gState.flightController = nullptr;
    gState.longJumpEnabled =
        gState.toggles["legacy.WBP_PlayerPlay.Button_6"];
    ResetLongJumpRuntime();
    gState.lastSkinStealerDoorAt = 0.0;
    gState.automaticScaleEnabled =
        gState.toggles["legacy.WBP_PlayerModels.Button_39"];
    gState.lastAutomaticScaleAt = 0.0;
    gState.lastNoCollisionAt = 0.0;
    gState.lastPlayerEspAt = 0.0;
    gState.lastEntityEspAt = 0.0;
    gState.lastGodModeAt = 0.0;
    gState.lastGodModeAttackAt = 0.0;

    if (!gState.spawnedEntities.empty()) {
        gState.spawnedEntities.clear();
        ++gState.entityRevision;
    }
    if (!gState.spawnedObjects.empty()) {
        gState.spawnedObjects.clear();
        ++gState.objectRevision;
    }
    if (!gState.amseRecords.empty() || !gState.amseDeleteActors.empty() ||
        !gState.amseMoveRecords.empty()) {
        gState.amseRecords.clear();
        gState.amseDeleteActors.clear();
        gState.amseMoveRecords.clear();
        ++gState.amseRevision;
    }

    gState.lastWorldSweepAt = 0.0;
    gState.lastNoFallDamageAt = 0.0;
    gState.lastAntiVoidAt = 0.0;
    gState.antiVoidAutoDetectPending = true;
    gState.antiVoidScanCursor = {};
    gState.antiVoidScanMinimum = 2147483648.0f;
    // Wait for streamed actors/components to finish their first construction
    // wave, then execute exactly one automatic lowest-Z scan for this level.
    gState.antiVoidAutoDetectAfter = MonotonicSeconds() + 0.75;
    gState.cachedGameSession = nullptr;
    gState.gameSessionResolveComplete = false;
    gState.cachedMapElevator = nullptr;
    gState.mapElevatorResolveComplete = false;
    gState.lastAntiRoomCrashAt = 0.0;
    gState.currentItemCount = 0;
    ResetDroppedItemScan(world);
    gState.pendingAntiRoomCrashDestroy.clear();
    gState.hotelUnlockState = false;
    gState.lastFireworkScanAt = 0.0;
    gState.lastInventoryLabelAt = 0.0;
    gState.lastPlayerNameLabelAt = 0.0;
    gState.lastDisplayTransformAt = 0.0;
    gState.lastPlayerStartLabelAt = 0.0;
    gState.lastPlayerMaintenanceAt = 0.0;
    gState.lastRoomNameScanAt = 0.0;
    gState.chineseRoomNameVersionGateChecked = false;
    gState.lastEspReconcileAt = 0.0;
    gState.espReconcilePending = gState.entityEsp ||
        gState.toggles["legacy.WBP_PlayerModels.Button_26"];
    gState.lastMaxPlayersActorEnsureAt = 0.0;
    gState.espScanActive = false;
    gState.espScanCursor = {};
    gState.deathSlideActor = nullptr;
    gState.lastDeathSlideAt = 0.0;
    gState.lastDeathSlideResolveAt = 0.0;
    gState.deathSlideResolveComplete = false;
    gState.lastPersistentTargetApplyAt = 0.0;
    gState.readCacheRefreshPhase = 0;
    gState.lastReadCacheRefreshAt = 0.0;
    ClearReadCache();
    gReadCacheDemandMask.store(0, std::memory_order_release);
    gState.lastTick = 0.0;
    gState.lastCameraTick = 0.0;
    gState.antiLagSelfAppliedWorld = nullptr;

    // All global feature switches remain owned by the DLL persistence file.
    // Only world pointers/timers are invalidated here; the next Tick rebuilds
    // features whose Actor/component resources were destroyed by travel.
    ApplyPersistentToggleMirrors();
    ResetPersistentFeatureTimersForLifecycle();
    ArmPersistentWorldReapply(0.05);
}

void ReapplyPersistentWorldFeatures(SDK::UWorld* world) {
    if (!world || !gState.persistentWorldReapplyPending) return;
    const double nowSeconds = MonotonicSeconds();
    if (gState.persistentWorldReapplyNextAt > 0.0 &&
        nowSeconds < gState.persistentWorldReapplyNextAt) {
        return;
    }

    const bool firstPass = gState.persistentWorldReapplyPass == 0;
    ++gState.persistentWorldReapplyPass;
    bool hardRetry = false;
    if (firstPass) {
        // Active SECOMMAND hooks belong to the script lifetime, not a single
        // UWorld/GObjects incarnation. Refresh only on the existing world-rebind
        // cold path; never from ProcessEvent or every-frame maintenance.
        DebugFunctionRegistry::Instance().RefreshScriptHooks();
    }
    ApplyPersistentToggleMirrors();
    if (gState.toggles[kAntiLagSelfCommand] &&
        gState.antiLagSelfAppliedWorld != world) {
        std::string antiLagError;
        if (!ApplyAntiLagSelfToWorld(world, &antiLagError)) {
            hardRetry = true;
        }
    }

    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
    if (!controller || !pawn) hardRetry = true;

    // The old Credits widget restored showlobby from SEMODKEY and immediately
    // called 设置中途加入 again. Do the same from the DLL-owned persistence
    // table after injection, travel, ResetLevel and controller/pawn rebinding.
    // Presence matters: a persisted explicit false must also be replayed.
    const auto midJoinSetting = gState.toggles.find(kAllowMidgameJoinCommand);
    if (midJoinSetting != gState.toggles.end()) {
        const bool desired = midJoinSetting->second;
        if (!gState.midJoinApplyValid ||
            gState.midJoinAppliedWorld != world ||
            gState.midJoinAppliedValue != desired) {
            std::string implementation;
            if (!ApplyAllowMidgameJoin(world, desired, &implementation)) {
                hardRetry = true;
            }
        }
    }

    const bool flightRequested =
        gState.toggles["legacy.WBP_PlayerPlay.Button_3"];
    if (flightRequested) {
        if (!gState.flightEnabled || !native::IsLiveActor(gState.flightPawn, world)) {
            gState.flightEnabled = false;
            gState.flightPawn = nullptr;
            gState.flightController = nullptr;
            if (!EnableNativeFlight(world)) hardRetry = true;
        }
    } else {
        gState.flightEnabled = false;
    }

    gState.longJumpEnabled =
        gState.toggles["legacy.WBP_PlayerPlay.Button_6"];
    gState.automaticScaleEnabled =
        gState.toggles["legacy.WBP_PlayerModels.Button_39"];

    const bool freeOcmRequested =
        gState.toggles["legacy.WBP_PlayerModels.Button_8"];
    if (freeOcmRequested &&
        !native::IsLiveActor(gState.freeOcmPawn, world) &&
        !native::IsLiveActor(gState.freeOcmBackPawn, world)) {
        if (!EnableFreeOcm(world)) hardRetry = true;
    }

    const bool thirdPersonRequested =
        gState.toggles["legacy.WBP_PlayerPlay.Button_30"];
    if (thirdPersonRequested) {
        MaintainThirdPersonCamera(world);
        if (!native::IsLiveActor(gState.thirdPersonCamera, world)) hardRetry = true;
    }

    const bool espRequested =
        gState.entityEsp ||
        gState.toggles["legacy.WBP_PlayerModels.Button_26"];
    if (espRequested) {
        if (!EnsureEspPostProcess(world)) hardRetry = true;
        gState.lastPlayerEspAt = 0.0;
        gState.lastEntityEspAt = 0.0;

        // A persisted ESP switch is a desired effect, not merely a stored
        // Boolean.  Rebuild CustomDepth immediately once the new local player
        // exists; the normal 0.25-second reconciler continues to catch actors
        // that stream/spawn later.  Previously restart/travel restored the
        // button state but could leave the new world with no outlines until a
        // later maintenance slice happened to run.
        if (controller && pawn && gState.espReconcilePending) {
            ReconcileSeparatedEspDepth(world);
            UpdateEspPostProcess(world);
        } else if (!controller || !pawn) {
            hardRetry = true;
        }
    }

    // Recreate the three world-owned display systems immediately. Their normal
    // maintainers keep following/refreshing afterwards, but a restored toggle
    // must not wait for an unrelated slow-lane phase before becoming visible.
    if (controller && pawn) {
        if (gState.toggles["legacy.WBP_PlayerModels.Button_37"] &&
            gState.playerNameLabels.empty()) {
            MaintainPlayerNameLabels(world);
        }
        if (gState.toggles["legacy.WBP_PlayerModels.Button_111"] &&
            gState.playerInventoryLabels.empty()) {
            MaintainPlayerInventoryLabels(world);
        }
        if (gState.toggles["legacy.WBP_PlayerStart.Button_63"] &&
            gState.playerStartLabels.empty()) {
            MaintainPlayerStartLabels(world);
        }
    }

    // Restore direct player/controller writes that otherwise depend on their
    // next timer interval.  Reasserting them here makes restart, travel and
    // ResetLevel semantics deterministic.
    if (controller && pawn) {
        if (gState.toggles["legacy.WBP_PlayerAtt.Button_46"]) {
            ApplyClientAuthoritativeMovement(world, true);
            gState.lastAuthoritativeMovementAt = nowSeconds;
        }
        if (gState.noFallDamage) {
            for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                if (demo) demo->HasFallDamage = false;
            }
            gState.lastNoFallDamageAt = nowSeconds;
        }
    }

    // The signal-flare pull feature is implemented by an authored controller
    // Actor owned by the current UWorld. Recreate it immediately after travel
    // instead of waiting for the generic world-effects maintenance lane.
    if (gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_10"] &&
        !SpawnFlareOtherPlayerController(world)) {
        hardRetry = true;
    }

    // Chat visibility used to be session-only because applying it during
    // lobby construction was unsafe.  It is now persisted, but restoration is
    // delayed until the new world has had time to build its ChatComponent(s).
    // During the bounded settling window, retry until at least one component
    // receives the desired state; the regular UI never sends a default value
    // back to the DLL during this process.
    const auto chatSetting =
        gState.toggles.find("legacy.WBP_SEMOD_OtherMenu.Button_96");
    if (chatSetting != gState.toggles.end() &&
        nowSeconds - gState.persistentWorldReapplyStartedAt >= 1.00 &&
        (gState.lastChatVisibilityAt <= 0.0 ||
         nowSeconds - gState.lastChatVisibilityAt >= 0.25)) {
        gState.chatVisible = chatSetting->second;
        const int changed = SetChatVisibility(world, gState.chatVisible);
        gState.lastChatVisibilityAt = nowSeconds;
        if (changed <= 0) hardRetry = true;
    }

    // One-shot world/controller writes are replayed on the first pass and are
    // retried only when their required new-world object is not ready.
    const std::string currentLevel =
        SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
    if (gState.toggles["legacy.WBP_MAPFUNC.Button_9"] &&
        currentLevel == "Bunker" && ApplySkipBunkerVote(world) <= 0) {
        hardRetry = true;
    }
    if (firstPass || hardRetry) {
        if (gState.toggles["legacy.WBP_ModOPTSettings.Button_103"] &&
            !ApplyPerformanceOptimization(world)) {
            hardRetry = true;
        }
        if (gState.toggles["legacy.WBP_ModOPTSettings.Button_1"] &&
            !ApplyMaximumGraphics(world)) {
            hardRetry = true;
        }
        if (gState.toggles["legacy.WBP_ModOPTSettings.CheckBox"]) {
            ExecuteMultiplayerRoomCreateHelper(world);
        }
    }

    // Recreate/refresh the exact authored world-owned helpers and one-shot
    // player writes. The normal slow maintainers continue after this bounded
    // startup window; these calls guarantee the first post-travel state is not
    // skipped when a map exposes no local Blueprint Tick.
    if (firstPass) {
        EnsureAddPlayerWActor(world);
        ResetPersistentFeatureTimersForLifecycle();
    }
    ApplyPersistentSelectedPlayerFeatures(world, nowSeconds);

    // Keep a short settling window so delayed Controller/Pawn/components and
    // reset-level respawns receive the same enabled state. Work is spaced out;
    // it is never a tight loop inside one render frame.
    const bool settling =
        gState.persistentWorldReapplyStartedAt <= 0.0 ||
        nowSeconds - gState.persistentWorldReapplyStartedAt < 2.0;
    const bool retry = hardRetry || settling;
    if (retry && gState.persistentWorldReapplyPass < 24) {
        gState.persistentWorldReapplyNextAt =
            nowSeconds + (gState.persistentWorldReapplyPass < 5 ? 0.10 : 0.25);
        gState.persistentWorldReapplyPending = true;
    } else {
        gState.persistentWorldReapplyPending = false;
        gState.persistentWorldReapplyNextAt = 0.0;
    }
}

void LoadAMSEAutoEntriesForWorld(SDK::UWorld* world) {
    LoadAMSEAutoLoadConfig();
    if (!world || !gState.amseAutoLoad) return;
    const std::string worldName = world->GetName();
    int loadedEntries = 0;
    for (const AutoLoadRecord& entry : gState.autoLoads) {
        if (!entry.mapName.empty() &&
            worldName.find(entry.mapName) == std::string::npos) {
            continue;
        }
        const std::string safeName = SanitizeRuntimeFileName(
            entry.saveName, "AMSE_Default");
        const auto path = RuntimeDataPath("AMSE") / (safeName + ".amse");
        if (LoadNativeAMSEFile(path, world, true)) {
            ++loadedEntries;
        }
    }
    if (loadedEntries > 0) ++gState.amseRevision;
}

} // namespace


GameTaskResult ExecutePlayerCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    native::PlayerHandle target = SelectedPlayer(request);

    if (command == "legacy.WBP_PlayerOPT.Button_118") {
        const bool enabled = ToggleValue(command, request);
        // Exact graph uses GetAllActorsOfClass(BPCharacter_Demo_C), so include
        // unpossessed characters and dummy actors as well as player handles.
        for (SDK::AActor* actor : WorldActors(world)) {
            if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
            auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(actor);
            if (demo->CharacterMovement) {
                demo->CharacterMovement->SetMovementMode(
                    enabled ? SDK::EMovementMode::MOVE_None
                            : SDK::EMovementMode::MOVE_Walking,
                    0);
            }
        }
        return Ok(std::string("\"all_movement_disabled\":") +
            (enabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_PlayerOPT.Button_28") {
        // The widget stores one shared bool and acts on its cached
        // `As BPCharacter Demo`; it is not a per-runtime-player toggle.
        SDK::ABPCharacter_Demo_C* demo = V3SelectedDemoPawn(world, request);
        if (!demo || !demo->CharacterMovement) {
            return Fail("selected_character_movement_not_found");
        }
        const bool disabled = ToggleValue(command, request);
        if (disabled) RememberPersistentSelectedTarget(command, world, request, demo);
        else ForgetPersistentSelectedTarget(command);
        demo->CharacterMovement->SetMovementMode(
            disabled ? SDK::EMovementMode::MOVE_None
                     : SDK::EMovementMode::MOVE_Walking,
            0);
        return Ok(std::string("\"movement_disabled\":") +
                  (disabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_PlayerOPT.Button_10") {
        // Exact WBP_PlayerOPT.Button_10 graph uses
        // GameplayStatics.GetPlayerController(ComBoxString57Current), not the
        // DLL's reordered GameState player list.
        SDK::APlayerController* controller =
            V3SelectedGameplayController(world, request);
        if (!controller) return Fail("selected_player_controller_not_found");
        if (!controller->CheatManager) return Fail("cheat_manager_not_ready");
        controller->CheatManager->PlayersOnly();
        return Ok();
    }
    if (command == "legacy.WBP_PlayerOPT.Button_42") {
        SDK::ABPCharacter_Demo_C* demo = V3SelectedDemoPawn(world, request);
        if (!demo) return Fail("selected_v3_player_pawn_not_found");
        const bool hidden = ToggleValue(command, request);
        if (hidden) RememberPersistentSelectedTarget(command, world, request, demo);
        else ForgetPersistentSelectedTarget(command);
        demo->SetActorHiddenInGame(hidden);
        return Ok(std::string("\"hidden\":") +
                  (hidden ? "true" : "false"));
    }
    if (command == "legacy.WBP_PlayerOPT.Button_7") {
        // Exact graph: KismetSystemLibrary.IsServer, then
        // GameplayStatics.GetPlayerPawn(ComBoxString57Current).
        if (!SDK::UKismetSystemLibrary::IsServer(world)) {
            return Fail("server_authority_required");
        }
        SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(
            world, V3SelectedPlayerIndex(request));
        if (!pawn) return Fail("selected_player_pawn_not_found");
        pawn->K2_DestroyActor();
        return Ok();
    }
    if (command == "legacy.WBP_PlayerOPT.Button_19") {
        // Exact graph: GetAllActorsOfClass(BPCharacter_Demo_C), destroy every
        // array item except the widget's cached `As BPCharacter Demo`.
        SDK::ABPCharacter_Demo_C* selected = V3SelectedDemoPawn(world, request);
        if (!selected) return Fail("selected_v3_player_pawn_not_found");
        int removed = 0;
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (!demo || demo == selected) continue;
            demo->K2_DestroyActor();
            ++removed;
        }
        return Ok("\"removed\":" + std::to_string(removed));
    }
    if (command == "legacy.WBP_PlayerOPT.Button_13") {
        // Exact authored branch starts with GetAllActorsOfClass
        // BPCharacter_Demo_C and destroys entries whose player name is empty.
        // Use GameplayStatics directly instead of the cached WorldActors list,
        // which may omit newly spawned/unpossessed demo pawns.
        SDK::TArray<SDK::AActor*> demos;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world, SDK::ABPCharacter_Demo_C::StaticClass(), &demos);
        int removed = 0;
        for (int i = 0; i < demos.Num(); ++i) {
            if (!demos.IsValidIndex(i) || !demos[i] ||
                !demos[i]->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
            auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(demos[i]);
            const std::string playerName = demo->PlayerState
                ? demo->PlayerState->GetPlayerName().ToString()
                : std::string{};
            if (playerName.empty()) {
                demo->SetReplicates(false);
                demo->K2_DestroyActor();
                ++removed;
            }
        }
        // The game also uses BP_Dummy_Pawn_* task actors which are literally
        // named dummy pawns but do not inherit BPCharacter_Demo_C.
        SDK::TArray<SDK::AActor*> allActors;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world, SDK::AActor::StaticClass(), &allActors);
        for (int i = 0; i < allActors.Num(); ++i) {
            if (!allActors.IsValidIndex(i) || !allActors[i] || !allActors[i]->Class) continue;
            const std::string className = allActors[i]->Class->GetName();
            if (!StartsWith(className, "BP_Dummy_Pawn")) continue;
            allActors[i]->SetReplicates(false);
            allActors[i]->K2_DestroyActor();
            ++removed;
        }
        return Ok("\"removed\":" + std::to_string(removed));
    }
    if (command == "legacy.WBP_PlayerModels.Button_36" ||
        command == "legacy.WBP_PlayerOPT.Button_36") {
        const char* const canonical = "legacy.WBP_PlayerModels.Button_36";
        bool enabled = gState.toggles[canonical];
        if (TryExtractJsonBool(request, "enabled", &enabled)) {
            gState.toggles[canonical] = enabled;
        } else {
            gState.toggles[canonical] = !enabled;
        }
        gState.toggles.erase("legacy.WBP_PlayerOPT.Button_36");
        gState.autoRespawn = gState.toggles[canonical];
        return Ok(std::string("\"auto_respawn\":") +
            (gState.autoRespawn ? "true" : "false"));
    }

    if (StartsWith(command, "legacy.WBP_PlayerAtt.")) {
        // The eleven attribute SpinBoxes have authored OnValueChanged graphs.
        // They apply immediately to the currently selected V3 player; the
        // nearby buttons below are distinct GetAllActorsOfClass "apply all"
        // actions and must not be used as a substitute for these events.
        const std::array<std::pair<const char*, const char*>, 10>
            selectedAttributeSpinBoxes = {{
                {"SpinBox_81", "WalkSpeed"},
                {"SpinBox_1", "SprintSpeed"},
                {"SpinBox_2", "MaxWalkSpeedCrouched"},
                {"SpinBox_3", "MaxSwimSpeed"},
                {"SpinBox_4", "JumpZVelocity"},
                {"SpinBox_5", "JumpMaxCount"},
                {"SpinBox_6", "MaxAcceleration"},
                {"SpinBox_7", "GroundFriction"},
                {"SpinBox_8", "Sanity"},
                {"SpinBox_9", "MaxStamina"},
            }};
        for (std::size_t attribute = 0;
             attribute < selectedAttributeSpinBoxes.size(); ++attribute) {
            const char* spinBox = selectedAttributeSpinBoxes[attribute].first;
            const std::string expectedCommand =
                std::string("legacy.WBP_PlayerAtt.") + spinBox +
                ".OnValueChanged";
            if (command != expectedCommand) {
                continue;
            }
            const float value = ReadFloat(
                request, "value", ReadFloat(request, spinBox, 0.0f));

            if (attribute == 8) {
                // SpinBox_8 does not use the cached demo. It resolves the
                // selected GameplayStatics controller and MP_PS_C. On clients
                // the helper `别人房间修改理智` intentionally performs two
                // AddSanity calls: normalize to 20, then add target-20.
                SDK::APlayerController* controller =
                    V3SelectedGameplayController(world, request);
                if (!controller || !controller->PlayerState ||
                    !controller->PlayerState->IsA(SDK::AMP_PS_C::StaticClass())) {
                    return Fail("selected_mp_player_state_not_found");
                }
                auto* playerState =
                    static_cast<SDK::AMP_PS_C*>(controller->PlayerState);
                if (SDK::UKismetSystemLibrary::IsServer(world)) {
                    playerState->Sanity = value;
                } else {
                    playerState->AddSanity((playerState->Sanity - 20.0f) * -1.0f);
                    playerState->AddSanity(value - 20.0f);
                }
                return Ok("\"value\":" + std::to_string(value) +
                          ",\"attribute\":\"Sanity\"");
            }

            SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            if (!selectedPawn ||
                !selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                return Fail("selected_v3_player_pawn_not_found");
            }
            auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn);
            SDK::UCharacterMovementComponent* movement = demo->CharacterMovement;
            switch (attribute) {
            case 0:
                // Authored order: assign -> FlushNetDormancy -> RepIndex 24 -> OnRep.
                demo->WalkSpeed = value;
                demo->FlushNetDormancy();
                SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                    demo, 24, SDK::UKismetStringLibrary::Conv_StringToName(
                        FStringFromUtf8("WalkSpeed")));
                demo->OnRep_WalkSpeed();
                break;
            case 1:
                demo->SprintSpeed = value;
                demo->FlushNetDormancy();
                SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                    demo, 25, SDK::UKismetStringLibrary::Conv_StringToName(
                        FStringFromUtf8("SprintSpeed")));
                demo->OnRep_SprintSpeed();
                break;
            case 2:
                if (!movement) return Fail("character_movement_not_found");
                movement->MaxWalkSpeedCrouched = value;
                break;
            case 3:
                if (!movement) return Fail("character_movement_not_found");
                movement->MaxSwimSpeed = value;
                break;
            case 4:
                if (!movement) return Fail("character_movement_not_found");
                movement->JumpZVelocity = value;
                break;
            case 5:
                demo->JumpMaxCount = static_cast<int>(std::trunc(value));
                demo->FlushNetDormancy();
                SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                    demo, 21, SDK::UKismetStringLibrary::Conv_StringToName(
                        FStringFromUtf8("JumpMaxCount")));
                break;
            case 6:
                if (!movement) return Fail("character_movement_not_found");
                movement->MaxAcceleration = value;
                break;
            case 7:
                if (!movement) return Fail("character_movement_not_found");
                movement->GroundFriction = value;
                break;
            case 9:
                demo->MaxStamina = value;
                break;
            default:
                return Fail("unsupported_player_attribute_event");
            }
            return Ok("\"value\":" + std::to_string(value) +
                      ",\"attribute\":\"" +
                      selectedAttributeSpinBoxes[attribute].second + "\"");
        }

        if (command == "legacy.WBP_PlayerAtt.SpinBox_89.OnValueChanged") {
            const int level = static_cast<int>(std::trunc(ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_89", 0.0f))));
            SDK::APlayerController* controller =
                V3SelectedGameplayController(world, request);
            if (!controller || !controller->PlayerState ||
                !controller->PlayerState->IsA(SDK::AMP_PS_C::StaticClass())) {
                return Fail("selected_mp_player_state_not_found");
            }
            auto* playerState = static_cast<SDK::AMP_PS_C*>(controller->PlayerState);
            playerState->Level = level;
            playerState->FlushNetDormancy();
            SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                playerState, 21, SDK::UKismetStringLibrary::Conv_StringToName(
                    FStringFromUtf8("Level")));
            playerState->OnRep_Level();
            playerState->UpdateLevel(level);
            return Ok("\"level\":" + std::to_string(level));
        }

        if (command == "legacy.WBP_PlayerAtt.Button_20") {
            // Exact graph reads the selected BPCharacter_Demo_C.PlayerState
            // through the root BPFL_PlayerName helper.
            SDK::ABPCharacter_Demo_C* demo = V3SelectedDemoPawn(world, request);
            if (!demo) return Fail("selected_v3_player_pawn_not_found");
            const std::string playerName = V3PlayerStateGetPlayerName(demo);
            std::ostringstream data;
            data << "\"player_name\":\"" << JsonEscape(playerName)
                 << "\",\"EditableTextBox_91\":\""
                 << JsonEscape(playerName) << "\"";
            return Ok(data.str());
        }
        if (command == "legacy.WBP_PlayerAtt.Button_18") {
            const std::string name = ReadString(request, "EditableTextBox_91");
            if (name.empty()) return Fail("player_name_empty");
            SDK::APlayerController* controller =
                V3SelectedGameplayController(world, request);
            if (!controller) return Fail("selected_player_controller_not_found");
            native::PlayerHandle selected{
                V3SelectedPlayerIndex(request),
                controller->PlayerState,
                controller->K2_GetPawn(),
                controller,
                controller == SDK::UGameplayStatics::GetPlayerController(world, 0)};
            SetPlayerNameNative(world, selected, name);
            return Ok("\"name\":\"" + JsonEscape(name) + "\"");
        }
        if (command == "legacy.WBP_PlayerAtt.Button_122") {
            const std::string name = ReadString(request, "EditableTextBox_91");
            // Exact graph: GetAllActorsOfClass(PlayerController), save the
            // controller and its current PlayerState.GetPlayerName in parallel
            // arrays, then run `setname <text>` on every controller.  The
            // Blueprint does not deduplicate, reorder, or reject empty text.
            gState.playerNameBackups.clear();
            for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
                const std::string oldName = controller && controller->PlayerState
                    ? controller->PlayerState->GetPlayerName().ToString()
                    : std::string{};
                gState.playerNameBackups.push_back({controller, oldName});
                ExecuteSetNameConsole(world, controller, name);
            }
            return Ok("\"name\":\"" + JsonEscape(name) +
                      "\",\"backup_count\":" +
                      std::to_string(gState.playerNameBackups.size()));
        }
        if (command == "legacy.WBP_PlayerAtt.Button_123") {
            int restored = 0;
            for (const PlayerNameBackup& backup : gState.playerNameBackups) {
                if (!backup.controller ||
                    !native::IsLiveActor(backup.controller, world)) {
                    continue;
                }
                // Empty original names are still authored values and must be
                // restored as `setname ` rather than skipped.
                ExecuteSetNameConsole(world, backup.controller, backup.name);
                ++restored;
            }
            gState.playerNameBackups.clear();
            return Ok("\"restored\":" + std::to_string(restored));
        }
        const std::array<std::pair<const char*, const char*>, 10> attributeButtons = {{
            {"Button_78", "SpinBox_81"}, {"Button_2", "SpinBox_1"},
            {"Button_3", "SpinBox_2"}, {"Button_4", "SpinBox_3"},
            {"Button_5", "SpinBox_4"}, {"Button_6", "SpinBox_5"},
            {"Button_11", "SpinBox_6"}, {"Button_12", "SpinBox_7"},
            {"Button_14", "SpinBox_8"}, {"Button_15", "SpinBox_9"}}};
        for (std::size_t i = 0; i < attributeButtons.size(); ++i) {
            if (command != std::string("legacy.WBP_PlayerAtt.") +
                               attributeButtons[i].first) {
                continue;
            }
            const float value = ReadFloat(request, attributeButtons[i].second, 0.0f);
            int changed = 0;
            if (i == 8) {
                // Button_14 is the one exception: its graph enumerates every
                // PlayerController, casts PlayerState to MP_PS_C, and writes
                // Sanity. It does not iterate BPCharacter_Demo_C.
                for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
                    if (!controller || !controller->PlayerState ||
                        !controller->PlayerState->IsA(SDK::AMP_PS_C::StaticClass())) {
                        continue;
                    }
                    static_cast<SDK::AMP_PS_C*>(controller->PlayerState)->Sanity = value;
                    ++changed;
                }
            } else {
                // The remaining nine buttons each execute a fresh
                // GetAllActorsOfClass(BPCharacter_Demo_C) and operate on every
                // world character, including unpossessed actors and dummies.
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    native::PlayerHandle actorHandle{
                        -1, demo ? demo->PlayerState : nullptr, demo, nullptr, false};
                    SetCharacterAttribute(actorHandle, static_cast<int>(i), value);
                    ++changed;
                }
            }
            return Ok("\"value\":" + std::to_string(value) +
                      ",\"changed\":" + std::to_string(changed));
        }
        if (command == "legacy.WBP_PlayerAtt.Button_46") {
            const bool enabled = ToggleValue(command, request);
            ApplyClientAuthoritativeMovement(world, enabled);
            gState.lastAuthoritativeMovementAt = enabled ? 0.0 : gState.lastTick;
            return Ok(std::string("\"client_authoritative_movement\":") +
                      (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerAtt.Button_BlockServerMovement") {
            const bool enabled = ToggleValue(command, request);
            FunctionHook::SetServerMovementBlockEnabled(enabled);
            return Ok(std::string("\"block_server_movement_packets\":") +
                      (enabled ? "true" : "false") +
                      ",\"blocked_count\":" +
                      std::to_string(FunctionHook::ServerMovementBlockedCount()) +
                      ",\"reassert_count\":" +
                      std::to_string(FunctionHook::ServerMovementReassertCount()) +
                      ",\"reassert_failure_count\":" +
                      std::to_string(FunctionHook::ServerMovementReassertFailureCount()));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerLocalition.")) {
        SDK::ABPCharacter_Demo_C* selectedDemo = nullptr;
        if (SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            selectedPawn && selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            selectedDemo = static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn);
        }

        if (command == "legacy.WBP_PlayerLocalition.Button_1") {
            // 保存当前位置: server reads GetPlayerPawn(CURRENT), client reads
            // the selected cached `As BPCharacter Demo`; V3SelectedDemoPawn
            // reproduces that authored split.
            if (!selectedDemo) return Fail("selected_demo_character_not_found");
            const SDK::FVector location = selectedDemo->K2_GetActorLocation();
            std::ostringstream data;
            data << "\"SpinBox_85\":" << location.X
                 << ",\"SpinBox_169\":" << location.Y
                 << ",\"SpinBox_225\":" << location.Z
                 << ",\"location\":" << JsonVector(location);
            return Ok(data.str());
        }

        const SDK::FVector position = ReadVector(
            request, "SpinBox_85", "SpinBox_169", "SpinBox_225",
            selectedDemo ? selectedDemo->K2_GetActorLocation() : SDK::FVector{});

        if (command == "legacy.WBP_PlayerLocalition.Button_103") {
            if (!selectedDemo) return Fail("selected_demo_character_not_found");
            if (SDK::UKismetSystemLibrary::IsServer(world)) {
                // Server graph: RootComponent.K2_SetWorldLocation with
                // Sweep=false and Teleport=true; rotation is untouched.
                SDK::USceneComponent* root = selectedDemo->K2_GetRootComponent();
                if (!root) return Fail("player_root_component_not_found");
                SDK::FHitResult hit{};
                root->K2_SetWorldLocation(position, false, &hit, true);
                return Ok("\"location\":" + JsonVector(position) +
                          ",\"authority_branch\":true");
            }

            // Client graph obtains rotation through
            // GetPlayerController(CURRENT)->K2_GetPawn(), rather than from a
            // reordered DLL player handle.
            SDK::APlayerController* selectedController =
                V3SelectedGameplayController(world, request);
            SDK::APawn* controllerPawn =
                selectedController ? selectedController->K2_GetPawn() : nullptr;
            if (!controllerPawn) return Fail("selected_controller_pawn_not_found");
            const SDK::FRotator rotation = controllerPawn->K2_GetActorRotation();
            if (!ExecuteNoHostTeleport(selectedDemo, position, rotation)) {
                return Fail("target_is_not_game_character");
            }
            return Ok("\"location\":" + JsonVector(position) +
                      ",\"authority_branch\":false,\"pushable_actor\":null");
        }

        const int destinationIndex = ReadInt(
            request, "location_character_index",
            ReadInt(request, "ComboBoxString_3", 0));
        SDK::ABPCharacter_Demo_C* destination =
            V3LocationCharacterAt(world, destinationIndex);

        if (command == "legacy.WBP_PlayerLocalition.Button_50") {
            if (!selectedDemo) return Fail("selected_demo_character_not_found");
            if (!destination) return Fail("destination_demo_character_not_found");
            const SDK::FVector location = destination->K2_GetActorLocation();
            const SDK::FRotator rotation = destination->K2_GetActorRotation();
            const bool isServer = SDK::UKismetSystemLibrary::IsServer(world);
            if (isServer) {
                if (!selectedDemo->K2_TeleportTo(location, rotation)) {
                    return Fail("player_teleport_failed");
                }
            } else if (!ExecuteNoHostTeleport(selectedDemo, location, rotation)) {
                return Fail("target_is_not_game_character");
            }
            return Ok("\"destination_character_index\":" +
                      std::to_string(destinationIndex) +
                      ",\"location\":" + JsonVector(location) +
                      std::string(",\"authority_branch\":") +
                      (isServer ? "true" : "false") +
                      (isServer ? "" : ",\"pushable_actor\":null"));
        }

        if (command == "legacy.WBP_PlayerLocalition.Button_51") {
            // The Blueprint loops the ComboBox-owned `characetrs` cache and
            // calls K2_TeleportTo on every element, with no host/client split.
            if (!destination) return Fail("destination_demo_character_not_found");
            const SDK::FVector location = destination->K2_GetActorLocation();
            const SDK::FRotator rotation = destination->K2_GetActorRotation();
            int moved = 0;
            for (SDK::ABPCharacter_Demo_C* demo : gState.locationCharacters) {
                if (!native::IsLiveActor(demo, world)) continue;
                (void)demo->K2_TeleportTo(location, rotation);
                ++moved;
            }
            return Ok("\"moved\":" + std::to_string(moved) +
                      ",\"destination_character_index\":" +
                      std::to_string(destinationIndex));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerModels.")) {
        if (command == "legacy.WBP_PlayerModels.SpinBox_2.OnValueChanged") {
            gState.antiVoidZ = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_2", gState.antiVoidZ));
            gState.antiVoidAutoDetectPending = false;
            gState.antiVoidAutoDetectAfter = 0.0;
            return Ok("\"anti_void_z\":" + std::to_string(gState.antiVoidZ));
        }
        if (command == "legacy.WBP_PlayerModels.SpinBox.OnValueChanged") {
            gState.automaticScale = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox", gState.automaticScale));
            if (gState.automaticScaleEnabled) gState.lastAutomaticScaleAt = 0.0;
            return Ok("\"automatic_scale\":" +
                      std::to_string(gState.automaticScale));
        }
        if (command == "legacy.WBP_PlayerModels.SpinBox_1.OnValueChanged") {
            gState.loopHintInterval = std::max(0.05f, ReadFloat(
                request, "value", ReadFloat(
                    request, "SpinBox_1", gState.loopHintInterval)));
            if (gState.loopHint) gState.lastHintAt = 0.0;
            return Ok("\"loop_hint_interval\":" +
                      std::to_string(gState.loopHintInterval));
        }
        if (command == "legacy.WBP_PlayerModels.SpinBox_21.OnValueChanged") {
            gState.loopHintDuration = std::max(0.0f, ReadFloat(
                request, "value", ReadFloat(
                    request, "SpinBox_21", gState.loopHintDuration)));
            return Ok("\"loop_hint_duration\":" +
                      std::to_string(gState.loopHintDuration));
        }
        if (command == "legacy.WBP_PlayerModels.SpinBox_10.OnValueChanged") {
            gState.soundVolume = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_10", gState.soundVolume));
            return Ok("\"sound_volume\":" + std::to_string(gState.soundVolume));
        }
        if (command == "legacy.WBP_PlayerModels.SpinBox_11.OnValueChanged") {
            gState.soundPitch = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_11", gState.soundPitch));
            return Ok("\"sound_pitch\":" + std::to_string(gState.soundPitch));
        }
        if (command ==
            "legacy.WBP_PlayerModels.EditableTextBox_5.OnTextChanged") {
            gState.loopHintText = ReadString(
                request, "text", ReadString(request, "EditableTextBox_5"));
            return Ok("\"loop_hint_text\":\"" +
                      JsonEscape(gState.loopHintText) + "\"");
        }
        if (command ==
            "legacy.WBP_PlayerModels.EditableTextBox.OnTextChanged") {
            gState.playerTravelTarget = ReadString(
                request, "text", ReadString(request, "EditableTextBox"));
            return Ok("\"player_travel_target\":\"" +
                      JsonEscape(gState.playerTravelTarget) + "\"");
        }
        if (command ==
            "legacy.WBP_PlayerModels.EditableTextBox_1.OnTextChanged") {
            // Search/filter text beside ComboBoxString_1. The Python Fluent
            // combo owns visual filtering; retain the authored value in DLL
            // state so every bound OnTextChanged event has a real endpoint.
            gState.playerAudioFilter = ReadString(
                request, "text", ReadString(request, "EditableTextBox_1"));
            return Ok("\"player_audio_filter\":\"" +
                      JsonEscape(gState.playerAudioFilter) + "\"");
        }
        if (command ==
            "legacy.WBP_PlayerModels.ComboBoxString_66.OnSelectionChanged") {
            const int colorIndex = std::clamp(ReadInt(
                request, "color_index", ReadInt(request, "value", 0)), 0, 254);
            gState.playerEspStencil = colorIndex + 1;
            if (gState.toggles["legacy.WBP_PlayerModels.Button_26"]) {
                (void)EnsureEspPostProcess(world);
                gState.espReconcilePending = true;
                ReconcileSeparatedEspDepth(world);
                UpdateEspPostProcess(world);
            }
            return Ok("\"player_esp_color_index\":" +
                      std::to_string(colorIndex));
        }
        if (command == "legacy.WBP_PlayerModels.Button_157" ||
            command == "legacy.WBP_PlayerModels.Button") {
            // Exact SubTitle_A / SubTitle_All Blueprint implementation.
            const std::string text = ReadString(request, "EditableTextBox_5");
            const float duration = std::max(0.0f, ReadFloat(request, "SpinBox_21", 3.0f));
            if (command == "legacy.WBP_PlayerModels.Button") {
                BroadcastSubtitle(world, text, duration);
            } else {
                SendSubtitleToController(
                    V3SelectedGameplayController(world, request), text, duration);
            }
            return Ok("\"subtitle_duration\":" + std::to_string(duration));
        }
        if (command == "legacy.WBP_PlayerModels.Button_2") {
            // 开启循环字幕 saves current message, duration and timer interval.
            gState.loopHint = ToggleValue(command, request);
            gState.loopHintText = ReadString(request, "EditableTextBox_5");
            gState.loopHintDuration = std::max(0.0f, ReadFloat(request, "SpinBox_21", 3.0f));
            gState.loopHintInterval = std::max(0.05f, ReadFloat(request, "SpinBox_1", 3.0f));
            if (gState.loopHint) gState.lastHintAt = 0.0;
            return Ok(std::string("\"loop_hint\":") + (gState.loopHint ? "true" : "false") +
                      ",\"subtitle_duration\":" + std::to_string(gState.loopHintDuration) +
                      ",\"interval\":" + std::to_string(gState.loopHintInterval));
        }
        if (command == "legacy.WBP_PlayerModels.Button_3" ||
            command == "legacy.WBP_PlayerModels.Button_38") {
            const float uniformScale = ReadFloat(request, "SpinBox", 1.0f);
            const SDK::FVector scaleValue{
                uniformScale, uniformScale, uniformScale};
            int changed = 0;
            if (command == "legacy.WBP_PlayerModels.Button_38") {
                // 全员设定: fresh GetAllActorsOfClass(BPCharacter_Demo_C),
                // preserving dummies and unpossessed characters.
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    if (SetActorScaleViaV3Transform(demo, scaleValue)) ++changed;
                }
            } else {
                SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
                if (!selectedPawn ||
                    !selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                    return Fail("selected_demo_character_not_found");
                }
                if (SetActorScaleViaV3Transform(selectedPawn, scaleValue)) ++changed;
            }
            return Ok("\"scale\":" + std::to_string(uniformScale) +
                      ",\"changed\":" + std::to_string(changed));
        }
        if (command == "legacy.WBP_PlayerModels.Button_39") {
            // 自动设定 starts a 1-second timer that calls 设置玩家大小,
            // which enumerates every BPCharacter_Demo_C and applies PlayerSize.
            const bool enabled = ToggleValue(command, request);
            gState.automaticScale = ReadFloat(request, "SpinBox", 1.0f);
            gState.automaticScaleEnabled = enabled;
            if (enabled) gState.lastAutomaticScaleAt = 0.0;
            return Ok(std::string("\"auto_scale\":") +
                (enabled ? "true" : "false") +
                ",\"scale\":" + std::to_string(gState.automaticScale));
        }
        if (command == "legacy.WBP_PlayerModels.Button_24" ||
            command == "legacy.WBP_PlayerModels.Button_29") {
            const std::string path = ReadString(request, "ComboBoxString_1");
            SDK::UObject* loaded = native::LoadObject(path);
            if (!loaded || !loaded->IsA(SDK::USoundBase::StaticClass())) {
                return Fail("sound_asset_load_failed");
            }
            auto* sound = static_cast<SDK::USoundBase*>(loaded);
            // Blueprint passes 音量 and 倍速 directly to ClientPlaySound.
            const float volume = ReadFloat(
                request, "SpinBox_10", gState.soundVolume);
            const float pitch = ReadFloat(
                request, "SpinBox_11", gState.soundPitch);
            gState.soundVolume = volume;
            gState.soundPitch = pitch;
            if (command == "legacy.WBP_PlayerModels.Button_29") {
                for (SDK::AActor* actor : WorldActors(world)) {
                    if (!actor || !actor->IsA(SDK::AMP_PlayerController_C::StaticClass())) continue;
                    static_cast<SDK::AMP_PlayerController_C*>(actor)->ClientPlaySound(
                        sound, volume, pitch);
                }
            } else {
                // Button_24 explicitly calls GetPlayerController(
                // ComBoxString57Current) before casting to MP_PlayerController.
                SDK::APlayerController* controller =
                    V3SelectedGameplayController(world, request);
                if (!controller ||
                    !controller->IsA(SDK::AMP_PlayerController_C::StaticClass())) {
                    return Fail("mp_player_controller_not_found");
                }
                static_cast<SDK::AMP_PlayerController_C*>(controller)->ClientPlaySound(
                    sound, volume, pitch);
            }
            return Ok("\"volume\":" + std::to_string(volume) +
                      ",\"pitch\":" + std::to_string(pitch));
        }
        if (command == "legacy.WBP_PlayerModels.Button_17") {
            const std::string skinPath = ReadString(
                request, "skin_path", ReadString(request, "ComboBoxString"));
            const int skinIndex = ReadInt(
                request, "skin_index", ReadInt(request, "ComboBoxString", -1));
            SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            auto* selectedDemo = selectedPawn &&
                selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn)
                : nullptr;
            // Prefer the stable object path, but retain the catalog index as a
            // compatibility fallback for older UI state and older DLL replies.
            // A failed path lookup must not prevent a valid current-row index
            // from being applied.
            bool assigned = !skinPath.empty() &&
                AssignCostumeByPath(selectedDemo, skinPath);
            if (!assigned && skinIndex >= 0) {
                assigned = AssignCostumeByIndex(selectedDemo, skinIndex);
            }
            if (!assigned) {
                return Fail("costume_path_index_or_component_invalid");
            }
            return Ok("\"skin_index\":" + std::to_string(skinIndex) +
                ",\"skin_path\":\"" + JsonEscape(skinPath) + "\"");
        }
        if (command == "legacy.WBP_PlayerModels.Button_1") {
            const std::string destination = ReadString(request, "EditableTextBox");
            SDK::APlayerController* controller =
                V3SelectedGameplayController(world, request);
            if (destination.empty() || !controller) {
                return Fail("travel_target_or_controller_missing");
            }
            if (!controller->IsA(SDK::AMP_PlayerController_C::StaticClass())) {
                return Fail("selected_controller_is_not_MP_PlayerController");
            }
            static_cast<SDK::AMP_PlayerController_C*>(controller)->ClientTravel(
                FStringFromUtf8(destination), SDK::ETravelType::TRAVEL_Relative,
                true, SDK::FGuid{});
            return Ok();
        }
        if (command == "legacy.WBP_PlayerModels.Button_5") {
            // Blueprint 防虚空 is one global timer, not a per-player toggle.
            const bool enabled = ToggleValue(command, request);
            gState.antiVoidZ = ReadFloat(request, "SpinBox_2", gState.antiVoidZ);
            if (request.find("\"SpinBox_2\"") != std::string::npos) {
                gState.antiVoidAutoDetectPending = false;
                gState.antiVoidAutoDetectAfter = 0.0;
            }
            if (enabled) ProcessAntiVoidExact(world);
            return Ok(std::string("\"anti_void\":") + (enabled ? "true" : "false") +
                      ",\"minimum_z\":" + std::to_string(gState.antiVoidZ));
        }
        if (command == "legacy.WBP_PlayerModels.Button_6") {
            // 自动检测 only writes the minimum non-zero Actor Z into the UI.
            gState.antiVoidZ = DetectLowestNonZeroActorZ(world);
            gState.antiVoidAutoDetectPending = false;
            gState.antiVoidAutoDetectAfter = 0.0;
            return Ok("\"minimum_z\":" + std::to_string(gState.antiVoidZ) +
                      ",\"SpinBox_2\":" + std::to_string(gState.antiVoidZ));
        }
        if (command == "legacy.WBP_PlayerModels.Button_8") {
            const bool active = gState.freeOcmController || gState.freeOcmPawn ||
                gState.freeOcmBackPawn;
            const bool hasExplicitState = request.find("\"enabled\"") != std::string::npos;
            const bool enabled = hasExplicitState
                ? ReadBool(request, "enabled", !active)
                : !active;
            gState.toggles[command] = enabled;
            if (enabled) {
                if (active) DisableFreeOcm(world);
                if (!EnableFreeOcm(world)) {
                    gState.toggles[command] = false;
                    return Fail("free_ocm_initialization_failed");
                }
            } else {
                DisableFreeOcm(world);
                gState.toggles[command] = false;
            }
            return Ok(std::string("\"free_ocm\":") + (enabled ? "true" : "false") +
                ",\"host_mode\":" + (gState.freeOcmHostMode ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_31") {
            SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            auto* demo = selectedPawn &&
                selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn)
                : nullptr;
            if (!demo) return Fail("target_is_not_game_character");
            const bool enabled = ToggleValue(command, request);
            if (enabled) {
                RememberPersistentSelectedTarget(command, world, request, demo);
                gState.singleStaminaBackup = demo->MaxStamina;
                gState.persistentToggleFloatBackups[command] = gState.singleStaminaBackup;
                constexpr float kBlueprintInfiniteStamina = 9.999999843067494e17f;
                demo->MaxStamina = kBlueprintInfiniteStamina;
                demo->Stamina = kBlueprintInfiniteStamina;
            } else {
                demo->MaxStamina = gState.singleStaminaBackup;
                demo->Stamina = gState.singleStaminaBackup;
                ForgetPersistentSelectedTarget(command);
            }
            return Ok(std::string("\"infinite_stamina\":") +
                      (enabled ? "true" : "false") +
                      ",\"backup\":" + std::to_string(gState.singleStaminaBackup));
        }
        if (command == "legacy.WBP_PlayerModels.Button_25") {
            // Keep every kick source on one native path.  This is the same
            // execution path used by anti-cheat, blacklist and room-limit
            // enforcement, while retaining the player's list index contract.
            native::PlayerHandle selected = native::Player(
                world, V3SelectedPlayerIndex(request));
            if (selected.index < 0 || !selected.controller) {
                return Fail("selected_player_not_found");
            }
            KickPlayerNative(world, selected, "SEMOD V4 manual kick");
            return Ok();
        }
        if (command == "legacy.WBP_PlayerModels.Button_27") {
            SDK::AGameModeBase* gameMode = world->AuthorityGameMode;
            if (!gameMode) return Fail("authority_game_mode_not_found");
            int restarted = 0;
            for (SDK::AActor* actor : WorldActors(world)) {
                if (!actor || !actor->IsA(SDK::APlayerController::StaticClass())) continue;
                auto* controller = static_cast<SDK::APlayerController*>(actor);
                if (controller->K2_GetPawn()) continue;
                gameMode->RestartPlayer(controller);
                SDK::APawn* pawn = controller->K2_GetPawn();
                if (pawn) {
                    pawn->EnableInput(controller);
                    ++restarted;
                }
            }
            return Ok("\"restarted\":" + std::to_string(restarted));
        }
        if (command == "legacy.WBP_PlayerModels.Button_9") {
            const bool disabled = ToggleValue(command, request);
            for (SDK::AActor* actor : WorldActors(world)) {
                if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
                static_cast<SDK::ABPCharacter_Demo_C*>(actor)->SetCanCollide(!disabled);
            }
            if (disabled) gState.lastNoCollisionAt = 0.0;
            return Ok(std::string("\"all_player_collision_disabled\":") +
                      (disabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_37") {
            // The original visual shell/widget is preserved, but the obsolete
            // fixed 36-slot pool is replaced by the current host/client count.
            // DLL Tick owns tracking at PawnLocation + Z120 across travel.
            const bool visible = ToggleValue(command, request);
            return Ok(std::string("\"player_names_visible\":") +
                (visible ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_53") {
            const bool enabled = ToggleValue(command, request);
            if (enabled) {
                // The Blueprint calls 烟花防炸人 once before starting its
                // looping one-second timer. Force the next native Tick to take
                // that first snapshot immediately.
                gState.lastFireworkScanAt = 0.0;
            } else {
                gState.fireworkDestroyBatches.clear();
                gState.lastFireworkScanAt = 0.0;
            }
            return Ok(std::string("\"anti_firework_damage\":") +
                      (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_116") {
            const bool enabled = ToggleValue(command, request);
            SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            auto* demo = selectedPawn &&
                selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn)
                : nullptr;
            if (enabled && demo) RememberPersistentSelectedTarget(command, world, request, demo);
            if (!enabled) ForgetPersistentSelectedTarget(command);
            if (demo) {
                // The button modifies only the currently selected player.
                demo->CanJumpscare = !enabled;
                demo->CanKill = !enabled;
            }

            if (enabled) {
                // Native replacement for the 0.01 timer and spawned
                // BP_GodMode_C. Run the first passes immediately, then Tick
                // preserves their authored repeat intervals.
                SetGodModeAttackAllowed(world, false);
                ProcessGodModeCollision(world, true);
                gState.lastGodModeAttackAt = 0.0;
                gState.lastGodModeAt = 0.0;
            } else {
                // ClearTimer + BP_GodMode EndPlay restore paths.
                SetGodModeAttackAllowed(world, true);
                ProcessGodModeCollision(world, false);
                gState.lastGodModeAttackAt = 0.0;
                gState.lastGodModeAt = 0.0;
            }
            return Ok(std::string("\"god_mode\":") + (enabled ? "true" : "false") +
                      ",\"selected_player_found\":" + (demo ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_30") {
            // WBP_PlayerModels.Button_30 branches on IsServer before toggling
            // its local state.  A client click is an authored no-op.
            if (!SDK::UKismetSystemLibrary::IsServer(world)) {
                return Ok("\"server_authority\":false");
            }
            SDK::APawn* selectedPawn = V3SelectedDemoPawn(world, request);
            auto* demo = selectedPawn &&
                selectedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(selectedPawn)
                : nullptr;
            if (!demo || !demo->CharacterMovement) {
                return Fail("target_character_movement_not_found");
            }
            const bool enabled = ToggleValue(command, request);
            if (enabled) RememberPersistentSelectedTarget(command, world, request, demo);
            else ForgetPersistentSelectedTarget(command);
            auto* movement = demo->CharacterMovement;
            movement->SetMovementMode(
                enabled ? SDK::EMovementMode::MOVE_Flying
                        : SDK::EMovementMode::MOVE_Walking,
                0);
            if (movement->UpdatedPrimitive) {
                movement->UpdatedPrimitive->SetCollisionEnabled(
                    enabled ? SDK::ECollisionEnabled::NoCollision
                            : SDK::ECollisionEnabled::QueryAndPhysics);
            }
            return Ok(std::string("\"noclip\":") +
                      (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_23") {
            // This feature is authored entirely in BP_SE_HostCanPickUpItem_C.
            // The DLL must only spawn it and must not duplicate its trace,
            // focus, pickup, inventory, or input logic.
            SDK::AActor* actor = native::SpawnActor(
                world,
                "/Game/Mods/SEMOD_P/HostCanPickUpItem/BP_SE_HostCanPickUpItem.BP_SE_HostCanPickUpItem_C",
                SDK::FVector{}, SDK::FRotator{},
                SDK::FVector{1.0f, 1.0f, 1.0f}, nullptr);
            if (!native::IsLiveActor(actor, world)) {
                return Fail("host_pickup_blueprint_spawn_failed");
            }
            gState.toggles[command] = false;
            return Ok("\"host_pickup_blueprint_spawned\":true");
        }
        if (command == "legacy.WBP_PlayerModels.Button_111") {
            const bool visible = ToggleValue(command, request);
            if (!visible) DestroyWidgetTrackerMap(world, gState.playerInventoryLabels);
            return Ok(std::string("\"inventory_visible\":") +
                      (visible ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_26") {
            const bool enabled = ToggleValue(command, request);
            const int colorIndex = ReadInt(
                request, "color_index", ReadInt(request, "ComboBoxString_66", 0));
            const int stencil = std::clamp(colorIndex + 1, 1, 255);
            gState.playerEspStencil = stencil;
            if (enabled) {
                (void)EnsureEspPostProcess(world);
                gState.lastPlayerEspAt = 0.0;
            }
            // Reconcile immediately so disabling never leaves stale custom
            // depth on the old map or on entities using a separate stencil.
            gState.espReconcilePending = true;
            ReconcileSeparatedEspDepth(world);
            UpdateEspPostProcess(world);
            return Ok(std::string("\"player_esp\":") +
                      (enabled ? "true" : "false") +
                      ",\"stencil\":" + std::to_string(stencil) +
                      ",\"material_path\":\"" +
                      JsonEscape(gState.espMaterialPath) + "\"");
        }
        if (command == "legacy.WBP_PlayerModels.Button_119") {
            const bool enabled = ToggleValue(command, request);
            constexpr float kBlueprintInfiniteStamina = 9.999999843067494e17f;
            // 全体无限体力开关: enabled starts a 1-second timer whose
            // Staminainf body writes the huge Blueprint constant. Disabled
            // clears the timer and restores every BPCharacter_Demo to 45.
            for (SDK::AActor* actor : WorldActors(world)) {
                if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
                auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(actor);
                demo->MaxStamina = enabled ? kBlueprintInfiniteStamina : 45.0f;
                demo->Stamina = enabled ? kBlueprintInfiniteStamina : 45.0f;
            }
            if (enabled) gState.lastAllStaminaAt = 0.0;
            return Ok(std::string("\"all_infinite_stamina\":") +
                      (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_40") {
            gState.autoUnstick = ToggleValue(command, request);
            if (gState.autoUnstick) gState.lastAutoUnstickAt = 0.0;
            return Ok(std::string("\"auto_unstick\":") +
                      (gState.autoUnstick ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerModels.Button_4") {
            // Native replacement for BP_SE_LongInteract_C. Tick performs the
            // exact F-key trace, requires an InteractableActor and distance >200.
            const bool enabled = ToggleValue(command, request);
            return Ok(std::string("\"long_interaction\":") +
                      (enabled ? "true" : "false"));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerStart.")) {
        // WBP_PlayerStart uses a fresh GetAllActorsOfClass result for every
        // click. Do not reuse WorldActors(): its order/cache can lag behind a
        // streamed level and made both setters silently target stale actors.
        SDK::TArray<SDK::AActor*> foundStarts;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world, SDK::APlayerStart::StaticClass(), &foundStarts);
        std::vector<SDK::APlayerStart*> playerStarts;
        playerStarts.reserve(static_cast<std::size_t>(std::max(0, foundStarts.Num())));
        for (int i = 0; i < foundStarts.Num(); ++i) {
            if (!foundStarts.IsValidIndex(i) || !foundStarts[i] ||
                !foundStarts[i]->IsA(SDK::APlayerStart::StaticClass())) {
                continue;
            }
            playerStarts.push_back(static_cast<SDK::APlayerStart*>(foundStarts[i]));
        }
        const int selectedIndex = ReadInt(request, "player_index", 0);
        const SDK::FVector requestedLocation = ReadVector(
            request, "SpinBox_85", "SpinBox_169", "SpinBox_225", {});

        auto selectedPlayerStart = [&]() -> SDK::APlayerStart* {
            // Exact graph selection: ComBoxString57Current indexes the
            // Playerstarts/GetAllActorsOfClass array. Keep the same index
            // contract rather than resolving a potentially different spawn via
            // GameMode.K2_FindPlayerStart.
            if (selectedIndex >= 0 &&
                static_cast<std::size_t>(selectedIndex) < playerStarts.size()) {
                return playerStarts[static_cast<std::size_t>(selectedIndex)];
            }
            return nullptr;
        };

        auto setStartLocation = [&](SDK::APlayerStart* start) -> bool {
            if (!start) return false;
            SDK::USceneComponent* root = start->K2_GetRootComponent();
            const SDK::EComponentMobility originalMobility = root
                ? root->Mobility : SDK::EComponentMobility::Movable;
            if (root && originalMobility != SDK::EComponentMobility::Movable) {
                root->SetMobility(SDK::EComponentMobility::Movable);
            }

            // Match the Blueprint's K2_TeleportTo first.  PlayerStart roots are
            // commonly Static in cooked levels, so additionally drive the root
            // component with the no-sweep teleport path.  Do not treat the
            // unused Blueprint return pin as a feature failure.
            (void)start->K2_TeleportTo(requestedLocation, start->K2_GetActorRotation());
            SDK::FHitResult hit{};
            (void)start->K2_SetActorLocation(
                requestedLocation, false, &hit, true);
            if (root) {
                root->K2_SetWorldLocationAndRotation(
                    requestedLocation, start->K2_GetActorRotation(),
                    false, &hit, true);
                // Keep the generated SDK mirror coherent on builds where the
                // SceneComponent wrapper returns before its cached transform is
                // refreshed.  The following K2 call still owns propagation.
                root->RelativeLocation = requestedLocation;
                root->K2_SetWorldLocation(
                    requestedLocation, false, &hit, true);
            }

            // Preserve Movable after relocation. Restoring Static immediately
            // can cause the cooked scene component to snap back on the next
            // transform update. This changes no collision/visibility settings.
            return true;
        };

        if (command == "legacy.WBP_PlayerStart.Button_Locate") {
            SDK::APawn* selected = V3SelectedDemoPawn(world, request);
            if (!selected) return Fail("selected_player_not_found_for_player_start_locate");
            const SDK::FVector location = selected->K2_GetActorLocation();
            return Ok("\"SpinBox_85\":" + std::to_string(location.X) +
                ",\"SpinBox_169\":" + std::to_string(location.Y) +
                ",\"SpinBox_225\":" + std::to_string(location.Z) +
                ",\"location\":" + JsonVector(location));
        }

        if (command == "legacy.WBP_PlayerStart.Button_61") {
            SDK::APlayerStart* start = selectedPlayerStart();
            if (!start) return Fail("selected_player_start_not_found");
            const SDK::FVector location = start->K2_GetActorLocation();
            return Ok("\"SpinBox_85\":" + std::to_string(location.X) +
                ",\"SpinBox_169\":" + std::to_string(location.Y) +
                ",\"SpinBox_225\":" + std::to_string(location.Z) +
                ",\"spawn_location\":" + JsonVector(location));
        }
        if (command == "legacy.WBP_PlayerStart.Button_58") {
            SDK::APlayerStart* start = selectedPlayerStart();
            if (!start) return Fail("selected_player_start_not_found");
            (void)setStartLocation(start);
            return Ok("\"spawn_location\":" + JsonVector(requestedLocation) +
                ",\"player_start_index\":" + std::to_string(selectedIndex));
        }
        if (command == "legacy.WBP_PlayerStart.Button_62") {
            if (playerStarts.empty()) return Fail("player_start_list_empty");
            int moved = 0;
            for (SDK::APlayerStart* start : playerStarts) {
                if (setStartLocation(start)) ++moved;
            }
            return Ok("\"moved\":" + std::to_string(moved) +
                ",\"total\":" + std::to_string(playerStarts.size()) +
                ",\"spawn_location\":" + JsonVector(requestedLocation));
        }
        if (command == "legacy.WBP_PlayerStart.Button_63") {
            const bool enabled = ToggleValue(command, request);
            return Ok(std::string("\"spawn_points_visible\":") +
                (enabled ? "true" : "false"));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerTracks.")) {
        const int playerIndex = ReadInt(request, "player_index", 0);
        if (command == "legacy.WBP_PlayerTracks.Button_80") {
            // Persist the user's desired recording state, but never persist a
            // raw Pawn pointer. The selected target is serialized as SteamID
            // (preferred) or player index and rebound after travel/restart.
            // This preserves the Blueprint rule that changing the ComboBox
            // while already recording does not silently switch the source.
            const bool enabled = ToggleValue(command, request);
            gState.recordingTrack = false;
            gState.recordingPlayer = -1;
            gState.recordingPawn = nullptr;
            if (enabled) {
                SDK::APawn* selected = V3SelectedDemoPawn(world, request);
                if (!selected || !selected->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                    gState.toggles[command] = false;
                    ForgetPersistentSelectedTarget(command);
                    return Fail(
                        "selected_track_player_not_found:index=" +
                        std::to_string(playerIndex));
                }
                auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(selected);
                RememberPersistentSelectedTarget(command, world, request, demo);
                gState.recordingTrack = true;
                gState.recordingPlayer = playerIndex;
                gState.recordingPawn = demo;
                gState.lastTrackSample = 0.0;
            } else {
                ForgetPersistentSelectedTarget(command);
            }
            return Ok(std::string("\"recording\":") +
                (gState.recordingTrack ? "true" : "false") +
                ",\"points\":" + std::to_string(gState.moveHistory.size()));
        }
        if (command == "legacy.WBP_PlayerTracks.Button_81") {
            if (gState.moveHistory.empty()) {
                return Fail("track_record_empty");
            }
            // Keep exactly one authored BP_BackCAM instance. Any previous
            // preview is destroyed before spawning, and completion destroys
            // the new actor immediately after its final transform.
            StopTrackPreview(world);
            gState.trackPreviewActor = SpawnTrackPreviewActor(world);
            if (!native::IsLiveActor(gState.trackPreviewActor, world)) {
                gState.trackPreviewActor = nullptr;
                gState.trackPreviewActive = false;
                return Fail("track_backcam_spawn_failed");
            }
            gState.trackPreviewIndex = 0;
            gState.trackPreviewActive = true;
            gState.trackPreviewSpawnRetries = 0;
            gState.trackPreviewNextSpawnRetryAt = 0.0;
            return Ok("\"points\":" + std::to_string(gState.moveHistory.size()) +
                ",\"preview_started\":true,"
                "\"actor_class\":\"BP_BackCAM_C\","
                "\"actor_name\":\"" + JsonEscape(gState.trackPreviewActor->GetName()) + "\","
                "\"execution_prompt\":\"已开始执行轨迹\"");
        }
        if (command == "legacy.WBP_PlayerTracks.Button_83") {
            if (gState.trackViewActive || gState.trackSpectator ||
                gState.trackOriginalPawn) {
                StopTrackView(world);
                return Ok("\"view_started\":false");
            }

            // Exact authored order:
            //   pawngcbf = GetPlayerPawn(0)
            //   spawn hidden SpectatorPawn with Owner=None
            //   GetPlayerController(0) + GetPlayerPawn(0) -> DisableInput
            //   fresh GetPlayerController(0) -> UnPossess
            //   fresh GetPlayerController(0) -> Possess(spectator)
            // Empty arrays still start and are cleaned by the first 0.01 s
            // callback.  The click graph does not pre-stop an existing view.
            SDK::APawn* originalPawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            if (!originalPawn) return Fail("local_player_not_ready");

            SDK::AActor* raw = native::SpawnActor(
                world, "Class /Script/Engine.SpectatorPawn", {}, {},
                SDK::FVector{1.0f, 1.0f, 1.0f}, nullptr);
            if (!raw || !raw->IsA(SDK::ASpectatorPawn::StaticClass())) {
                if (raw) raw->K2_DestroyActor();
                return Fail("spectator_pawn_spawn_failed");
            }
            auto* spectator = static_cast<SDK::ASpectatorPawn*>(raw);
            spectator->SetActorHiddenInGame(true);

            SDK::APlayerController* disableController =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            SDK::APawn* disablePawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            if (!disableController || !disablePawn) {
                spectator->K2_DestroyActor();
                return Fail("local_player_not_ready");
            }
            disablePawn->DisableInput(disableController);

            SDK::APlayerController* unpossessController =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            if (unpossessController) {
                unpossessController->UnPossess();
            }

            SDK::APlayerController* possessController =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            if (!possessController) {
                spectator->K2_DestroyActor();
                originalPawn->EnableInput(disableController);
                return Fail("local_player_not_ready");
            }
            possessController->Possess(spectator);

            gState.trackSpectator = spectator;
            gState.trackOriginalPawn = originalPawn;
            gState.trackViewerController = possessController;
            gState.trackViewIndex = 0;
            gState.trackViewActive = true;
            return Ok("\"points\":" + std::to_string(gState.moveHistory.size()) +
                ",\"view_started\":true");
        
        }
        if (command == "legacy.WBP_PlayerTracks.Button_82") {
            // Clear button owns only Array_Clear(movehistory). Existing replay
            // timers/controllers are left alive and terminate naturally on
            // their next 0.01-second callback.
            gState.moveHistory.clear();
            return Ok("\"points\":0");
        }
        if (command == "legacy.WBP_PlayerTracks.Button_108" ||
            command == "legacy.WBP_PlayerTracks.Button_109") {
            const bool save = command.back() == '9';
            const char* key = save ? "EditableTextBox_3" : "EditableTextBox_2";
            const std::string name = ReadString(request, key, "Track_Default");
            std::filesystem::path path = NativeTrackPath(name);
            if (save) {
                std::ofstream file(path);
                file << "MAP\t" << SDK::UGameplayStatics::GetCurrentLevelName(
                    world, true).ToString() << '\n';
                for (const auto& p : gState.moveHistory) {
                    file << p.location.X << ' ' << p.location.Y << ' ' << p.location.Z << ' '
                         << p.rotation.Pitch << ' ' << p.rotation.Yaw << ' ' << p.rotation.Roll << ' '
                         << p.scale.X << ' ' << p.scale.Y << ' ' << p.scale.Z << '\n';
                }
                return file ? Ok("\"points\":" + std::to_string(gState.moveHistory.size()))
                            : Fail("track_save_failed");
            }
            std::ifstream file(path);
            if (!file) {
                // One-way compatibility with native builds that previously
                // replaced punctuation/Unicode bytes with underscores.
                path = LegacySanitizedTrackPath(name);
                file.open(path);
            }
            if (!file) return Fail("track_file_not_found");
            std::string firstLine;
            std::getline(file, firstLine);
            if (StartsWith(firstLine, "MAP\t")) {
                const std::string savedMap = firstLine.substr(4);
                const std::string currentMap = SDK::UGameplayStatics::GetCurrentLevelName(
                    world, true).ToString();
                if (savedMap != currentMap) {
                    return Fail("track_map_mismatch: saved=" + savedMap +
                        "; current=" + currentMap);
                }
            } else {
                // Backward-compatible V4 text files written before the native
                // map contract was restored.
                file.clear();
                file.seekg(0);
            }
            gState.moveHistory.clear();
            auto appendTrackLine = [](const std::string& line) {
                std::istringstream row(line);
                TrackPoint point;
                if (!(row >> point.location.X >> point.location.Y >> point.location.Z
                          >> point.rotation.Pitch >> point.rotation.Yaw >> point.rotation.Roll)) {
                    return;
                }
                // Native V4 files written before full FTransform parity contain
                // six values.  Keep them loadable with the Blueprint default
                // Scale3D of 1/1/1; new files preserve all nine values.
                SDK::FVector scale{1.0f, 1.0f, 1.0f};
                if (row >> scale.X >> scale.Y >> scale.Z) point.scale = scale;
                gState.moveHistory.push_back(point);
            };
            if (!StartsWith(firstLine, "MAP\t") && !firstLine.empty()) {
                appendTrackLine(firstLine);
            }
            std::string trackLine;
            while (std::getline(file, trackLine)) appendTrackLine(trackLine);
            return Ok("\"points\":" + std::to_string(gState.moveHistory.size()));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerPlay.")) {
        if (command == "legacy.WBP_PlayerPlay.SpinBox_2.OnValueChanged") {
            gState.rotateSpeed = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_2", gState.rotateSpeed));
            return Ok("\"rotate_speed\":" + std::to_string(gState.rotateSpeed));
        }
        if (command == "legacy.WBP_PlayerPlay.SpinBox_1.OnValueChanged") {
            gState.flightSpeed = std::max(0.0f, ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_1", gState.flightSpeed)));
            return Ok("\"flight_speed\":" + std::to_string(gState.flightSpeed));
        }
        if (command == "legacy.WBP_PlayerPlay.SpinBox.OnValueChanged") {
            gState.longJumpSpeedCap = std::max(0.0f, ReadFloat(
                request, "value", ReadFloat(
                    request, "SpinBox", gState.longJumpSpeedCap)));
            return Ok("\"long_jump_speed_cap\":" +
                      std::to_string(gState.longJumpSpeedCap));
        }
        if (command == "legacy.WBP_PlayerPlay.SpinBox_21.OnValueChanged") {
            gState.jumpHigh = ReadFloat(
                request, "value", ReadFloat(request, "SpinBox_21", gState.jumpHigh));
            return Ok("\"jump_high\":" + std::to_string(gState.jumpHigh));
        }
        if (command == "legacy.WBP_PlayerPlay.EditableTextBox.OnTextChanged") {
            gState.welcomePrefix = ReadString(
                request, "text", ReadString(request, "EditableTextBox"));
            return Ok("\"welcome_prefix\":\"" +
                      JsonEscape(gState.welcomePrefix) + "\"");
        }
        if (command == "legacy.WBP_PlayerPlay.EditableTextBox_2.OnTextChanged") {
            gState.welcomeSuffix = ReadString(
                request, "text", ReadString(request, "EditableTextBox_2"));
            return Ok("\"welcome_suffix\":\"" +
                      JsonEscape(gState.welcomeSuffix) + "\"");
        }
        if (command == "legacy.WBP_PlayerPlay.EditableTextBox_1.OnTextChanged") {
            gState.welcomeSoundPath = ReadString(
                request, "text", ReadString(request, "EditableTextBox_1"));
            return Ok("\"welcome_sound_path\":\"" +
                      JsonEscape(gState.welcomeSoundPath) + "\"");
        }
        if (command == "legacy.WBP_PlayerPlay.Button_30") {
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            if (!pawn || !controller) return Fail("local_player_not_ready");
            const bool enabled = ToggleValue(command, request);
            if (enabled) {
                if (native::IsLiveActor(gState.thirdPersonCamera, world)) {
                    gState.thirdPersonCamera->K2_DestroyActor();
                }
                gState.thirdPersonBackViewTarget = controller->GetViewTarget();
                gState.thirdPersonPlayer = 0;
                MaintainThirdPersonCamera(world);
                if (!native::IsLiveActor(gState.thirdPersonCamera, world)) {
                    gState.toggles[command] = false;
                    return Fail("native_third_person_camera_spawn_failed");
                }
            } else {
                SDK::AActor* restore = native::IsLiveActor(
                    gState.thirdPersonBackViewTarget, world)
                    ? gState.thirdPersonBackViewTarget : pawn;
                controller->SetViewTargetWithBlend(
                    restore, 0.3f,
                    SDK::EViewTargetBlendFunction::VTBlend_Linear, 0.0f, true);
                if (native::IsLiveActor(gState.thirdPersonCamera, world)) {
                    gState.thirdPersonCamera->K2_DestroyActor();
                }
                gState.thirdPersonCamera = nullptr;
                gState.thirdPersonBackViewTarget = nullptr;
                gState.thirdPersonWorld = nullptr;
                gState.thirdPersonPawn = nullptr;
                gState.thirdPersonAttachedPawn = nullptr;
                gState.thirdPersonController = nullptr;
                gState.lastThirdPersonResolveAt = 0.0;
                gState.thirdPersonPlayer = -1;
            }
            return Ok(std::string("\"third_person\":") + (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.Button") {
            const bool enabled = ToggleValue(command, request);
            gState.rotateSpeed = ReadFloat(request, "SpinBox_2", 4.0f);
            if (!enabled) {
                // BP_ALLR.ReceiveEndPlay restores every character Mesh to the
                // original relative rotation (Pitch=0,Yaw=-90,Roll=0).
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    if (!demo || !demo->Mesh) continue;
                    SDK::FHitResult hit{};
                    demo->Mesh->K2_SetRelativeRotation(
                        SDK::FRotator{0.0f, -90.0f, 0.0f}, false, &hit, false);
                }
            }
            return Ok(std::string("\"rotate_all\":") + (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_1") {
            // Native BP_SkinstCanOpenDoor_C lifecycle.  The actual one-second
            // server trace/controller logic runs from ProcessSkinStealerDoors.
            const bool enabled = ToggleValue(command, request);
            if (enabled) gState.lastSkinStealerDoorAt = 0.0;
            return Ok(std::string("\"skinstealer_open_door\":") +
                (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_3") {
            // BP_SE_FLY_C is a single local-player controller Actor, not a
            // selected-player toggle.  Mirror its BeginPlay/EndPlay lifecycle
            // and let ProcessNativeFlight execute the authored Tick movement.
            const bool enabled = ToggleValue(command, request);
            gState.flightSpeed = std::max(
                0.0f, ReadFloat(request, "SpinBox_1", 50.0f));
            if (enabled) {
                if (!EnableNativeFlight(world)) {
                    gState.toggles[command] = false;
                    return Fail("local_player_flight_initialization_failed");
                }
            } else {
                DisableNativeFlight(world);
            }
            return Ok(std::string("\"flight\":") +
                (enabled ? "true" : "false") +
                ",\"speed\":" + std::to_string(gState.flightSpeed));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_2") {
            const bool enabled = ToggleValue(command, request);
            gState.welcomePrefix = ReadString(request, "EditableTextBox", "欢迎 ");
            gState.welcomeSuffix = ReadString(request, "EditableTextBox_2", " 进入房间。");
            gState.welcomeSoundPath = ReadString(request, "EditableTextBox_1");
            gState.welcomeEnableAt = enabled ? MonotonicSeconds() : 0.0;
            gState.welcomeRun = false;
            gState.welcomePlayerCount = 0;
            gState.welcomedPlayers.clear();
            return Ok(std::string("\"welcome_message\":") + (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_4") {
            // Exact WBP_PlayerPlay.Button_4: always GetPlayerPawn(0), cast to
            // BPCharacter_Demo, call SRV_Launch(JumpHigh), then local
            // LaunchCharacter((0,0,JumpHigh), XYOverride=false, ZOverride=true).
            SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn)
                : nullptr;
            if (!demo) return Fail("local_demo_character_not_found");
            const float jumpHigh = ReadFloat(
                request, "JumpHigh", ReadFloat(
                    request, "SpinBox_21", gState.jumpHigh));
            gState.jumpHigh = jumpHigh;
            demo->SRV_Launch(jumpHigh);
            demo->LaunchCharacter(
                SDK::FVector{0.0f, 0.0f, jumpHigh}, false, true);
            return Ok("\"jump_high\":" + std::to_string(jumpHigh));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_5") {
            // Exact WBP_PlayerPlay.Button_5: GetPlayerPawn(0) and
            // GetPlayerController(0), then set the same replicated-movement
            // toggle on both objects.
            SDK::APawn* pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            if (!pawn || !controller) {
                return Fail("local_player_or_controller_not_found");
            }
            const bool enabled = ToggleValue(command, request);
            pawn->SetReplicateMovement(enabled);
            controller->SetReplicateMovement(enabled);
            return Ok(std::string("\"replicate_movement\":") +
                (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.CheckBox_2") {
            // BP_SE_LONGJUMP_C.AutoJump is read every Tick from this UI state.
            const bool enabled = ReadBool(
                request, "enabled", ReadBool(request, "CheckBox_2", false));
            gState.longJumpAutoJump = enabled;
            gState.toggles[command] = enabled;
            return Ok(std::string("\"auto_jump\":") +
                (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_PlayerPlay.Button_6") {
            // Spawn/destroy the native BP_SE_LONGJUMP_C equivalent.  The
            // original only controls local player 0 and stores defaults on its
            // first Tick.
            const bool enabled = ToggleValue(command, request);
            gState.longJumpSpeedCap = std::max(
                0.0f, ReadFloat(request, "SpinBox", 675.0f));
            gState.longJumpAutoJump = ReadBool(
                request, "enabled_auto_jump",
                ReadBool(request, "CheckBox_2", gState.longJumpAutoJump));
            gState.toggles["legacy.WBP_PlayerPlay.CheckBox_2"] =
                gState.longJumpAutoJump;
            gState.longJumpEnabled = enabled;
            ResetLongJumpRuntime();
            return Ok(std::string("\"long_jump\":") +
                (enabled ? "true" : "false") +
                ",\"speed_cap\":" +
                std::to_string(gState.longJumpSpeedCap) +
                ",\"auto_jump\":" +
                (gState.longJumpAutoJump ? "true" : "false"));
        }
    }

    if (StartsWith(command, "legacy.WBP_PlayerAntiCheat.")) {
        if (!IsRestartPersistentToggleCommand(command))
            return Fail("unsupported_native_player_command: " + command);
        const bool enabled = ToggleValue(command, request);
        if (command == vest_light_guard::kToggleCommand) {
            vest_light_guard::SetEnabled(enabled);
            if (enabled) vest_light_guard::RequestSweep();
            vest_light_guard::Pump(world);
            return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false") +
                ",\"cleanup_pending\":" + (vest_light_guard::CleanupPending() ? "true" : "false") +
                ",\"blocked_count\":" + std::to_string(vest_light_guard::BlockedCount()) +
                ",\"destroyed_count\":" + std::to_string(vest_light_guard::DestroyedCount()));
        }

        RefreshAntiCheatHookState();
        FunctionHook::SetLobbyFreezeProtectionEnabled(
            gState.toggles["legacy.WBP_PlayerAntiCheat.Button_PreventLobbyFreeze"]);
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false") +
                  ",\"native_hook_enabled\":" +
                  (gState.antiCheatHookEnabled ? "true" : "false") +
                  ",\"lobby_freeze_guard_enabled\":" +
                  (FunctionHook::LobbyFreezeProtectionEnabled() ? "true" : "false") +
                  ",\"lobby_freeze_blocked\":" +
                  std::to_string(FunctionHook::LobbyFreezeBlockedCount()) +
                  ",\"crash_guard_enabled\":" +
                  (gState.antiCrash ? "true" : "false"));
    }

    return Fail("unsupported_native_player_command: " + command);
}


int ApplySkipBunkerVote(SDK::UWorld* world) {
    if (!world) return 0;
    // ModActor.BeginPlay: GetCurrentLevelName(RemovePrefix=true) == "Bunker"
    // AND saved NOBKDH before invoking 跳过Bunker动画.
    if (SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString() != "Bunker") {
        return 0;
    }
    SDK::TArray<SDK::AActor*> controllers;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world, SDK::ABP_BasePlayerController_C::StaticClass(), &controllers);
    int voted = 0;
    for (int i = 0; i < controllers.Num(); ++i) {
        if (!controllers.IsValidIndex(i) ||
            !IsAProtected(
                controllers[i],
                SDK::ABP_BasePlayerController_C::StaticClass())) {
            continue;
        }
        static_cast<SDK::ABP_BasePlayerController_C*>(controllers[i])
            ->VoteToSkipVideo();
        ++voted;
    }
    return voted;
}

bool SendConsoleCommandAllPaths(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    const std::string& command) {
    if (!world || !controller || command.empty()) return false;
    const SDK::FString text = FStringFromUtf8(command);
    // The original Blueprints use ExecuteConsoleCommand. SendToConsole reaches
    // the PlayerController viewport path; ExecuteConsoleCommand with both a
    // specific player and nullptr covers the two UE4 Exec routes used by
    // packaged builds.
    controller->SendToConsole(text);
    SDK::UKismetSystemLibrary::ExecuteConsoleCommand(world, text, controller);
    SDK::UKismetSystemLibrary::ExecuteConsoleCommand(world, text, nullptr);
    return true;
}

bool ExecuteShippingViewModeCommand(
    SDK::UWorld* world,
    const std::string& consoleCommand,
    const std::string& resultingState,
    std::string* error) {
    if (!world) {
        if (error) *error = "active_game_world_not_ready";
        return false;
    }
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller) {
        if (error) *error = "local_player_controller_not_found";
        return false;
    }

    // UE4.27 Shipping gates all debug view modes (including PREVVIEWMODE and
    // NEXTVIEWMODE) through AllowDebugViewmodes().  The previous rewrite
    // removed this guard override while trying to repair direct selection,
    // which made the two originally-working arrow buttons stop as well.
    std::string hookError;
    const bool overrideInstalled =
        shipping_view_mode::EnsureDebugViewModesAllowed(&hookError);
    if (!overrideInstalled) {
        LogWarning(
            "AllowDebugViewmodes override unavailable (%s); falling back to the Blueprint console-command path.",
            hookError.empty() ? "unknown_error" : hookError.c_str());
    }

    // Preserve the exact Blueprint ExecuteConsoleCommand call, while also
    // feeding the PlayerController Exec path used by some packaged builds.
    // ForceDebugViewModes is submitted before every operation because its
    // startup/read-only behavior differs between UE4.27 Shipping builds.
    SendConsoleCommandAllPaths(world, controller, "r.ForceDebugViewModes 1");
    SendConsoleCommandAllPaths(world, controller, "r.ForceDebugViewModes=1");
    SendConsoleCommandAllPaths(world, controller, consoleCommand);
    if (StartsWith(consoleCommand, "ViewMode ") ||
        StartsWith(consoleCommand, "viewmode ")) {
        const std::size_t separator = consoleCommand.find(' ');
        if (separator != std::string::npos) {
            SendConsoleCommandAllPaths(
                world, controller,
                "VIEWMODE " + consoleCommand.substr(separator + 1));
        }
    }

    gState.viewMode = resultingState;
    if (error) error->clear();
    return true;
}

struct ViewModeEntry final {
    const char* key;
    const char* engineToken;
    int index;
};

constexpr int kEngineViewModeMax = 29;

const std::vector<std::string>& GetViewModeNames() {
    static const std::vector<std::string> names = {
        "BrushWireframe", "Wireframe", "Unlit", "Lit",
        "DetailLighting", "LightingOnly", "LightComplexity", "IDK(None)",
        "ShaderComplexity", "LightmapDensity", "LitLightmapDens", "Reflections",
        "BufferVis", "Voxel(Disabled)", "StatLightOverlap", "PlayerCollision",
        "VisCollision", "Unused(Disabled)", "MeshLODColor", "QuadOverdraw",
        "PrimitiveDist", "MeshUVDensity", "Shader&Quads", "HLODColoration",
        "GroupLODColor", "MatTexScales", "ReqTexRes", "PathTracing",
        "RayTracingDebug"
    };
    return names;
}

const std::array<ViewModeEntry, 29> kViewModes{{
    {"brushwireframe", "BrushWireframe", 0},
    {"wireframe", "Wireframe", 1},
    {"unlit", "Unlit", 2},
    {"lit", "Lit", 3},
    {"detaillighting", "DetailLighting", 4},
    {"lightingonly", "LightingOnly", 5},
    {"lightcomplexity", "LightComplexity", 6},
    {"idknone", "IDK(None)", 7},
    {"shadercomplexity", "ShaderComplexity", 8},
    {"lightmapdensity", "LightmapDensity", 9},
    {"litlightmapdens", "LitLightmapDens", 10},
    {"reflections", "Reflections", 11},
    {"buffervis", "BufferVis", 12},
    {"voxeldisabled", "Voxel(Disabled)", 13},
    {"statlightoverlap", "StatLightOverlap", 14},
    {"playercollision", "PlayerCollision", 15},
    {"viscollision", "VisCollision", 16},
    {"unuseddisabled", "Unused(Disabled)", 17},
    {"meshlodcolor", "MeshLODColor", 18},
    {"quadoverdraw", "QuadOverdraw", 19},
    {"primitivedist", "PrimitiveDist", 20},
    {"meshuvdensity", "MeshUVDensity", 21},
    {"shaderquads", "Shader&Quads", 22},
    {"hlodcoloration", "HLODColoration", 23},
    {"grouplodcolor", "GroupLODColor", 24},
    {"mattexscales", "MatTexScales", 25},
    {"reqtexres", "ReqTexRes", 26},
    {"pathtracing", "PathTracing", 27},
    {"raytracingdebug", "RayTracingDebug", 28},
}};

std::string NormalizeViewModeKey(const std::string& requestedMode) {
    std::string key;
    key.reserve(requestedMode.size());
    for (unsigned char ch : requestedMode) {
        if (std::isalnum(ch)) key.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (key == "litdetaillighting") key = "detaillighting";
    if (key == "visualizebuffer" || key == "buffervisualization") key = "buffervis";
    if (key == "litlightmapdensity") key = "litlightmapdens";
    if (key == "reflectionoverride") key = "reflections";
    if (key == "stationarylightoverlap") key = "statlightoverlap";
    if (key == "collisionpawn") key = "playercollision";
    if (key == "collisionvisibility") key = "viscollision";
    if (key == "lodcoloration") key = "meshlodcolor";
    if (key == "primitivedistanceaccuracy") key = "primitivedist";
    if (key == "meshuvdensityaccuracy") key = "meshuvdensity";
    if (key == "shadercomplexitywithquadoverdraw") key = "shaderquads";
    if (key == "hlodcolor") key = "hlodcoloration";
    if (key == "grouplodcoloration") key = "grouplodcolor";
    if (key == "materialtexturescaleaccuracy") key = "mattexscales";
    if (key == "requiredtextureresolution") key = "reqtexres";
    return key;
}

const ViewModeEntry* FindViewModeEntry(const std::string& requestedMode) {
    const std::string key = NormalizeViewModeKey(requestedMode);
    if (!key.empty() && std::all_of(key.begin(), key.end(), [](unsigned char ch) {
            return std::isdigit(ch) != 0;
        })) {
        try {
            const int index = std::stoi(key);
            if (index >= 0 && index < static_cast<int>(kViewModes.size())) {
                return &kViewModes[static_cast<std::size_t>(index)];
            }
            for (const ViewModeEntry& entry : kViewModes) {
                if (entry.index == index) return &entry;
            }
        } catch (...) {
        }
    }
    for (const ViewModeEntry& entry : kViewModes) {
        if (key == entry.key) return &entry;
    }
    return nullptr;
}

// The V5 view-mode implementation intentionally follows the supplied native
// code: ViewModeIndex is an int32 stored at UGameViewportClient + 0xB0.
// Keep this as a small SEH leaf so a stale viewport pointer cannot take down
// the injected DLL.  No C++ objects with destructors are created in the
// protected region (MSVC C2712-safe).
bool WriteFixedViewportViewMode(
    SDK::UEngine* engine,
    SDK::UGameViewportClient* viewport,
    bool updateGamma,
    float gamma,
    std::int32_t index) noexcept {
    if (!engine || !viewport) return false;
    __try {
        if (updateGamma) engine->DisplayGamma = gamma;
        auto* pViewMode = reinterpret_cast<volatile std::int32_t*>(
            reinterpret_cast<std::uintptr_t>(viewport) + 0xB0u);
        *pViewMode = index;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SnapshotGameViewport(
    SDK::UGameViewportClient* viewport,
    std::vector<std::uint8_t>* bytes) noexcept {
    if (!viewport || !bytes) return false;
    __try {
        bytes->resize(sizeof(SDK::UGameViewportClient));
        std::memcpy(bytes->data(), viewport, bytes->size());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        bytes->clear();
        return false;
    }
}

bool ReadGameViewportViewMode(
    SDK::UGameViewportClient* viewport,
    std::size_t offset,
    std::int32_t* value) noexcept {
    if (!viewport || !value ||
        offset + sizeof(std::int32_t) > sizeof(SDK::UGameViewportClient)) {
        return false;
    }
    __try {
        std::memcpy(
            value,
            reinterpret_cast<const std::uint8_t*>(viewport) + offset,
            sizeof(*value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteGameViewportViewMode(
    SDK::UGameViewportClient* viewport,
    std::size_t offset,
    std::int32_t value) noexcept {
    if (!viewport ||
        offset + sizeof(std::int32_t) > sizeof(SDK::UGameViewportClient)) {
        return false;
    }
    __try {
        std::memcpy(
            reinterpret_cast<std::uint8_t*>(viewport) + offset,
            &value,
            sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

enum class SelectedViewModeRoute : int {
    Unknown = 0,
    PlayerConsole = 1,
    SpecificPlayerExec = 2,
    WorldExec = 3,
};

bool IsEngineViewModeStorageValue(std::int32_t value) noexcept {
    // GameViewportClient.h stores ViewModeIndex as int32 even though reflected
    // EViewModeIndex properties are dumped as uint8. HandleNextViewModeCommand
    // increments every integer slot and wraps at VMI_Max, including unnamed
    // slots between the public enum values.
    return value >= 0 && value < kEngineViewModeMax;
}

std::int32_t NextEngineViewModeStorageValue(std::int32_t value) noexcept {
    if (!IsEngineViewModeStorageValue(value)) return -1;
    const std::int32_t next = value + 1;
    return next >= kEngineViewModeMax ? 0 : next;
}

bool SendSelectedViewModeCommand(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    SelectedViewModeRoute route,
    const char* command) {
    if (!world || !controller || !command || !*command) return false;
    const SDK::FString text = FStringFromUtf8(command);
    switch (route) {
        case SelectedViewModeRoute::PlayerConsole:
            controller->SendToConsole(text);
            return true;
        case SelectedViewModeRoute::SpecificPlayerExec:
            SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
                world, text, controller);
            return true;
        case SelectedViewModeRoute::WorldExec:
            SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
                world, text, nullptr);
            return true;
        default:
            return false;
    }
}

std::int32_t SnapshotViewModeInt32At(
    const std::vector<std::uint8_t>& bytes,
    std::size_t offset) noexcept {
    if (offset + sizeof(std::int32_t) > bytes.size()) return -1;
    std::int32_t value = -1;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool DiscoverViewportViewModeField(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    SDK::UGameViewportClient* viewport,
    std::string* error) {
    if (!world || !controller || !viewport) {
        if (error) *error = "game_viewport_not_ready";
        return false;
    }
    if (gState.viewModeViewport == viewport &&
        gState.viewportViewModeOffset >= 0x38 &&
        gState.viewportViewModeOffset + sizeof(std::int32_t) <=
            sizeof(SDK::UGameViewportClient) &&
        gState.viewportViewModeCommandStep >=
            static_cast<int>(SelectedViewModeRoute::PlayerConsole) &&
        gState.viewportViewModeCommandStep <=
            static_cast<int>(SelectedViewModeRoute::WorldExec)) {
        std::int32_t current = -1;
        if (ReadGameViewportViewMode(
                viewport, gState.viewportViewModeOffset, &current) &&
            IsEngineViewModeStorageValue(current)) {
            return true;
        }
    }

    constexpr std::array<SelectedViewModeRoute, 3> kRoutes{{
        SelectedViewModeRoute::PlayerConsole,
        SelectedViewModeRoute::SpecificPlayerExec,
        SelectedViewModeRoute::WorldExec,
    }};

    for (SelectedViewModeRoute route : kRoutes) {
        std::vector<std::uint8_t> before;
        std::vector<std::uint8_t> next1;
        std::vector<std::uint8_t> next2;
        std::vector<std::uint8_t> back1;
        std::vector<std::uint8_t> restored;
        if (!SnapshotGameViewport(viewport, &before)) continue;

        // Probe only the already-working NEXT/PREV engine handlers. UE4.27's
        // source changes int32 ViewModeIndex by +1/+1/-1/-1 and calls
        // ApplyViewMode after every command. The reversible int32 fingerprint
        // identifies both the real field and the Exec route without hard-coded
        // game addresses.
        if (!SendSelectedViewModeCommand(
                world, controller, route, "NEXTVIEWMODE") ||
            !SnapshotGameViewport(viewport, &next1) ||
            !SendSelectedViewModeCommand(
                world, controller, route, "NEXTVIEWMODE") ||
            !SnapshotGameViewport(viewport, &next2) ||
            !SendSelectedViewModeCommand(
                world, controller, route, "PREVVIEWMODE") ||
            !SnapshotGameViewport(viewport, &back1) ||
            !SendSelectedViewModeCommand(
                world, controller, route, "PREVVIEWMODE") ||
            !SnapshotGameViewport(viewport, &restored)) {
            continue;
        }

        std::vector<std::size_t> candidates;
        std::size_t offset = (0x38u + alignof(std::int32_t) - 1u) &
            ~(alignof(std::int32_t) - 1u);
        for (; offset + sizeof(std::int32_t) <= before.size();
             offset += alignof(std::int32_t)) {
            const std::int32_t a = SnapshotViewModeInt32At(before, offset);
            const std::int32_t b = SnapshotViewModeInt32At(next1, offset);
            const std::int32_t c = SnapshotViewModeInt32At(next2, offset);
            const std::int32_t d = SnapshotViewModeInt32At(back1, offset);
            const std::int32_t e = SnapshotViewModeInt32At(restored, offset);
            if (!IsEngineViewModeStorageValue(a) ||
                b != NextEngineViewModeStorageValue(a) ||
                c != NextEngineViewModeStorageValue(b) ||
                d != b || e != a) {
                continue;
            }
            candidates.push_back(offset);
        }

        if (candidates.size() == 1) {
            gState.viewModeViewport = viewport;
            gState.viewportViewModeOffset = candidates.front();
            gState.viewportViewModeCommandStep = static_cast<int>(route);
            LogInfo(
                "Discovered UE4.27 int32 UGameViewportClient::ViewModeIndex at +0x%zX using route %d.",
                candidates.front(), static_cast<int>(route));
            if (error) error->clear();
            return true;
        }
        if (!candidates.empty()) {
            LogWarning(
                "Selected view-mode route %d produced %zu reversible int32 candidates; trying next route.",
                static_cast<int>(route), candidates.size());
        }
    }

    if (error) *error = "viewport_view_mode_int32_or_route_not_found";
    return false;
}

bool ApplySelectedViewModeThroughEngineNext(
    SDK::UWorld* world,
    SDK::APlayerController* controller,
    SDK::UGameViewportClient* viewport,
    SelectedViewModeRoute route,
    std::size_t viewModeOffset,
    std::int32_t wanted,
    std::int32_t* appliedOut = nullptr) {
    if (!IsEngineViewModeStorageValue(wanted)) return false;
    const std::int32_t predecessor = wanted == 0
        ? kEngineViewModeMax - 1
        : wanted - 1;
    if (!WriteGameViewportViewMode(viewport, viewModeOffset, predecessor) ||
        !SendSelectedViewModeCommand(
            world, controller, route, "NEXTVIEWMODE")) {
        return false;
    }
    std::int32_t applied = -1;
    if (!ReadGameViewportViewMode(viewport, viewModeOffset, &applied)) {
        return false;
    }
    if (appliedOut) *appliedOut = applied;
    return applied == wanted;
}

bool ForceShippingViewMode(
    SDK::UWorld* world,
    const std::string& requestedMode,
    std::string* error,
    int requestedIndex = -1,
    bool updateGamma = false,
    float gamma = 0.0f) {
    const ViewModeEntry* target = nullptr;
    std::int32_t modeIndex = -1;
    if (requestedIndex >= 0) {
        // Match the native implementation supplied for V5: every index at or
        // above 30 becomes the UE4 unknown sentinel 255.
        modeIndex = requestedIndex >= 30 ? 255 : requestedIndex;
        if (requestedIndex < 30) {
            // The supplied native code permits index 29 even though the
            // public name table ends at 28. Keep that value writable and
            // report it as the engine's max/sentinel entry below.
            if (requestedIndex < 0 || requestedIndex > 29) {
                if (error) *error = "unsupported_view_mode_index: " +
                    std::to_string(requestedIndex);
                return false;
            }
            if (requestedIndex < static_cast<int>(kViewModes.size())) {
                target = &kViewModes[static_cast<std::size_t>(requestedIndex)];
            }
        }
    } else {
        target = FindViewModeEntry(requestedMode);
        if (target) modeIndex = target->index;
    }
    if (modeIndex < 0) {
        if (error) *error = "unsupported_view_mode: " + requestedMode;
        return false;
    }
    if (!world) {
        if (error) *error = "active_game_world_not_ready";
        return false;
    }
    SDK::UEngine* engine = SDK::UEngine::GetEngine();
    SDK::UGameViewportClient* viewport = engine ? engine->GameViewport : nullptr;
    if (!engine || !viewport) {
        if (error) *error = !engine
            ? "engine_not_found"
            : "game_viewport_not_found";
        return false;
    }

    if (!WriteFixedViewportViewMode(
            engine, viewport, updateGamma, gamma, modeIndex)) {
        if (error) *error = "viewport_view_mode_write_failed";
        return false;
    }

    const std::string appliedName = target
        ? target->engineToken
        : (modeIndex == 29 ? std::string("VMI_Max")
                           : std::string("VMI_Unknown"));
    gState.viewMode = appliedName;
    LogInfo("Applied view mode %s (index=%d) through UGameViewportClient +0xB0.",
        appliedName.c_str(), static_cast<int>(modeIndex));
    if (error) error->clear();
    return true;
}


struct MapObjectRef final {
    enum class Kind : std::uint8_t {
        PersistentLevel,
        StreamingLevel,
        DirectLevel,
    };

    Kind kind = Kind::PersistentLevel;
    std::string id;
    std::string label;
    SDK::ULevel* level = nullptr;
    SDK::ULevelStreaming* streaming = nullptr;
    SDK::FTransform transform{};
};

SDK::FTransform IdentityMapTransform() noexcept {
    SDK::FTransform value{};
    value.Rotation.X = 0.0f;
    value.Rotation.Y = 0.0f;
    value.Rotation.Z = 0.0f;
    value.Rotation.W = 1.0f;
    value.Translation = SDK::FVector{0.0f, 0.0f, 0.0f};
    value.Scale3D = SDK::FVector{1.0f, 1.0f, 1.0f};
    return value;
}


SDK::UObject* OutermostMapObject(SDK::UObject* object) noexcept {
    if (!object) return nullptr;
    for (int depth = 0; depth < 8 && object->Outer; ++depth) {
        object = object->Outer;
    }
    return object;
}

SDK::FName MapPackageFName(SDK::ULevel* level) noexcept {
    SDK::UObject* package = OutermostMapObject(level);
    return package ? package->Name : SDK::FName{};
}

std::string MapPackagePath(SDK::ULevel* level) {
    SDK::UObject* package = OutermostMapObject(level);
    if (!package) return {};
    const std::string raw = package->Name.GetRawString();
    if (!raw.empty()) return raw;

    // Fallback for unusual package-name SDK builds. A ULevel full name is
    // normally "Level /Game/Maps/X.X:PersistentLevel".
    const std::string full = level ? level->GetFullName() : std::string{};
    const std::size_t space = full.find(' ');
    const std::size_t dot = full.find('.', space == std::string::npos ? 0 : space + 1);
    if (space != std::string::npos && dot != std::string::npos && dot > space + 1) {
        return full.substr(space + 1, dot - space - 1);
    }
    return {};
}

bool IsIdentityMapScale(const SDK::FTransform& transform) noexcept {
    constexpr float kTolerance = 0.0001f;
    return std::fabs(transform.Scale3D.X - 1.0f) <= kTolerance &&
        std::fabs(transform.Scale3D.Y - 1.0f) <= kTolerance &&
        std::fabs(transform.Scale3D.Z - 1.0f) <= kTolerance;
}

const char* FakePersistentMapPhaseText(FakePersistentMapPhase phase) noexcept {
    switch (phase) {
    case FakePersistentMapPhase::Idle: return "空闲";
    case FakePersistentMapPhase::Preparing: return "正在准备MapChange";
    case FakePersistentMapPhase::WaitingReady: return "等待地图异步加载";
    case FakePersistentMapPhase::Committing: return "正在提交Fake Persistent Map";
    case FakePersistentMapPhase::Active: return "Fake Persistent Map已激活";
    case FakePersistentMapPhase::Failed: return "地图变换失败";
    }
    return "未知";
}

void ResetFakePersistentMapTransformState() noexcept {
    map_change_transform::Disarm();
    gState.fakePersistentMapTransform = {};
    gState.fakePersistentMapTransform.desiredTransform = IdentityMapTransform();
    gState.fakePersistentMapTransform.appliedTransform = IdentityMapTransform();
}

bool MapPackageMatches(
    SDK::ULevel* level,
    const SDK::FName& packageName) noexcept {
    if (!level) return false;
    return MapPackageFName(level) == packageName;
}

SDK::ULevelStreamingPersistent* FindFakePersistentStreaming(
    SDK::UWorld* world,
    const SDK::FName& packageName) noexcept {
    if (!world) return nullptr;
    const int count = std::clamp(world->StreamingLevels.Num(), 0, 4096);
    for (int index = 0; index < count; ++index) {
        if (!world->StreamingLevels.IsValidIndex(index)) continue;
        SDK::ULevelStreaming* base = world->StreamingLevels[index];
        if (!base || base->IsDefaultObject() ||
            !base->IsA(SDK::ULevelStreamingPersistent::StaticClass())) {
            continue;
        }
        auto* persistent = static_cast<SDK::ULevelStreamingPersistent*>(base);
        if (persistent->PackageNameToLoad == packageName ||
            (persistent->LoadedLevel &&
             MapPackageMatches(persistent->LoadedLevel, packageName))) {
            return persistent;
        }
        // GetWorldAssetPackageFName is a native UFUNCTION and remains a useful
        // fallback when PackageNameToLoad is NAME_None.
        const SDK::FName worldAssetName = persistent->GetWorldAssetPackageFName();
        if (worldAssetName == packageName) return persistent;
    }
    return nullptr;
}

bool HasPreparedMapLevelCandidate(
    SDK::ULevel* originalPersistent,
    const SDK::FName& packageName) noexcept {
    if (!SDK::UObject::GObjects) return false;
    const int count = std::clamp(SDK::UObject::GObjects->Num(), 0, 2000000);
    for (int index = 0; index < count; ++index) {
        SDK::UObject* object = SDK::UObject::GObjects->GetByIndex(index);
        if (!object || object == originalPersistent || object->IsDefaultObject() ||
            !object->IsA(SDK::ULevel::StaticClass())) {
            continue;
        }
        auto* level = static_cast<SDK::ULevel*>(object);
        if (MapPackageMatches(level, packageName)) return true;
    }
    return false;
}

std::vector<SDK::APlayerController*> MapChangeControllers(SDK::UWorld* world) {
    std::vector<SDK::APlayerController*> controllers = V3PlayerControllers(world);
    if (controllers.empty()) {
        if (SDK::APlayerController* local =
                SDK::UGameplayStatics::GetPlayerController(world, 0)) {
            controllers.push_back(local);
        }
    }
    return controllers;
}

int SendClientPrepareMapChange(
    SDK::UWorld* world,
    const SDK::FName& packageName) {
    int sent = 0;
    TrustedInternalRpcScope trustedRpc;
    for (SDK::APlayerController* controller : MapChangeControllers(world)) {
        if (!controller) continue;
        controller->ClientPrepareMapChange(packageName, true, true);
        ++sent;
    }
    return sent;
}

int SendClientCommitMapChange(SDK::UWorld* world) {
    int sent = 0;
    TrustedInternalRpcScope trustedRpc;
    for (SDK::APlayerController* controller : MapChangeControllers(world)) {
        if (!controller) continue;
        controller->ClientCommitMapChange();
        ++sent;
    }
    return sent;
}

void CancelClientPendingMapChange(SDK::UWorld* world) noexcept {
    if (!world) return;
    TrustedInternalRpcScope trustedRpc;
    for (SDK::APlayerController* controller : MapChangeControllers(world)) {
        if (controller) controller->ClientCancelPendingMapChange();
    }
}

bool BeginFakePersistentMapTransform(
    SDK::UWorld* world,
    FakePersistentMapTransformState* state) {
    if (!world || !state || !world->PersistentLevel) return false;
    if (!SDK::UKismetSystemLibrary::IsServer(world)) {
        state->error = "map_transform_fake_persistent_requires_host";
        state->phase = FakePersistentMapPhase::Failed;
        return false;
    }

    state->world = world;
    state->sourcePersistent = world->PersistentLevel;
    state->targetPackage = MapPackagePath(world->PersistentLevel);
    state->targetPackageName = MapPackageFName(world->PersistentLevel);
    state->fakeStreaming = nullptr;
    state->fakeLoadedLevel = nullptr;
    state->addToWorldIntercepted = false;
    state->preVisibilityInjectionObserved = false;
    state->vanillaMapChangeRpcSent = false;
    state->prepareControllerCount = 0;
    state->commitControllerCount = 0;
    state->lastCommitAttemptAt = 0.0;
    state->phaseStartedAt = MonotonicSeconds();
    state->error.clear();

    if (state->targetPackage.empty() || state->targetPackageName.ComparisonIndex == 0) {
        state->error = "map_transform_map_package_not_found";
        state->phase = FakePersistentMapPhase::Failed;
        return false;
    }
    if (!IsIdentityMapScale(state->desiredTransform)) {
        state->error = "map_transform_fake_persistent_scale_not_supported";
        state->phase = FakePersistentMapPhase::Failed;
        return false;
    }

    std::string hookError;
    if (!map_change_transform::EnsureAddToWorldHook(&hookError)) {
        state->error = hookError.empty()
            ? "map_transform_add_to_world_hook_unavailable"
            : hookError;
        state->phase = FakePersistentMapPhase::Failed;
        return false;
    }
    state->addToWorldHookInstalled = true;
    map_change_transform::Arm(
        world, state->targetPackageName, state->desiredTransform,
        state->requestedRevision);

    state->phase = FakePersistentMapPhase::Preparing;
    state->prepareControllerCount =
        SendClientPrepareMapChange(world, state->targetPackageName);
    state->vanillaMapChangeRpcSent = state->prepareControllerCount > 0;
    if (state->prepareControllerCount <= 0) {
        state->error = "map_transform_no_player_controller_for_mapchange";
        state->phase = FakePersistentMapPhase::Failed;
        map_change_transform::Disarm();
        return false;
    }
    state->phase = FakePersistentMapPhase::WaitingReady;
    state->phaseStartedAt = MonotonicSeconds();
    return true;
}

void FailFakePersistentMapTransform(
    SDK::UWorld* world,
    FakePersistentMapTransformState* state,
    const char* error) noexcept {
    if (!state) return;
    if (world) CancelClientPendingMapChange(world);
    map_change_transform::Disarm();
    state->error = error ? error : "map_transform_fake_persistent_failed";
    state->phase = FakePersistentMapPhase::Failed;
}

void TickFakePersistentMapTransform(
    SDK::UWorld* world,
    double nowSeconds) {
    FakePersistentMapTransformState& state = gState.fakePersistentMapTransform;
    if (state.phase == FakePersistentMapPhase::Idle ||
        state.phase == FakePersistentMapPhase::Failed) {
        return;
    }
    if (!world || state.world != world || !world->PersistentLevel) {
        FailFakePersistentMapTransform(
            world, &state, "map_transform_world_changed_during_mapchange");
        return;
    }

    if (state.phase == FakePersistentMapPhase::WaitingReady) {
        const double elapsed = nowSeconds - state.phaseStartedAt;
        // UWorld::IsMapChangeReady is non-UFUNCTION and unavailable to the
        // generated external SDK. Probe the async-loaded ULevel directly; for
        // builds where the package loader reuses objects, retain a conservative
        // 2.5 s fallback before issuing the reliable ClientCommitMapChange.
        const bool preparedObjectVisible =
            elapsed >= 0.15 && HasPreparedMapLevelCandidate(
                state.sourcePersistent, state.targetPackageName);
        if (!preparedObjectVisible && elapsed < 2.5) return;

        state.phase = FakePersistentMapPhase::Committing;
        state.phaseStartedAt = nowSeconds;
        state.lastCommitAttemptAt = nowSeconds;
        state.commitControllerCount = SendClientCommitMapChange(world);
        if (state.commitControllerCount <= 0) {
            FailFakePersistentMapTransform(
                world, &state, "map_transform_commit_no_player_controller");
        }
        return;
    }

    if (state.phase == FakePersistentMapPhase::Committing) {
        SDK::ULevelStreamingPersistent* fake =
            FindFakePersistentStreaming(world, state.targetPackageName);
        if (fake) {
            state.fakeStreaming = fake;
            state.fakeLoadedLevel = fake->LoadedLevel;
            const bool alreadyVisible = fake->LoadedLevel &&
                fake->LoadedLevel->bIsVisible;
            // This write is not the primary transform mechanism. The native
            // AddToWorld detour owns first-placement injection. It does,
            // however, make the resulting FakePersistent object's public
            // LevelTransform agree with the requested map transform.
            fake->LevelTransform = state.desiredTransform;
            if (!alreadyVisible) state.preVisibilityInjectionObserved = true;
        }

        state.addToWorldIntercepted =
            map_change_transform::WasIntercepted(state.requestedRevision);
        if (state.fakeStreaming && state.addToWorldIntercepted) {
            state.appliedTransform = state.desiredTransform;
            state.activeRevision = state.requestedRevision;
            state.phase = FakePersistentMapPhase::Active;
            state.phaseStartedAt = nowSeconds;
            gState.persistentMapTransform = state.appliedTransform;
            gState.persistentMapTransformInitialized = true;
            map_change_transform::Disarm();
            return;
        }

        const double elapsed = nowSeconds - state.phaseStartedAt;
        if (elapsed >= 12.0) {
            FailFakePersistentMapTransform(
                world, &state,
                state.addToWorldIntercepted
                    ? "map_transform_fake_persistent_not_created"
                    : "map_transform_add_to_world_not_intercepted");
            return;
        }
        // Commit before async load readiness normally becomes a no-op. Retry at
        // a low cadence rather than blocking the game thread or spamming RPCs.
        if (nowSeconds - state.lastCommitAttemptAt >= 1.25) {
            state.lastCommitAttemptAt = nowSeconds;
            state.commitControllerCount = SendClientCommitMapChange(world);
        }
        return;
    }

    if (state.phase == FakePersistentMapPhase::Active &&
        state.activeRevision < state.requestedRevision) {
        // Coalesce edits made while a previous prepare/commit was in flight.
        // Only the newest absolute transform is re-instanced.
        (void)BeginFakePersistentMapTransform(world, &state);
    }
}

GameTaskResult RequestFakePersistentMapTransform(
    SDK::UWorld* world,
    const SDK::FTransform& requestedTransform) {
    FakePersistentMapTransformState& state = gState.fakePersistentMapTransform;
    if (!IsIdentityMapScale(requestedTransform)) {
        return Fail("map_transform_fake_persistent_scale_not_supported");
    }

    state.desiredTransform = requestedTransform;
    ++state.requestedRevision;
    if (state.requestedRevision == 0) ++state.requestedRevision;

    const bool busy = state.phase == FakePersistentMapPhase::Preparing ||
        state.phase == FakePersistentMapPhase::WaitingReady ||
        state.phase == FakePersistentMapPhase::Committing;
    if (!busy) {
        if (!BeginFakePersistentMapTransform(world, &state)) {
            return Fail(state.error.empty()
                ? "map_transform_fake_persistent_start_failed"
                : state.error);
        }
    }

    std::ostringstream data;
    data << "\"map_transform_state\":\""
         << JsonEscape(FakePersistentMapPhaseText(state.phase)) << "\""
         << ",\"map_transform_revision\":" << state.requestedRevision
         << ",\"map_transform_queued\":" << (busy ? "true" : "false")
         << ",\"map_transform_target_package\":\""
         << JsonEscape(state.targetPackage) << "\"";
    return Ok(data.str());
}

bool IsFiniteMapTransform(const SDK::FTransform& value) noexcept {
    return std::isfinite(value.Rotation.X) &&
        std::isfinite(value.Rotation.Y) &&
        std::isfinite(value.Rotation.Z) &&
        std::isfinite(value.Rotation.W) &&
        std::isfinite(value.Translation.X) &&
        std::isfinite(value.Translation.Y) &&
        std::isfinite(value.Translation.Z) &&
        std::isfinite(value.Scale3D.X) &&
        std::isfinite(value.Scale3D.Y) &&
        std::isfinite(value.Scale3D.Z);
}

SDK::FQuat NormalizeMapQuat(SDK::FQuat q) noexcept {
    const double magSq =
        static_cast<double>(q.X) * q.X +
        static_cast<double>(q.Y) * q.Y +
        static_cast<double>(q.Z) * q.Z +
        static_cast<double>(q.W) * q.W;
    if (!std::isfinite(magSq) || magSq < 1.0e-12) {
        return SDK::FQuat{0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float inv = static_cast<float>(1.0 / std::sqrt(magSq));
    q.X *= inv;
    q.Y *= inv;
    q.Z *= inv;
    q.W *= inv;
    return q;
}

SDK::FQuat MultiplyMapQuat(
    const SDK::FQuat& a,
    const SDK::FQuat& b) noexcept {
    return NormalizeMapQuat(SDK::FQuat{
        a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
        a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
        a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
        a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z,
    });
}

SDK::FQuat RotatorToMapQuat(const SDK::FRotator& r) noexcept {
    // UE4 FRotator::Quaternion convention (Pitch/Yaw/Roll in degrees).
    constexpr double kHalfDegToRad =
        3.1415926535897932384626433832795 / 360.0;
    const double pitch = static_cast<double>(r.Pitch) * kHalfDegToRad;
    const double yaw = static_cast<double>(r.Yaw) * kHalfDegToRad;
    const double roll = static_cast<double>(r.Roll) * kHalfDegToRad;
    const double sp = std::sin(pitch);
    const double cp = std::cos(pitch);
    const double sy = std::sin(yaw);
    const double cy = std::cos(yaw);
    const double sr = std::sin(roll);
    const double cr = std::cos(roll);
    return NormalizeMapQuat(SDK::FQuat{
        static_cast<float>(cr * sp * sy - sr * cp * cy),
        static_cast<float>(-cr * sp * cy - sr * cp * sy),
        static_cast<float>(cr * cp * sy - sr * sp * cy),
        static_cast<float>(cr * cp * cy + sr * sp * sy),
    });
}

SDK::FVector RotateMapVector(
    const SDK::FQuat& rawQ,
    const SDK::FVector& v) noexcept {
    const SDK::FQuat q = NormalizeMapQuat(rawQ);
    // Equivalent to UE FQuat::RotateVector without a ProcessEvent call.
    const SDK::FVector qv{q.X, q.Y, q.Z};
    const SDK::FVector t{
        2.0f * (qv.Y * v.Z - qv.Z * v.Y),
        2.0f * (qv.Z * v.X - qv.X * v.Z),
        2.0f * (qv.X * v.Y - qv.Y * v.X),
    };
    return SDK::FVector{
        v.X + q.W * t.X + (qv.Y * t.Z - qv.Z * t.Y),
        v.Y + q.W * t.Y + (qv.Z * t.X - qv.X * t.Z),
        v.Z + q.W * t.Z + (qv.X * t.Y - qv.Y * t.X),
    };
}

SDK::FVector TransformMapPosition(
    const SDK::FTransform& transform,
    const SDK::FVector& position) noexcept {
    const SDK::FVector scaled{
        position.X * transform.Scale3D.X,
        position.Y * transform.Scale3D.Y,
        position.Z * transform.Scale3D.Z,
    };
    const SDK::FVector rotated =
        RotateMapVector(transform.Rotation, scaled);
    return SDK::FVector{
        rotated.X + transform.Translation.X,
        rotated.Y + transform.Translation.Y,
        rotated.Z + transform.Translation.Z,
    };
}

bool LevelIsAddedToWorld(
    SDK::UWorld* world,
    SDK::ULevel* level) noexcept {
    if (!world || !level || level->OwningWorld != world) return false;
    const int count = std::clamp(world->Levels.Num(), 0, 4096);
    for (int i = 0; i < count; ++i) {
        if (world->Levels.IsValidIndex(i) && world->Levels[i] == level) {
            return true;
        }
    }
    return false;
}

void EnsureMapTransformWorldState(SDK::UWorld* world) {
    if (!world) return;
    if (gState.mapTransformWorld == world &&
        gState.mapTransformPersistentLevel == world->PersistentLevel) {
        return;
    }
    gState.mapTransformWorld = world;
    gState.mapTransformPersistentLevel = world->PersistentLevel;
    gState.mapResizerTransform = {};
    gState.mapResizerTransform.world = world;
    gState.mapResizerTransform.persistentLevel = world->PersistentLevel;
    gState.mapResizerTransform.scale = SDK::FVector{1.0f, 1.0f, 1.0f};
    gState.mapResizerTransform.pivotMode = "map_center";
    gState.mapResizerTransform.status = "idle";

    // Reset the obsolete FakePersistent state too so an in-flight legacy map
    // operation can never survive travel into the next map.
    gState.selectedMapObjectId = "persistent";
    gState.persistentMapTransform = IdentityMapTransform();
    gState.persistentMapTransformInitialized = true;
    ResetFakePersistentMapTransformState();
    gState.fakePersistentMapTransform.world = world;
    gState.fakePersistentMapTransform.sourcePersistent = world->PersistentLevel;
    gState.directLevelTransforms.clear();
    gState.mapLevelTransformSnapshots.clear();
    gState.touchedMapTransformIds.clear();
    gState.lastMapTransformReplicationMaintenanceAt = 0.0;
}

SDK::FTransform DirectLevelTransformFor(SDK::ULevel* level) {
    if (!level) return IdentityMapTransform();
    const auto it = gState.directLevelTransforms.find(level->Index);
    return it == gState.directLevelTransforms.end()
        ? IdentityMapTransform()
        : it->second;
}

std::vector<MapObjectRef> CollectMapObjects(SDK::UWorld* world) {
    std::vector<MapObjectRef> result;
    if (!world) return result;
    EnsureMapTransformWorldState(world);

    if (!gState.persistentMapTransformInitialized) {
        gState.persistentMapTransform = IdentityMapTransform();
        gState.persistentMapTransformInitialized = true;
    }

    std::unordered_set<SDK::ULevel*> representedLevels;
    if (world->PersistentLevel &&
        world->PersistentLevel->OwningWorld == world) {
        MapObjectRef entry;
        entry.kind = MapObjectRef::Kind::PersistentLevel;
        entry.id = "persistent";
        entry.label = "PersistentLevel | " + world->PersistentLevel->GetName();
        entry.level = world->PersistentLevel;
        entry.transform = gState.persistentMapTransform;
        representedLevels.insert(entry.level);
        result.push_back(std::move(entry));
    }

    const int streamingCount =
        std::clamp(world->StreamingLevels.Num(), 0, 4096);
    for (int index = 0; index < streamingCount; ++index) {
        if (!world->StreamingLevels.IsValidIndex(index)) continue;
        SDK::ULevelStreaming* streaming = world->StreamingLevels[index];
        if (!streaming || streaming->IsDefaultObject()) continue;

        MapObjectRef entry;
        entry.kind = MapObjectRef::Kind::StreamingLevel;
        entry.id = "streaming:" + std::to_string(streaming->Index);
        entry.streaming = streaming;
        entry.level = streaming->LoadedLevel;
        entry.transform = streaming->LevelTransform;
        if (streaming->IsA(SDK::ULevelStreamingPersistent::StaticClass())) {
            entry.label = "FakePersistentMap | " + streaming->GetName();
        } else {
            entry.label = "ULevelStreaming | " + streaming->GetName();
        }
        if (entry.level && entry.level->OwningWorld == world) {
            entry.label += " -> " + entry.level->GetName();
            representedLevels.insert(entry.level);
        }
        result.push_back(std::move(entry));
    }

    // UWorld::Levels can contain a runtime-added ULevel that has no surviving
    // ULevelStreaming owner. Keep it selectable as a map-level object instead
    // of falling back to an arbitrary world Actor query.
    const int levelCount = std::clamp(world->Levels.Num(), 0, 4096);
    for (int index = 0; index < levelCount; ++index) {
        if (!world->Levels.IsValidIndex(index)) continue;
        SDK::ULevel* level = world->Levels[index];
        if (!level || level->OwningWorld != world ||
            representedLevels.contains(level)) {
            continue;
        }
        MapObjectRef entry;
        entry.kind = MapObjectRef::Kind::DirectLevel;
        entry.id = "level:" + std::to_string(level->Index);
        entry.label = "ULevel | " + level->GetName();
        entry.level = level;
        entry.transform = DirectLevelTransformFor(level);
        result.push_back(std::move(entry));
    }

    return result;
}

MapObjectRef* FindSelectedMapObject(
    std::vector<MapObjectRef>* entries,
    const std::string& requestedId) {
    if (!entries || entries->empty()) return nullptr;
    const std::string wanted = requestedId.empty()
        ? gState.selectedMapObjectId
        : requestedId;
    for (MapObjectRef& entry : *entries) {
        if (entry.id == wanted) return &entry;
    }
    return &entries->front();
}

struct LevelTransformApplyStats final {
    int actors = 0;
    int modelComponents = 0;
    int networkActors = 0;
    int networkComponents = 0;
    int skippedRuntimeActors = 0;
    int vanillaUnsupportedModelComponents = 0;
    bool vanillaNetworkActive = false;
};

// The previous RootComponent snapshot/Actor replication map-transform path was
// removed on 2026-08-12. PersistentLevel transforms are now MapChange +
// FakePersistentMap operations, matching UE's map-level lifecycle instead of
// simulating a Map transform by iterating Actors.

constexpr double kMapResizerAnimationIntervalSeconds = 0.033;
constexpr double kMapResizerAttachmentSyncDelaySeconds = 1.0;
constexpr double kMapResizerRefreshIntervalSeconds = 10.0;

bool IsMapResizerUsableActor(SDK::AActor* actor, SDK::UWorld* world) noexcept {
    return native::IsLiveActor(actor, world) && !actor->IsActorBeingDestroyed();
}

int MapResizerAttachmentDepth(SDK::AActor* actor) noexcept {
    int depth = 0;
    SDK::AActor* parent = actor ? actor->GetAttachParentActor() : nullptr;
    while (parent && depth < 32) {
        ++depth;
        parent = parent->GetAttachParentActor();
    }
    return depth;
}

bool ShouldExcludeMapResizerActor(SDK::AActor* actor, bool ignorePlayer) noexcept {
    if (!actor) return true;
    return actor->IsA(SDK::AInfo::StaticClass()) ||
        actor->IsA(SDK::AController::StaticClass()) ||
        actor->IsA(SDK::AHUD::StaticClass()) ||
        actor->IsA(SDK::ACameraActor::StaticClass()) ||
        actor->IsA(SDK::APlayerCameraManager::StaticClass()) ||
        actor->IsA(SDK::ALevelScriptActor::StaticClass()) ||
        actor->IsA(SDK::ASkyLight::StaticClass()) ||
        actor->IsA(SDK::AAtmosphericFog::StaticClass()) ||
        actor->IsA(SDK::AExponentialHeightFog::StaticClass()) ||
        actor->IsA(SDK::ADirectionalLight::StaticClass()) ||
        (actor->IsA(SDK::ACharacter::StaticClass()) &&
            !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) ||
        (ignorePlayer && actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass()));
}

bool IsMapResizerWorldCenterCandidate(SDK::AActor* actor, SDK::UWorld* world) noexcept {
    if (!IsMapResizerUsableActor(actor, world) ||
        ShouldExcludeMapResizerActor(actor, true)) {
        return false;
    }
    SDK::USceneComponent* root = actor->K2_GetRootComponent();
    return root && root->GetAttachParent() == nullptr;
}

SDK::FVector CalculateMapResizerWorldCenter(
    SDK::UWorld* world,
    const std::vector<SDK::AActor*>& actors,
    const SDK::FVector& fallback) noexcept {
    const float highest = std::numeric_limits<float>::max();
    const float lowest = std::numeric_limits<float>::lowest();
    SDK::FVector minLocation{highest, highest, highest};
    SDK::FVector maxLocation{lowest, lowest, lowest};
    bool hasValidLocation = false;
    for (SDK::AActor* actor : actors) {
        if (!IsMapResizerWorldCenterCandidate(actor, world)) continue;
        const SDK::FVector location = actor->K2_GetActorLocation();
        if (!std::isfinite(location.X) || !std::isfinite(location.Y) ||
            !std::isfinite(location.Z)) {
            continue;
        }
        minLocation.X = std::min(minLocation.X, location.X);
        minLocation.Y = std::min(minLocation.Y, location.Y);
        minLocation.Z = std::min(minLocation.Z, location.Z);
        maxLocation.X = std::max(maxLocation.X, location.X);
        maxLocation.Y = std::max(maxLocation.Y, location.Y);
        maxLocation.Z = std::max(maxLocation.Z, location.Z);
        hasValidLocation = true;
    }
    if (!hasValidLocation) return fallback;
    return SDK::FVector{
        minLocation.X + (maxLocation.X - minLocation.X) * 0.5f,
        minLocation.Y + (maxLocation.Y - minLocation.Y) * 0.5f,
        minLocation.Z + (maxLocation.Z - minLocation.Z) * 0.5f};
}

SDK::FVector ResolveMapResizerPivot(
    const MapResizerRuntimeState& state,
    const SDK::FVector& calculatedCenter) noexcept {
    if (state.pivotMode == "world_origin") return SDK::FVector{};
    if (state.pivotMode == "custom") return state.customPivot;
    return calculatedCenter;
}

bool SpawnMapResizerAnchor(SDK::UWorld* world) {
    auto& state = gState.mapResizerTransform;
    if (!world) return false;
    SDK::AActor* anchor = native::SpawnActor(
        world,
        "/BlockoutToolsPlugin/Blueprints/Blockout_Sphere.Blockout_Sphere_C",
        state.worldCenter,
        SDK::FRotator{},
        SDK::FVector{1.0f, 1.0f, 1.0f});
    if (!IsMapResizerUsableActor(anchor, world)) {
        state.lastError = "map_transform_anchor_spawn_failed";
        return false;
    }
    anchor->SetReplicates(true);
    anchor->bAlwaysRelevant = true;
    anchor->NetUpdateFrequency = 30.0f;
    anchor->MinNetUpdateFrequency = 15.0f;
    if (SDK::USceneComponent* root = anchor->K2_GetRootComponent()) {
        root->SetMobility(SDK::EComponentMobility::Movable);
        root->SetIsReplicated(true);
    }
    anchor->SetReplicateMovement(true);
    anchor->ForceNetUpdate();
    state.anchorActor = anchor;
    state.lastAnimationAt = 0.0;
    return true;
}

bool ResetMapResizerAnchorTransform(SDK::UWorld* world) noexcept {
    auto& state = gState.mapResizerTransform;
    if (!IsMapResizerUsableActor(state.anchorActor, world)) return false;
    SDK::FHitResult hit{};
    const bool locationUpdated = state.anchorActor->K2_SetActorLocation(
        state.worldCenter, false, &hit, true);
    state.anchorActor->K2_SetActorRelativeRotation(
        SDK::FRotator{}, false, &hit, true);
    if (SDK::USceneComponent* root = state.anchorActor->K2_GetRootComponent()) {
        root->SetRelativeScale3D(SDK::FVector{1.0f, 1.0f, 1.0f});
    }
    return locationUpdated;
}

void ApplyMapResizerAnchorTransform(SDK::UWorld* world, bool replicate) noexcept {
    auto& state = gState.mapResizerTransform;
    if (!IsMapResizerUsableActor(state.anchorActor, world)) return;
    SDK::USceneComponent* root = state.anchorActor->K2_GetRootComponent();
    if (!root) return;
    root->SetRelativeScale3D(state.scale);
    SDK::FHitResult hit{};
    const SDK::FVector targetLocation{
        state.worldCenter.X + state.translation.X,
        state.worldCenter.Y + state.translation.Y,
        state.worldCenter.Z + state.translation.Z};
    // MapResizer.h defaults RelativeMode=true.  Because the anchor itself has
    // no parent, relative/world rotation are equivalent; retain the translated
    // anchor location from SEMOD's existing form while using the source logic.
    state.anchorActor->K2_SetActorLocationAndRotation(
        targetLocation, state.rotation, false, &hit, true);
    if (!replicate) return;
    root->SetIsReplicated(true);
    state.anchorActor->SetNetDormancy(SDK::ENetDormancy::DORM_Awake);
    state.anchorActor->FlushNetDormancy();
    state.anchorActor->ForceNetUpdate();
}

void RestoreMapResizerActorRuntimeState(
    SDK::UWorld* world,
    const MapResizerActorState& saved,
    bool detach) noexcept {
    SDK::AActor* actor = saved.actor;
    if (!IsMapResizerUsableActor(actor, world)) return;
    SDK::USceneComponent* root = actor->K2_GetRootComponent();
    if (!root) return;
    if (detach) {
        actor->K2_DetachFromActor(
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld);
    }
    root->SetAbsolute(
        saved.originalAbsoluteLocation,
        saved.originalAbsoluteRotation,
        saved.originalAbsoluteScale);
    root->SetMobility(saved.originalMobility);
    actor->SetActorTickEnabled(saved.originalTickEnabled);
    root->SetIsReplicated(saved.originalRootReplicates);
    actor->bAlwaysRelevant = saved.originalAlwaysRelevant;
    actor->NetCullDistanceSquared = saved.originalNetCullDistanceSquared;
    actor->NetUpdateFrequency = saved.originalNetUpdateFrequency;
    actor->MinNetUpdateFrequency = saved.originalMinNetUpdateFrequency;
    actor->SetReplicateMovement(saved.originalReplicateMovement);
    actor->SetNetDormancy(saved.originalNetDormancy);
    actor->SetReplicates(saved.originalReplicates);
}

void ClearMapResizerState(SDK::UWorld* world, bool restoreActors, bool destroyAnchor) noexcept {
    auto& state = gState.mapResizerTransform;
    SDK::AActor* anchor = state.anchorActor;
    if (restoreActors && IsMapResizerUsableActor(anchor, world)) {
        (void)ResetMapResizerAnchorTransform(world);
    }
    if (restoreActors) {
        for (const MapResizerActorState& saved : state.levelActors) {
            RestoreMapResizerActorRuntimeState(world, saved, true);
        }
    }
    if (destroyAnchor && IsMapResizerUsableActor(anchor, world)) {
        anchor->K2_DestroyActor();
    }
    MapResizerRuntimeState fresh{};
    fresh.world = world;
    fresh.persistentLevel = world ? world->PersistentLevel : nullptr;
    fresh.scale = SDK::FVector{1.0f, 1.0f, 1.0f};
    fresh.pivotMode = "map_center";
    fresh.status = "idle";
    state = std::move(fresh);
}

bool CaptureMapResizerLevelActors(SDK::UWorld* world) {
    auto& state = gState.mapResizerTransform;
    if (!world) return false;
    native::PlayerHandle local = native::LocalPlayer(world);
    const SDK::FVector fallback = local.pawn
        ? local.pawn->K2_GetActorLocation()
        : SDK::FVector{};
    std::vector<SDK::AActor*> actors = native::WorldActors(world);

    if (!IsMapResizerUsableActor(state.anchorActor, world)) {
        state.anchorActor = nullptr;
        const SDK::FVector calculatedCenter =
            CalculateMapResizerWorldCenter(world, actors, fallback);
        state.worldCenter = ResolveMapResizerPivot(state, calculatedCenter);
        if (!SpawnMapResizerAnchor(world)) return false;
    }
    if (!ResetMapResizerAnchorTransform(world)) {
        state.lastError = "map_transform_anchor_reset_failed";
        return false;
    }
    SDK::USceneComponent* anchorRoot = state.anchorActor->K2_GetRootComponent();
    if (!anchorRoot) {
        state.lastError = "map_transform_anchor_root_missing";
        return false;
    }

    std::vector<MapResizerActorState> newActors;
    newActors.reserve(actors.size());
    for (SDK::AActor* actor : actors) {
        if (actor == state.anchorActor || !IsMapResizerUsableActor(actor, world)) continue;
        if (state.capturedActors.contains(actor)) continue;
        if (ShouldExcludeMapResizerActor(actor, true)) continue;
        SDK::USceneComponent* root = actor->K2_GetRootComponent();
        if (!root || root->GetAttachParent() != nullptr) continue;

        MapResizerActorState saved{};
        saved.actor = actor;
        saved.originalMobility = root->Mobility;
        saved.attachmentDepth = MapResizerAttachmentDepth(actor);
        saved.originalAbsoluteLocation = root->bAbsoluteLocation != 0;
        saved.originalAbsoluteRotation = root->bAbsoluteRotation != 0;
        saved.originalAbsoluteScale = root->bAbsoluteScale != 0;
        saved.originalReplicates = actor->bReplicates != 0;
        saved.originalReplicateMovement = actor->bReplicateMovement != 0;
        saved.originalRootReplicates = root->bReplicates != 0;
        saved.originalAlwaysRelevant = actor->bAlwaysRelevant != 0;
        saved.originalTickEnabled = actor->IsActorTickEnabled();
        saved.originalNetDormancy = actor->NetDormancy;
        saved.originalNetCullDistanceSquared = actor->NetCullDistanceSquared;
        saved.originalNetUpdateFrequency = actor->NetUpdateFrequency;
        saved.originalMinNetUpdateFrequency = actor->MinNetUpdateFrequency;
        newActors.push_back(saved);
    }

    const std::size_t capturedBefore = state.levelActors.size();
    state.levelActors.reserve(state.levelActors.size() + newActors.size());
    for (const MapResizerActorState& saved : newActors) {
        SDK::AActor* actor = saved.actor;
        if (!IsMapResizerUsableActor(actor, world)) continue;
        SDK::USceneComponent* root = actor->K2_GetRootComponent();
        if (!root) continue;

        root->SetMobility(SDK::EComponentMobility::Movable);
        root->SetAbsolute(false, false, false);
        root->SetIsReplicated(true);
        actor->SetActorTickEnabled(false);
        actor->SetReplicates(true);
        actor->bAlwaysRelevant = true;
        actor->NetCullDistanceSquared = std::numeric_limits<float>::max();
        actor->SetReplicateMovement(false);
        actor->SetNetDormancy(SDK::ENetDormancy::DORM_Awake);
        actor->K2_AttachToActor(
            state.anchorActor,
            SDK::FName{},
            SDK::EAttachmentRule::KeepWorld,
            SDK::EAttachmentRule::KeepWorld,
            SDK::EAttachmentRule::KeepWorld,
            false);

        if (root->GetAttachParent() != anchorRoot) {
            RestoreMapResizerActorRuntimeState(world, saved, false);
            continue;
        }
        actor->FlushNetDormancy();
        actor->ForceNetUpdate();
        state.capturedActors.insert(actor);
        state.levelActors.push_back(saved);
    }

    std::sort(
        state.levelActors.begin(), state.levelActors.end(),
        [](const MapResizerActorState& lhs, const MapResizerActorState& rhs) {
            return lhs.attachmentDepth < rhs.attachmentDepth;
        });
    const bool capturedNewActors = state.levelActors.size() > capturedBefore;
    state.levelCaptured = true;
    if (capturedNewActors) {
        state.attachmentSyncPending = true;
        state.attachmentSyncStartedAt = MonotonicSeconds();
    }
    state.lastCaptureAt = MonotonicSeconds();
    state.lastAnimationAt = 0.0;
    state.status = state.transformed ? "active" : "ready";
    state.lastError.clear();
    return true;
}

void SetMapResizerAttachedActorsDormant(SDK::UWorld* world, double nowSeconds) noexcept {
    auto& state = gState.mapResizerTransform;
    if (!state.attachmentSyncPending ||
        nowSeconds - state.attachmentSyncStartedAt < kMapResizerAttachmentSyncDelaySeconds) {
        return;
    }
    SDK::USceneComponent* anchorRoot =
        IsMapResizerUsableActor(state.anchorActor, world)
            ? state.anchorActor->K2_GetRootComponent()
            : nullptr;
    if (!anchorRoot) return;
    for (const MapResizerActorState& saved : state.levelActors) {
        if (!IsMapResizerUsableActor(saved.actor, world)) continue;
        saved.actor->bAlwaysRelevant = saved.originalAlwaysRelevant;
        saved.actor->NetUpdateFrequency = saved.originalNetUpdateFrequency;
        saved.actor->MinNetUpdateFrequency = saved.originalMinNetUpdateFrequency;
        if (saved.originalReplicates) continue;
        SDK::USceneComponent* root = saved.actor->K2_GetRootComponent();
        if (!root || root->GetAttachParent() != anchorRoot) continue;
        saved.actor->SetNetDormancy(SDK::ENetDormancy::DORM_DormantAll);
    }
    state.attachmentSyncPending = false;
}

void TickMapResizerTransform(SDK::UWorld* world, double nowSeconds) noexcept {
    auto& state = gState.mapResizerTransform;
    if (!state.transformed || state.world != world ||
        state.persistentLevel != (world ? world->PersistentLevel : nullptr)) {
        return;
    }
    if (!state.levelCaptured || state.lastCaptureAt <= 0.0 ||
        nowSeconds - state.lastCaptureAt >= kMapResizerRefreshIntervalSeconds) {
        if (!CaptureMapResizerLevelActors(world)) return;
        // The source ResetAnchorTransform() runs during every refresh. Reapply
        // immediately in the same runtime tick so SEMOD never exposes a full
        // 33 ms identity-frame flash to the player.
        ApplyMapResizerAnchorTransform(world, true);
    }
    SetMapResizerAttachedActorsDormant(world, nowSeconds);
    if (state.lastAnimationAt > 0.0 &&
        nowSeconds - state.lastAnimationAt < kMapResizerAnimationIntervalSeconds) {
        return;
    }
    state.lastAnimationAt = nowSeconds;
    ApplyMapResizerAnchorTransform(world, true);
}

GameTaskResult MapResizerStateResult() {
    auto& state = gState.mapResizerTransform;
    const int clients = state.world && state.world->NetDriver
        ? std::clamp(state.world->NetDriver->ClientConnections.Num(), 0, 1024)
        : 0;
    std::ostringstream data;
    data << "\"map_transform_location_x\":" << state.translation.X
         << ",\"map_transform_location_y\":" << state.translation.Y
         << ",\"map_transform_location_z\":" << state.translation.Z
         << ",\"map_transform_rotation_x\":" << state.rotation.Pitch
         << ",\"map_transform_rotation_y\":" << state.rotation.Yaw
         << ",\"map_transform_rotation_z\":" << state.rotation.Roll
         << ",\"map_transform_uniform_scale\":" << state.scale.X
         << ",\"map_transform_scale_x\":" << state.scale.X
         << ",\"map_transform_scale_y\":" << state.scale.Y
         << ",\"map_transform_scale_z\":" << state.scale.Z
         << ",\"map_transform_pivot_mode\":\"" << JsonEscape(state.pivotMode) << "\""
         << ",\"map_transform_pivot_x\":" << state.customPivot.X
         << ",\"map_transform_pivot_y\":" << state.customPivot.Y
         << ",\"map_transform_pivot_z\":" << state.customPivot.Z
         << ",\"map_transform_active_pivot_x\":" << state.worldCenter.X
         << ",\"map_transform_active_pivot_y\":" << state.worldCenter.Y
         << ",\"map_transform_active_pivot_z\":" << state.worldCenter.Z
         << ",\"map_transform_actor_count\":" << state.levelActors.size()
         << ",\"map_transform_parent_most_count\":" << state.levelActors.size()
         << ",\"map_transform_model_component_count\":0"
         << ",\"map_transform_skipped_runtime_actors\":0"
         << ",\"map_transform_skipped_nested_actors\":0"
         << ",\"map_transform_skipped_attached_gameplay\":0"
         << ",\"map_transform_scale_supported\":true"
         << ",\"map_transform_uniform_scale_only\":false"
         << ",\"map_transform_transformed\":" << (state.transformed ? "true" : "false")
         << ",\"map_transform_state\":\"" << JsonEscape(state.status) << "\""
         << ",\"map_transform_sync_phase\":\""
         << (state.attachmentSyncPending ? "attachment_sync" : "idle") << "\""
         << ",\"map_transform_sync_cursor\":0"
         << ",\"map_transform_vanilla_client_count\":" << clients
         << ",\"map_transform_vanilla_network_active\":"
         << (state.transformed ? "true" : "false")
         << ",\"map_transform_vanilla_sync_pending\":"
         << (state.attachmentSyncPending ? state.levelActors.size() : 0)
         << ",\"map_transform_vanilla_transform_synced\":true"
         << ",\"map_transform_vanilla_unsupported_bsp\":0"
         << ",\"map_transform_last_error\":\"" << JsonEscape(state.lastError) << "\"";
    return Ok(data.str());
}

GameTaskResult ApplyMapResizerWholeMapTransform(
    SDK::UWorld* world,
    const std::string& request,
    bool restore) {
    EnsureMapTransformWorldState(world);
    auto& state = gState.mapResizerTransform;
    if (!SDK::UKismetSystemLibrary::IsServer(world)) {
        return Fail("map_transform_requires_host");
    }
    if (restore) {
        const SDK::FVector oldPivot = state.worldCenter;
        ClearMapResizerState(world, true, true);
        state.worldCenter = oldPivot;
        state.translation = {};
        state.rotation = {};
        state.scale = SDK::FVector{1.0f, 1.0f, 1.0f};
        state.transformed = false;
        state.status = "restored";
        return MapResizerStateResult();
    }

    SDK::FVector translation{
        ReadFloat(request, "SpinBox_LocationX", state.translation.X),
        ReadFloat(request, "SpinBox_LocationY", state.translation.Y),
        ReadFloat(request, "SpinBox_LocationZ", state.translation.Z)};
    SDK::FRotator rotation{
        ReadFloat(request, "SpinBox_RotationX", state.rotation.Pitch),
        ReadFloat(request, "SpinBox_RotationY", state.rotation.Yaw),
        ReadFloat(request, "SpinBox_RotationZ", state.rotation.Roll)};
    const float legacyUniform = ReadFloat(request, "SpinBox_UniformScale", state.scale.X);
    SDK::FVector scale{
        ReadFloat(request, "SpinBox_ScaleX", legacyUniform),
        ReadFloat(request, "SpinBox_ScaleY", legacyUniform),
        ReadFloat(request, "SpinBox_ScaleZ", legacyUniform)};
    std::string pivotMode = ReadString(request, "ComboBox_PivotMode");
    if (pivotMode.empty()) pivotMode = state.pivotMode;
    if (pivotMode == "地图中心") pivotMode = "map_center";
    else if (pivotMode == "世界原点") pivotMode = "world_origin";
    else if (pivotMode == "自定义") pivotMode = "custom";
    if (pivotMode != "map_center" && pivotMode != "world_origin" && pivotMode != "custom") {
        return Fail("map_transform_invalid_pivot_mode");
    }
    SDK::FVector customPivot{
        ReadFloat(request, "SpinBox_PivotX", state.customPivot.X),
        ReadFloat(request, "SpinBox_PivotY", state.customPivot.Y),
        ReadFloat(request, "SpinBox_PivotZ", state.customPivot.Z)};
    if (!std::isfinite(translation.X) || !std::isfinite(translation.Y) ||
        !std::isfinite(translation.Z) || !std::isfinite(rotation.Pitch) ||
        !std::isfinite(rotation.Yaw) || !std::isfinite(rotation.Roll) ||
        !std::isfinite(scale.X) || !std::isfinite(scale.Y) ||
        !std::isfinite(scale.Z) || !std::isfinite(customPivot.X) ||
        !std::isfinite(customPivot.Y) || !std::isfinite(customPivot.Z)) {
        return Fail("map_transform_invalid_value");
    }
    // Match the supplied NumberSetting ranges exactly: all three axes accept
    // negative scale and zero, from -5.0 through +5.0.
    constexpr float kMapResizerScaleLimit = 5.0f;
    if (std::fabs(scale.X) > kMapResizerScaleLimit ||
        std::fabs(scale.Y) > kMapResizerScaleLimit ||
        std::fabs(scale.Z) > kMapResizerScaleLimit) {
        return Fail("map_transform_scale_out_of_range");
    }

    const bool pivotChanged = state.levelCaptured &&
        (pivotMode != state.pivotMode ||
         (pivotMode == "custom" &&
          (std::fabs(customPivot.X - state.customPivot.X) > 0.001f ||
           std::fabs(customPivot.Y - state.customPivot.Y) > 0.001f ||
           std::fabs(customPivot.Z - state.customPivot.Z) > 0.001f)));
    if (pivotChanged) {
        ClearMapResizerState(world, true, true);
    }
    state.world = world;
    state.persistentLevel = world->PersistentLevel;
    state.translation = translation;
    state.rotation = rotation;
    state.scale = scale;
    state.pivotMode = pivotMode;
    state.customPivot = customPivot;
    state.transformed = true;
    state.status = "capturing";

    if (!state.levelCaptured && !CaptureMapResizerLevelActors(world)) {
        state.transformed = false;
        state.status = "failed";
        return Fail(state.lastError.empty() ? "map_transform_capture_failed" : state.lastError);
    }
    ApplyMapResizerAnchorTransform(world, true);
    state.transformed = true;
    state.status = "active";
    state.lastError.clear();
    return MapResizerStateResult();
}

bool ReadRequestedMapTransform(
    const std::string& request,
    const SDK::FTransform& fallback,
    SDK::FTransform* out,
    SDK::FRotator* rotationOut,
    std::string* error) {
    if (!out) return false;

    SDK::FVector fallbackLocation{};
    SDK::FRotator fallbackRotation{};
    SDK::FVector fallbackScale{1.0f, 1.0f, 1.0f};
    SDK::UKismetMathLibrary::BreakTransform(
        fallback, &fallbackLocation, &fallbackRotation, &fallbackScale);

    SDK::FVector location{
        ReadFloat(request, "SpinBox_LocationX", fallbackLocation.X),
        ReadFloat(request, "SpinBox_LocationY", fallbackLocation.Y),
        ReadFloat(request, "SpinBox_LocationZ", fallbackLocation.Z),
    };
    SDK::FRotator rotation{
        ReadFloat(request, "SpinBox_RotationX", fallbackRotation.Pitch),
        ReadFloat(request, "SpinBox_RotationY", fallbackRotation.Yaw),
        ReadFloat(request, "SpinBox_RotationZ", fallbackRotation.Roll),
    };
    SDK::FVector scale{
        ReadFloat(request, "SpinBox_ScaleX", fallbackScale.X),
        ReadFloat(request, "SpinBox_ScaleY", fallbackScale.Y),
        ReadFloat(request, "SpinBox_ScaleZ", fallbackScale.Z),
    };

    if (!std::isfinite(location.X) || !std::isfinite(location.Y) ||
        !std::isfinite(location.Z) || !std::isfinite(rotation.Pitch) ||
        !std::isfinite(rotation.Yaw) || !std::isfinite(rotation.Roll) ||
        !std::isfinite(scale.X) || !std::isfinite(scale.Y) ||
        !std::isfinite(scale.Z)) {
        if (error) *error = "map_transform_non_finite_value";
        return false;
    }
    constexpr float kMinScale = 0.001f;
    constexpr float kMaxScale = 1000.0f;
    if (scale.X < kMinScale || scale.Y < kMinScale || scale.Z < kMinScale ||
        scale.X > kMaxScale || scale.Y > kMaxScale || scale.Z > kMaxScale) {
        if (error) *error = "map_transform_scale_out_of_range";
        return false;
    }

    *out = SDK::UKismetMathLibrary::MakeTransform(location, rotation, scale);
    if (!IsFiniteMapTransform(*out)) {
        if (error) *error = "map_transform_make_transform_failed";
        return false;
    }
    if (rotationOut) *rotationOut = rotation;
    return true;
}

GameTaskResult MapTransformStateResult(
    const MapObjectRef& entry,
    const LevelTransformApplyStats* stats = nullptr) {
    SDK::FVector location{};
    SDK::FRotator rotation{};
    SDK::FVector scale{1.0f, 1.0f, 1.0f};
    SDK::UKismetMathLibrary::BreakTransform(
        entry.transform, &location, &rotation, &scale);

    std::ostringstream data;
    data << "\"map_transform_selected_id\":\""
         << JsonEscape(entry.id) << "\""
         << ",\"map_transform_selected_label\":\""
         << JsonEscape(entry.label) << "\""
         << ",\"map_transform_location_x\":" << location.X
         << ",\"map_transform_location_y\":" << location.Y
         << ",\"map_transform_location_z\":" << location.Z
         << ",\"map_transform_rotation_x\":" << rotation.Pitch
         << ",\"map_transform_rotation_y\":" << rotation.Yaw
         << ",\"map_transform_rotation_z\":" << rotation.Roll
         << ",\"map_transform_scale_x\":" << scale.X
         << ",\"map_transform_scale_y\":" << scale.Y
         << ",\"map_transform_scale_z\":" << scale.Z
         << ",\"map_transform_actors_changed\":"
         << (stats ? stats->actors : 0)
         << ",\"map_transform_model_components_changed\":"
         << (stats ? stats->modelComponents : 0)
         << ",\"map_transform_network_actors\":"
         << (stats ? stats->networkActors : 0)
         << ",\"map_transform_network_components\":"
         << (stats ? stats->networkComponents : 0)
         << ",\"map_transform_skipped_runtime_actors\":"
         << (stats ? stats->skippedRuntimeActors : 0)
         << ",\"map_transform_vanilla_network_active\":"
         << (stats && stats->vanillaNetworkActive ? "true" : "false")
         << ",\"map_transform_vanilla_unsupported_bsp\":"
         << (stats ? stats->vanillaUnsupportedModelComponents : 0);

    const FakePersistentMapTransformState& fake =
        gState.fakePersistentMapTransform;
    data << ",\"map_transform_state\":\""
         << JsonEscape(FakePersistentMapPhaseText(fake.phase)) << "\""
         << ",\"map_transform_target_package\":\""
         << JsonEscape(fake.targetPackage) << "\""
         << ",\"map_transform_add_to_world_hook\":"
         << (map_change_transform::IsHookInstalled() ? "true" : "false")
         << ",\"map_transform_add_to_world_intercepted\":"
         << (fake.addToWorldIntercepted ? "true" : "false")
         << ",\"map_transform_fake_persistent_created\":"
         << (fake.fakeStreaming ? "true" : "false")
         << ",\"map_transform_vanilla_mapchange_rpc_sent\":"
         << (fake.vanillaMapChangeRpcSent ? "true" : "false")
         // The supplied research explicitly leaves the Vanilla Client
         // transform-injection channel unresolved. Do not claim otherwise.
         << ",\"map_transform_vanilla_transform_synced\":false"
         << ",\"map_transform_scale_supported\":false"
         << ",\"map_transform_last_error\":\""
         << JsonEscape(fake.error) << "\"";
    return Ok(data.str());
}

GameTaskResult ExecuteMapTransformCommand(
    SDK::UWorld* world,
    const std::string& command,
    const std::string& request) {
    if (!world) return Fail("active_game_world_not_ready");
    if (!SDK::UKismetSystemLibrary::IsServer(world)) {
        return Fail("map_transform_requires_host");
    }
    if (command == "legacy.WBP_MAPTRANSFORM.Button_Restore") {
        return ApplyMapResizerWholeMapTransform(world, request, true);
    }
    if (command == "legacy.WBP_MAPTRANSFORM.Button_Apply") {
        return ApplyMapResizerWholeMapTransform(world, request, false);
    }
    // Map selection was deliberately removed. Do not revive the old
    // PersistentLevel/StreamingLevel/FakePersistent selector path.
    if (command == "legacy.WBP_MAPTRANSFORM.ComboBox_MapObject.OnSelectionChanged") {
        return Fail("map_transform_map_selector_removed");
    }
    return Fail("unsupported_map_transform_command: " + command);
}

GameTaskResult ExecuteMapCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");

    if (StartsWith(command, "legacy.WBP_MAPTRANSFORM.")) {
        return ExecuteMapTransformCommand(world, command, request);
    }

    if (command == "legacy.WBP_MAPSELECTION.Button_VIP_1") {
        return Ok("\"local_ui_action\":true");
    }
    if (command == "legacy.WBP_MAPSELECTION.Button_5" ||
        command == "legacy.WBP_MAPSELECTION.Button_4" ||
        command == "legacy.WBP_MAPSELECTION.Button_6") {
        int index = ReadInt(request, "map_index", -1);
        std::string mapName = ReadString(request, "map_name");
        if (mapName.empty() && index >= 0 && index < static_cast<int>(kMapNames.size())) {
            mapName = kMapNames[static_cast<std::size_t>(index)];
        }
        if (mapName.empty()) return Fail("map_name_missing");

        const SDK::FString mapText = FStringFromUtf8(mapName);
        const SDK::FName levelName = SDK::UKismetStringLibrary::Conv_StringToName(mapText);

        // Match the original Blueprint exactly: STREAMMAP and Servertravel are
        // console commands. Cache uses MP_GameMode.LoadLevel(Map,false,false).
        if (command == "legacy.WBP_MAPSELECTION.Button_5") {
            SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
                world,
                SDK::UKismetStringLibrary::Concat_StrStr(
                    SDK::FString(L"STREAMMAP "), mapText),
                nullptr);
            return Ok("\"map_name\":\"" + JsonEscape(mapName) + "\"");
        }
        if (command == "legacy.WBP_MAPSELECTION.Button_4") {
            SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
                world,
                SDK::UKismetStringLibrary::Concat_StrStr(
                    SDK::FString(L"Servertravel "), mapText),
                nullptr);
            return Ok("\"map_name\":\"" + JsonEscape(mapName) + "\"");
        }
        SDK::AActor* gameModeActor = SDK::UGameplayStatics::GetActorOfClass(
            world, SDK::AMP_GameMode_C::StaticClass());
        if (!gameModeActor ||
            !gameModeActor->IsA(SDK::AMP_GameMode_C::StaticClass())) {
            return Fail("MP_GameMode_not_found_for_map_cache");
        }
        static_cast<SDK::AMP_GameMode_C*>(gameModeActor)->LoadLevel(
            levelName, false, false);
        return Ok("\"map_name\":\"" + JsonEscape(mapName) + "\"");
    }

    if (command == "legacy.WBP_MAPDATA.Button_70") {
        gState.difficultyIndex = std::clamp(
            ReadInt(request, "difficulty_index", 1), 0, 3);
        if (!world->OwningGameInstance ||
            !world->OwningGameInstance->IsA(SDK::UBP_MyGameInstance_C::StaticClass())) {
            return Fail("BP_MyGameInstance_not_found");
        }
        auto* gameInstance = static_cast<SDK::UBP_MyGameInstance_C*>(world->OwningGameInstance);
        gameInstance->Difficulty = static_cast<SDK::E_Difficulty>(gState.difficultyIndex);
        return Ok("\"difficulty_index\":" + std::to_string(gState.difficultyIndex));
    }
    if (command == "legacy.WBP_MAPDATA.SpinBox_81.OnValueChanged") {
        gState.sanityDecrementAmount = ReadFloat(request, "value", 0.0f);
        SDK::AActor* gameModeActor = SDK::UGameplayStatics::GetActorOfClass(
            world, SDK::AMP_GameMode_C::StaticClass());
        if (!gameModeActor ||
            !gameModeActor->IsA(SDK::AMP_GameMode_C::StaticClass())) {
            return Fail("MP_GameMode_not_found");
        }
        static_cast<SDK::AMP_GameMode_C*>(gameModeActor)->SanityDecrementAmount =
            gState.sanityDecrementAmount;
        return Ok();
    }
    if (command == "legacy.WBP_MAPDATA.SpinBox_10.OnValueChanged") {
        const int movementSpeed = static_cast<int>(std::trunc(
            ReadFloat(request, "value", 100.0f)));
        gState.elevatorMovementSpeed = static_cast<float>(movementSpeed);
        SDK::APlayerController* controller =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
            world,
            FStringFromUtf8(
                "set BP_Elevator_C MovementSpeed " +
                std::to_string(movementSpeed)),
            controller);
        return Ok();
    }
    if (command == "legacy.WBP_MAPDATA.SpinBox.OnValueChanged") {
        const int maxPlayers = std::clamp(
            static_cast<int>(std::trunc(ReadFloat(request, "value", 16.0f))),
            1, 16);
        gState.maxPlayers = maxPlayers;

        bool gameInstanceUpdated = false;
        SDK::UGameInstance* gameInstance =
            SDK::UGameplayStatics::GetGameInstance(world);
        if (gameInstance) {
            // The generated Blueprint setter is property-based. Keep the
            // reflective write so this still works when the concrete
            // BP_MyGameInstance wrapper changes between game SDK dumps.
            SDK::UKismetSystemLibrary::SetIntPropertyByName(
                gameInstance, FNameFromUtf8("MaxPlayers"), maxPlayers);
            if (gameInstance->IsA(SDK::UBP_MyGameInstance_C::StaticClass())) {
                static_cast<SDK::UBP_MyGameInstance_C*>(gameInstance)->MaxPlayers =
                    maxPlayers;
            }
            gameInstanceUpdated = true;
        }
        if (!gameInstanceUpdated) return Fail("BP_MyGameInstance_not_found");

        bool lobbyUpdated = false;
        SDK::AActor* lobbyActor = SDK::UGameplayStatics::GetActorOfClass(
            world, SDK::ALobby_GS_C::StaticClass());
        if (lobbyActor && lobbyActor->IsA(SDK::ALobby_GS_C::StaticClass())) {
            auto* lobby = static_cast<SDK::ALobby_GS_C*>(lobbyActor);
            lobby->FlushNetDormancy();
            lobby->MaxPlayers = maxPlayers;
            SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                lobby, 10, FNameFromUtf8("MaxPlayers"));
            lobby->OnRep_MaxPlayers();
            lobbyUpdated = true;
        }
        return Ok("\"max_players\":" + std::to_string(maxPlayers) +
                  ",\"game_instance_updated\":true,\"lobby_gs_updated\":" +
                  (lobbyUpdated ? "true" : "false"));
    }

    if (command == "legacy.WBP_MAPFUNC.Button_ViewMode" ||
        command == "native.map.set_view_mode") {
        const std::string requested = ReadString(
            request, "view_mode", ReadString(
                request, "ComboBoxString_ViewMode", "lit"));
        const int requestedIndex = ReadInt(request, "view_mode_index", -1);
        float gamma = 0.0f;
        const bool updateGamma =
            TryExtractJsonFloat(request, "gamma", &gamma) ||
            TryExtractJsonFloat(request, "DisplayGamma", &gamma);
        std::string error;
        if (!ForceShippingViewMode(
                world, requested, &error, requestedIndex, updateGamma, gamma)) {
            return Fail(error.empty() ? "view_mode_change_failed" : error);
        }
        const int appliedIndex = requestedIndex >= 30
            ? 255
            : (requestedIndex >= 0 ? requestedIndex :
               (FindViewModeEntry(requested)
                    ? FindViewModeEntry(requested)->index : -1));
        return Ok("\"view_mode\":\"" + JsonEscape(gState.viewMode) +
                  "\",\"view_mode_index\":" +
                  std::to_string(appliedIndex));
    }

    if (command == "legacy.WBP_MAPFUNC.Button" ||
        command == "legacy.WBP_MAPFUNC.Button_3") {
        const bool previous = command == "legacy.WBP_MAPFUNC.Button";
        std::string error;
        if (!ExecuteShippingViewModeCommand(
                world,
                previous ? "PREVVIEWMODE" : "NEXTVIEWMODE",
                previous ? "previous" : "next",
                &error)) {
            return Fail(error.empty() ? "view_mode_change_failed" : error);
        }
        return Ok(std::string("\"view_mode_step\":\"") +
            (previous ? "previous" : "next") + "\"");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_117") {
        gState.noFallDamage = ToggleValue(command, request);
        if (gState.noFallDamage) {
            // The Blueprint starts a looping one-second timer and does not
            // modify HasFallDamage until the first timer callback.
            gState.lastNoFallDamageAt = MonotonicSeconds();
        } else {
            // Disabling clears the timer and immediately restores fall damage
            // for every BPCharacter_Demo_C.
            for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                if (demo) demo->HasFallDamage = true;
            }
        }
        return Ok(std::string("\"no_fall_damage_enabled\":") +
            (gState.noFallDamage ? "true" : "false"));
    }
    if (command == "legacy.WBP_MAPFUNC.Button_9") {
        gState.skipBunkerAnimation = ToggleValue(command, request);
        gState.lastBunkerVoteAt = 0.0;
        const int voted = ApplySkipBunkerVote(world);
        return Ok(std::string("\"skip_bunker_animation_enabled\":") +
            (gState.skipBunkerAnimation ? "true" : "false") +
            ",\"votes_sent\":" + std::to_string(voted));
    }

    if (command == "legacy.WBP_MAPFUNC.Button_65") {
        SDK::AActor* cage = native::FindFirstActorByClassName(world, "BP_Cage_C");
        if (!cage) return Fail("BP_Cage_C_not_found_in_current_world");
        const bool closed = native::InvokeNoArgs(cage, "CloseDoors");
        const bool lowered = native::InvokeNoArgs(cage, "LowerCage");
        return lowered ? Ok(std::string("\"doors_closed\":") + (closed ? "true" : "false"))
                       : Fail("BP_Cage_C.LowerCage_not_found");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_1") {
        SDK::AActor* manager = native::FindFirstActorByClassName(world, "BP_RollercoasterManager_C");
        return manager && native::InvokeNoArgs(manager, "StartTimer")
            ? Ok() : Fail("BP_RollercoasterManager_C.StartTimer_not_found");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_2") {
        SDK::AActor* clown = native::FindFirstActorByClassName(world, "BP_PlasticClown_C");
        return clown && native::InvokeNoArgs(clown, "StartSpawning")
            ? Ok() : Fail("BP_PlasticClown_C.StartSpawning_not_found");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_98") {
        constexpr const char* kOceanClassPath =
            "/Game/Waterline/3_Ocean_Sim_Content/8_FFT_H_Ocean_Sim.8_FFT_H_Ocean_Sim_C";
        const SDK::FVector spawnLocation{
            -1321.3035888671875f,
            -143.8188934326172f,
            -113.09210205078125f};
        SDK::AActor* ocean = native::SpawnActor(
            world,
            kOceanClassPath,
            spawnLocation, SDK::FRotator{}, SDK::FVector{1.0f, 1.0f, 1.0f},
            nullptr);
        return ocean ? Ok("\"actor_name\":\"" + JsonEscape(ocean->GetName()) + "\"")
                     : Fail("8_FFT_H_Ocean_Sim_C_spawn_failed");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_99") {
        SDK::AActor* door = native::FindFirstActorByClassName(world, "BP_LobbyDoors_C");
        if (!door) return Fail("BP_LobbyDoors_C_not_found");
        bool opened = false;
        (void)native::GetBoolProperty(door, "IsDoorOpen", &opened);
        door->FlushNetDormancy();
        if (!native::SetBoolProperty(door, "IsDoorOpen", !opened)) {
            return Fail("BP_LobbyDoors_C.IsDoorOpen_property_not_found");
        }
        SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
            door, 10, FNameFromUtf8("IsDoorOpen"));
        (void)native::InvokeNoArgs(door, "OnRep_IsDoorOpen");
        return Ok(std::string("\"open\":") + (!opened ? "true" : "false"));
    }
    if (command == "legacy.WBP_MAPFUNC.Button_100") {
        SDK::AActor* lock = native::FindFirstActorByClassName(world, "BP_HotelLock_C");
        if (!lock) return Fail("BP_HotelLock_C_not_found");
        gState.hotelUnlockState = !gState.hotelUnlockState;
        // The widget bool is a pulse gate. On the false click the Blueprint
        // performs no lock writes at all; it does not re-lock the hotel.
        if (!gState.hotelUnlockState) {
            return Ok("\"enabled\":false");
        }
        struct ReplicatedBool final {
            const char* property;
            const char* onRep;
            int repIndex;
        };
        // Exact Blueprint order/replication metadata.
        constexpr ReplicatedBool fields[] = {
            {"UnlockedFirst",  "OnRep_UnlockedFirst",  11},
            {"UnlockedSecond", "OnRep_UnlockedSecond", 12},
            {"UnlockedThird",  "OnRep_UnlockedThird",  13},
            {"DoorOpened",     "OnRep_DoorOpened",     10},
        };
        bool allSet = true;
        for (const auto& field : fields) {
            lock->FlushNetDormancy();
            const bool set = native::SetBoolProperty(
                lock, field.property, true);
            allSet = set && allSet;
            if (set) {
                SDK::UNetPushModelHelpers::MarkPropertyDirtyFromRepIndex(
                    lock,
                    field.repIndex,
                    SDK::UKismetStringLibrary::Conv_StringToName(
                        FStringFromUtf8(field.property)));
            }
            (void)native::InvokeNoArgs(lock, field.onRep);
        }
        return allSet
            ? Ok("\"enabled\":true")
            : Fail("BP_HotelLock_C_unlock_properties_not_found");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_72") {
        SDK::AActor* cycle = native::FindFirstActorByClassName(world, "BP_DaylightCycle_C");
        if (!cycle) return Fail("BP_DaylightCycle_C_not_found");
        bool night = false;
        (void)native::GetBoolProperty(cycle, "IsNight", &night);
        return native::InvokeBool(cycle, "SwitchTime", !night) || native::InvokeNoArgs(cycle, "SwitchTime")
            ? Ok(std::string("\"night\":") + (!night ? "true" : "false"))
            : Fail("BP_DaylightCycle_C.SwitchTime_not_found");
    }
    if (command == "legacy.WBP_MAPFUNC.Button_7") {
        SDK::UObject* saveSystem = SDK::UObject::FindObject<SDK::UObject>("Default__BPFL_SaveSystem_C");
        if (!saveSystem) saveSystem = SDK::UObject::FindObjectFast<SDK::UObject>("Default__BPFL_SaveSystem_C");
        if (!saveSystem) return Fail("Default__BPFL_SaveSystem_C_not_found");
        const char* functions[] = {
            "SetHasUnlocked974Ending", "SetHasUnlockedCityEnding",
            "SetHasUnlockedFinalEnding", "SetHasUnlockedHillsEnding",
            "SetHasUnlockedMainEnding"};
        int invoked = 0;
        for (const char* function : functions) {
            // BPFL_SaveSystem functions take the Blueprint WorldContextObject
            // (`Self` in WBP_MAPFUNC), not a boolean.  Any UObject belonging
            // to the current world is a valid native replacement.
            // The Blueprint passes WBP_MAPFUNC Self into the WorldContextObject
            // pin. With the widget removed, the active UWorld is the canonical
            // native world-context object; do not route through the DLL player table.
            if (native::InvokeObject(saveSystem, function, world)) ++invoked;
        }
        return invoked == static_cast<int>(std::size(functions))
            ? Ok() : Fail("one_or_more_BPFL_SaveSystem_unlock_functions_missing");
    }
    if (command == "legacy.WBP_AI.Button_64") {
        // Exact authored behavior is a streamed level instance, not a spawned
        // gameplay Actor. Prefer the string overload here: constructing only
        // FSoftObjectPath fields inside TSoftObjectPtr leaves its weak/object
        // identity incomplete in this generated SDK and can silently fail.
        if (gState.aiNavMeshLevel) {
            gState.aiNavMeshLevel->SetShouldBeLoaded(true);
            gState.aiNavMeshLevel->SetShouldBeVisible(true);
            gState.aiNavMeshLevel->bShouldBlockOnLoad = false;
            return Ok("\"ai_navmesh_loaded\":true,"
                "\"already_loaded\":true");
        }

        bool success = false;
        SDK::ULevelStreamingDynamic* level =
            SDK::ULevelStreamingDynamic::LoadLevelInstance(
                world,
                SDK::FString(L"/Game/Mods/SEMOD_P/Maps/AINavMesh"),
                SDK::FVector{}, SDK::FRotator{}, &success, SDK::FString{});

        // Some cooked builds require the full object path. Keep this fallback
        // while still avoiding the broken hand-built TSoftObjectPtr path.
        if (!level) {
            success = false;
            level = SDK::ULevelStreamingDynamic::LoadLevelInstance(
                world,
                SDK::FString(
                    L"/Game/Mods/SEMOD_P/Maps/AINavMesh.AINavMesh"),
                SDK::FVector{}, SDK::FRotator{}, &success, SDK::FString{});
        }
        if (!level) return Fail("AINavMesh_level_instance_load_failed");

        level->bInitiallyLoaded = true;
        level->bInitiallyVisible = true;
        level->bShouldBlockOnLoad = false;
        level->SetShouldBeLoaded(true);
        level->SetShouldBeVisible(true);
        gState.aiNavMeshLevel = level;
        return Ok(std::string("\"ai_navmesh_loaded\":true,") +
            "\"load_reported_success\":" +
            (success ? "true" : "false") + "," +
            "\"requested_loaded\":true," +
            "\"requested_visible\":true");
    }

    return Fail("unsupported_native_map_command: " + command);
}


void CaptureEntityState(const std::string& request) {
    gState.entitySpawnLocation = ReadVector(
        request, "SpinBox_1", "SpinBox_2", "SpinBox_3", gState.entitySpawnLocation);
    gState.entitySpawnScale = ReadVector(
        request, "SpinBox_4", "SpinBox_5", "SpinBox_6", gState.entitySpawnScale);
    gState.itemSpawnCount = std::max(0, ReadInt(request, "SpinBox_161", gState.itemSpawnCount));
}

void CaptureObjectState(const std::string& request) {
    gState.objectSpawnLocation = ReadVector(
        request, "SpinBox_14", "SpinBox_15", "SpinBox_16", gState.objectSpawnLocation);
    gState.objectSpawnScale = ReadVector(
        request, "SpinBox_17", "SpinBox_18", "SpinBox_19", gState.objectSpawnScale);
    gState.objectSpawnRotation = ReadRotator(
        request, "SpinBox_20", "SpinBox_108", "SpinBox_22", gState.objectSpawnRotation);
    gState.batchRows = std::max(0, ReadInt(request, "SpinBox_1", gState.batchRows));
    gState.batchColumns = std::max(0, ReadInt(request, "SpinBox_2", gState.batchColumns));
    gState.batchRowSpacing = ReadFloat(request, "SpinBox_3", gState.batchRowSpacing);
    gState.batchColumnSpacing = ReadFloat(request, "SpinBox_4", gState.batchColumnSpacing);
}

GameTaskResult SpawnObjectAtState(
    SDK::UWorld* world,
    const std::string& path,
    const std::string& name,
    bool batch) {
    if (path.empty()) return Fail("object_class_path_missing");
    int count = 0;
    const int rows = batch ? gState.batchRows : 1;
    const int columns = batch ? gState.batchColumns : 1;
    const SDK::FVector forward = SDK::UKismetMathLibrary::GetForwardVector(
        gState.objectSpawnRotation);
    const SDK::FVector right = SDK::UKismetMathLibrary::GetRightVector(
        gState.objectSpawnRotation);
    for (int row = 0; row < rows; ++row) {
        const SDK::FVector rowOrigin = gState.objectSpawnLocation +
            right * (static_cast<float>(row) * gState.batchColumnSpacing);
        for (int column = 0; column < columns; ++column) {
            const SDK::FVector location = rowOrigin +
                forward * (static_cast<float>(column) * gState.batchRowSpacing);
            if (SpawnTracked(
                    world, path, name, location, gState.objectSpawnRotation,
                    gState.objectSpawnScale, &gState.spawnedObjects,
                    &gState.objectRevision)) {
                ++count;
            }
        }
    }
    return count > 0 ? Ok("\"spawned\":" + std::to_string(count))
                     : Fail("native_object_spawn_failed");
}

GameTaskResult ExecuteActorCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    native::PlayerHandle target = SelectedPlayer(request);

    if (command == "actor.spawn_actor.set_state") {
        CaptureEntityState(request);
        return Ok();
    }
    if (command == "actor.spawn_object.set_state") {
        CaptureObjectState(request);
        return Ok();
    }

    if (StartsWith(command, "legacy.WBP_SpawnActor.")) {
        CaptureEntityState(request);
        if (command == "legacy.WBP_SpawnActor.Button_15") {
            SDK::APawn* selectedDemo = V3SelectedDemoPawn(world, request);
            if (!selectedDemo) return Fail("selected_v3_player_pawn_not_found");
            gState.entitySpawnLocation = selectedDemo->K2_GetActorLocation();
            return Ok("\"location\":" + JsonVector(gState.entitySpawnLocation));
        }
        if (command == "legacy.WBP_SpawnActor.Button_3") {
            const std::string path = ReadString(request, "ComboBoxString");
            const std::string behaviorTree = ReadString(request, "ComboBoxString_3");
            SDK::UClass* entityClass = native::LoadClass(path);
            if (!entityClass) return Fail("entity_class_load_failed");

            SDK::AActor* actor = nullptr;
            if (behaviorTree.empty() || behaviorTree == "不更改行为树") {
                actor = SpawnTracked(
                    world, path, native::ObjectName(entityClass),
                    gState.entitySpawnLocation, SDK::FRotator{},
                    gState.entitySpawnScale, &gState.spawnedEntities,
                    &gState.entityRevision);
            } else {
                // Exact non-zero behavior-tree branch: class must be a Pawn and
                // AIBlueprintHelperLibrary.SpawnAIFromClass performs the spawn.
                if (!entityClass->IsSubclassOf(SDK::APawn::StaticClass())) {
                    return Fail("selected_entity_class_is_not_pawn_for_behavior_tree");
                }
                SDK::UObject* loadedTree = native::LoadObject(behaviorTree);
                if (!loadedTree || !loadedTree->IsA(SDK::UBehaviorTree::StaticClass())) {
                    return Fail("behavior_tree_asset_load_failed");
                }
                auto* pawn = SDK::UAIBlueprintHelperLibrary::SpawnAIFromClass(
                    world,
                    SDK::TSubclassOf<SDK::APawn>(entityClass),
                    static_cast<SDK::UBehaviorTree*>(loadedTree),
                    gState.entitySpawnLocation,
                    SDK::FRotator{},
                    false,
                    nullptr);
                actor = pawn;
                if (actor) {
                    actor->SetActorScale3D(gState.entitySpawnScale);
                    actor->SetReplicates(true);
                    if (gState.spawnedEntities.size() >= kMaximumTrackedActors) {
                        gState.spawnedEntities.erase(gState.spawnedEntities.begin());
                    }
                    gState.spawnedEntities.push_back(
                        {actor, path, native::ObjectName(entityClass)});
                    ++gState.entityRevision;
                }
            }
            return actor
                ? Ok("\"actor_name\":\"" + JsonEscape(actor->GetName()) + "\"")
                : Fail("native_entity_spawn_failed");
        }
        if (command == "legacy.WBP_SpawnActor.Button_16") {
            const int index = ReadInt(request, "entity_index", ReadInt(request, "ComboBoxString_193", -1));
            return DeleteTracked(&gState.spawnedEntities, index, world, &gState.entityRevision)
                ? Ok() : Fail("spawned_entity_index_invalid");
        }
        if (command == "legacy.WBP_SpawnActor.Button_106") {
            const int index = ReadInt(request, "entity_index", -1);
            RemoveDeadRecords(&gState.spawnedEntities, world);
            if (index < 0 || index >= static_cast<int>(gState.spawnedEntities.size())) {
                return Fail("spawned_entity_index_invalid");
            }
            ActorRecord& record = gState.spawnedEntities[static_cast<std::size_t>(index)];
            gState.amseRecords.push_back({
                record.actor, record.classPath, record.displayName,
                SDK::UKismetMathLibrary::MakeTransform(
                    record.actor->K2_GetActorLocation(),
                    record.actor->K2_GetActorRotation(),
                    record.actor->GetActorScale3D()),
                false, false, CaptureAMSEActorMetadata(record.actor)});
            ++gState.amseRevision;
            return Ok();
        }
        if (command == "legacy.WBP_SpawnActor.Button_6") {
            const int index = ReadInt(request, "entity_index", -1);
            const float speed = ReadFloat(request, "SpinBox", 0.0f);
            RemoveDeadRecords(&gState.spawnedEntities, world);
            if (index < 0 || index >= static_cast<int>(gState.spawnedEntities.size())) {
                return Fail("spawned_entity_index_invalid");
            }
            SDK::AActor* actor = gState.spawnedEntities[static_cast<std::size_t>(index)].actor;
            if (!actor || !actor->IsA(SDK::ACharacter::StaticClass())) {
                return Fail("selected_spawned_actor_is_not_character");
            }
            auto* movement = static_cast<SDK::ACharacter*>(actor)->CharacterMovement;
            if (!movement) return Fail("entity_movement_component_not_found");
            movement->MaxWalkSpeed = speed;
            return Ok("\"speed\":" + std::to_string(movement->MaxWalkSpeed));
        }
        if (command == "legacy.WBP_SpawnActor.CheckBox_415") {
            const bool enabled = ReadBool(
                request, "enabled", ReadBool(request, "CheckBox_415", false));
            gState.toggles[command] = enabled;
            return Ok(std::string("\"item_physics\":") +
                (enabled ? "true" : "false"));
        }
        if (command == "legacy.WBP_SpawnActor.Button_17") {
            const std::string path = ReadString(request, "ComboBoxString_98");
            const int count = std::max(0, ReadInt(request, "SpinBox_161", gState.itemSpawnCount));
            const bool simulatePhysics = ReadBool(
                request, "CheckBox_415",
                gState.toggles["legacy.WBP_SpawnActor.CheckBox_415"]);
            int spawned = 0;
            for (int i = 0; i < count; ++i) {
                SDK::AActor* raw = native::SpawnActor(
                    world, path, gState.entitySpawnLocation, SDK::FRotator{},
                    gState.entitySpawnScale, nullptr);
                if (!raw) continue;
                raw->SetReplicates(true);
                if (simulatePhysics && raw->IsA(SDK::ABP_DroppedItem_C::StaticClass())) {
                    auto* dropped = static_cast<SDK::ABP_DroppedItem_C*>(raw);
                    if (dropped->ItemMesh) dropped->ItemMesh->SetSimulatePhysics(true);
                }
                ++spawned;
            }
            return spawned > 0 ? Ok("\"spawned\":" + std::to_string(spawned))
                               : Fail("item_spawn_failed");
        }
    }

    if (StartsWith(command, "legacy.WBP_SpawnObject.")) {
        CaptureObjectState(request);
        if (command == "legacy.WBP_SpawnObject.Button_102") {
            SDK::APawn* selectedDemo = V3SelectedDemoPawn(world, request);
            if (!selectedDemo) return Fail("selected_v3_player_pawn_not_found");
            gState.objectSpawnLocation = selectedDemo->K2_GetActorLocation();
            SDK::FVector eyesLocation{};
            selectedDemo->GetActorEyesViewPoint(
                &eyesLocation, &gState.objectSpawnRotation);
            return Ok("\"location\":" + JsonVector(gState.objectSpawnLocation) +
                      ",\"rotation\":" + JsonRotator(gState.objectSpawnRotation));
        }
        if (command == "legacy.WBP_SpawnObject.Button_104") {
            return SpawnObjectAtState(
                world, ReadString(request, "ComboBoxString_5"),
                ReadString(request, "EditableTextBox_1"), false);
        }
        if (command == "legacy.WBP_SpawnObject.Button") {
            return SpawnObjectAtState(
                world, ReadString(request, "ComboBoxString_1"), {}, false);
        }
        if (command == "legacy.WBP_SpawnObject.Button_1") {
            return SpawnObjectAtState(
                world, ReadString(request, "ComboBoxString_1"), {}, true);
        }
        if (command == "legacy.WBP_SpawnObject.Button_4") {
            const std::string meshPath = ReadString(request, "ComboBoxString");
            SDK::UStaticMesh* mesh = static_cast<SDK::UStaticMesh*>(native::LoadObject(meshPath));
            if (!mesh) return Fail("static_mesh_load_failed");
            SDK::AActor* raw = native::SpawnActor(
                world, "Class /Script/Engine.StaticMeshActor",
                gState.objectSpawnLocation, gState.objectSpawnRotation,
                gState.objectSpawnScale, nullptr);
            if (!raw || !raw->IsA(SDK::AStaticMeshActor::StaticClass())) {
                return Fail("static_mesh_actor_spawn_failed");
            }
            auto* staticActor = static_cast<SDK::AStaticMeshActor*>(raw);
            staticActor->SetMobility(SDK::EComponentMobility::Stationary);
            if (!staticActor->StaticMeshComponent ||
                !staticActor->StaticMeshComponent->SetStaticMesh(mesh)) {
                raw->K2_DestroyActor();
                return Fail("static_mesh_assignment_failed");
            }
            staticActor->SetReplicates(true);
            staticActor->SetMobility(SDK::EComponentMobility::Movable);
            staticActor->ForceNetUpdate();
            gState.spawnedObjects.push_back({raw, meshPath, raw->GetName()});
            ++gState.objectRevision;
            return Ok();
        }
        if (command == "legacy.WBP_SpawnObject.Button_132") {
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            SDK::FHitResult hit{};
            SDK::AActor* actor = ActorCardCrosshairTrace(world, controller, &hit)
                ? hit.Actor.Get() : nullptr;
            if (!actor || !actor->Class) return Fail("crosshair_actor_not_found");
            std::string classPath = actor->Class->GetFullName();
            if (std::find(gState.collectedClasses.begin(),
                    gState.collectedClasses.end(), classPath) == gState.collectedClasses.end()) {
                gState.collectedClasses.push_back(classPath);
                ++gState.classRevision;
            }
            return Ok("\"class_path\":\"" + JsonEscape(classPath) + "\"");
        }
        if (command == "legacy.WBP_SpawnObject.Button_133") {
            const std::string path = ReadString(request, "custom_class_path",
                ReadString(request, "ComboBoxString_68"));
            return SpawnObjectAtState(
                world, path, ReadString(request, "EditableTextBox_122"), false);
        }
        if (command == "legacy.WBP_SpawnObject.Button_134") {
            int index = ReadInt(request, "custom_class_index", -1);
            if (index < 0 || index >= static_cast<int>(gState.collectedClasses.size())) {
                return Fail("custom_class_index_invalid");
            }
            gState.collectedClasses.erase(gState.collectedClasses.begin() + index);
            ++gState.classRevision;
            return Ok();
        }
        if (command == "legacy.WBP_SpawnObject.Button_105") {
            const int index = ReadInt(request, "object_index", -1);
            return DeleteTracked(&gState.spawnedObjects, index, world, &gState.objectRevision)
                ? Ok() : Fail("spawned_object_index_invalid");
        }
        if (command == "legacy.WBP_SpawnObject.Button_107") {
            const int index = ReadInt(request, "object_index", -1);
            RemoveDeadRecords(&gState.spawnedObjects, world);
            if (index < 0 || index >= static_cast<int>(gState.spawnedObjects.size())) {
                return Fail("spawned_object_index_invalid");
            }
            ActorRecord& record = gState.spawnedObjects[static_cast<std::size_t>(index)];
            gState.amseRecords.push_back({
                record.actor, record.classPath, record.displayName,
                SDK::UKismetMathLibrary::MakeTransform(
                    record.actor->K2_GetActorLocation(),
                    record.actor->K2_GetActorRotation(),
                    record.actor->GetActorScale3D()),
                false, false, CaptureAMSEActorMetadata(record.actor)});
            ++gState.amseRevision;
            return Ok();
        }
        if (command == "legacy.WBP_SpawnObject.Button_2") {
            for (const auto& record : gState.spawnedObjects) {
                if (native::IsLiveActor(record.actor, world)) record.actor->K2_DestroyActor();
            }
            gState.spawnedObjects.clear();
            ++gState.objectRevision;
            return Ok();
        }
        if (command == "legacy.WBP_SpawnObject.Button_3") {
            RemoveDeadRecords(&gState.spawnedObjects, world);
            for (const auto& record : gState.spawnedObjects) {
                gState.amseRecords.push_back({
                    record.actor, record.classPath, record.displayName,
                    SDK::UKismetMathLibrary::MakeTransform(
                        record.actor->K2_GetActorLocation(),
                        record.actor->K2_GetActorRotation(),
                        record.actor->GetActorScale3D()),
                    false, false, CaptureAMSEActorMetadata(record.actor)});
            }
            ++gState.amseRevision;
            return Ok("\"collected\":" + std::to_string(gState.spawnedObjects.size()));
        }
    }

    if (StartsWith(command, "legacy.WBP_ItemOpt.")) {
        if (command == "legacy.WBP_ItemOpt.Button_23" ||
            command == "legacy.WBP_ItemOpt.Button_91") {
            int added = 0;
            auto addToDemo = [&](SDK::ABPCharacter_Demo_C* demo) {
                if (!demo) return;
                // SpawnSelectedDroppedItem uses the identity transform
                // and Owner=None before InvAdd.
                SDK::ADroppedItem* dropped =
                    SpawnSelectedDroppedItem(world, request);
                if (!dropped) return;
                demo->InvAdd(dropped);
                ++added;
            };
            if (command == "legacy.WBP_ItemOpt.Button_91") {
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    addToDemo(demo);
                }
            } else {
                SDK::APawn* pawn = V3SelectedDemoPawn(world, request);
                addToDemo(pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                    ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn) : nullptr);
            }
            return added > 0 ? Ok("\"added\":" + std::to_string(added))
                             : Fail("dropped_item_class_or_player_missing");
        }
        if (command == "legacy.WBP_ItemOpt.Button_24") {
            SDK::APawn* pawn = V3SelectedDemoPawn(world, request);
            auto* demo = pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn) : nullptr;
            if (!demo) return Fail("target_is_not_game_character");
            // Exact graph: InvRemove(0), spawn selected dropped item at the
            // identity transform, InvAdd it, then InvRemove(0) again.
            demo->InvRemove(0);
            SDK::ADroppedItem* dropped = SpawnSelectedDroppedItem(world, request);
            if (!dropped) return Fail("dropped_item_class_load_or_spawn_failed");
            demo->InvAdd(dropped);
            demo->InvRemove(0);
            return Ok();
        }
        if (command == "legacy.WBP_ItemOpt.Button_18" ||
            command == "legacy.WBP_ItemOpt.Button_92") {
            SDK::UClass* handClass = HandItemClassForRequest(request);
            if (!handClass) return Fail("hand_item_class_invalid");
            int spawned = 0;
            auto spawnForDemo = [&](SDK::ABPCharacter_Demo_C* demo) {
                if (!demo) return;
                demo->SpawnEquipItem_SERVER(handClass);
                ++spawned;
            };
            if (command == "legacy.WBP_ItemOpt.Button_92") {
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    spawnForDemo(demo);
                }
            } else {
                SDK::APawn* pawn = V3SelectedDemoPawn(world, request);
                spawnForDemo(pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                    ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn) : nullptr);
            }
            return spawned > 0 ? Ok("\"spawned\":" + std::to_string(spawned))
                               : Fail("target_is_not_game_character");
        }
        if (command == "legacy.WBP_ItemOpt.Button_71" ||
            command == "legacy.WBP_ItemOpt.Button_93") {
            SDK::UClass* handClass = HandItemClassForRequest(request);
            if (!handClass) return Fail("hand_item_class_invalid");
            int used = 0;
            auto useForDemo = [&](SDK::ABPCharacter_Demo_C* demo) {
                if (!demo) return;
                // The authored order is significant: spawn/equip first, then
                // pass the resulting CurrentItem_Rep to UseItem_SERVER.
                demo->SpawnEquipItem_SERVER(handClass);
                demo->UseItem_SERVER(demo->CurrentItem_Rep);
                ++used;
            };
            if (command == "legacy.WBP_ItemOpt.Button_93") {
                for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
                    useForDemo(demo);
                }
            } else {
                SDK::APawn* pawn = V3SelectedDemoPawn(world, request);
                useForDemo(pawn && pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())
                    ? static_cast<SDK::ABPCharacter_Demo_C*>(pawn) : nullptr);
            }
            return used > 0 ? Ok("\"used\":" + std::to_string(used))
                            : Fail("target_is_not_game_character");
        }
        if (command == "legacy.WBP_ItemOpt.Button_39") {
            int destroyed = 0;
            for (SDK::AActor* actor : WorldActors(world)) {
                if (!actor || !actor->IsA(SDK::ADroppedItem::StaticClass())) continue;
                actor->K2_DestroyActor();
                ++destroyed;
            }
            return Ok("\"destroyed\":" + std::to_string(destroyed));
        }

        if (command == "legacy.WBP_ItemOpt.Button_41") {
            return QueueDestroyAllEntityActors(world);
        }
        if (command ==
            "legacy.WBP_ItemOpt.ComboBoxString_66.OnSelectionChanged") {
            gState.entityEspColor = std::clamp(ReadInt(
                request, "color_index", ReadInt(request, "value", 0)), 0, 254);
            if (gState.entityEsp) {
                (void)EnsureEspPostProcess(world);
                gState.espReconcilePending = true;
                ReconcileSeparatedEspDepth(world);
                UpdateEspPostProcess(world);
            }
            return Ok("\"entity_esp_color_index\":" +
                      std::to_string(gState.entityEspColor));
        }
        if (command == "legacy.WBP_ItemOpt.Button_4") {
            gState.entityEsp = ToggleValue(command, request);
            gState.toggles[command] = gState.entityEsp;
            // WBP_ItemOpt.实体透视 reads ComboBoxString_66.SelectedIndex and
            // adds one before assigning CustomDepthStencilValue. Accept the
            // normalized color_index alias used by Python/OpenClaw as well.
            gState.entityEspColor = ReadInt(
                request, "color_index", ReadInt(request, "ComboBoxString_66", 0));
            if (gState.entityEsp) {
                (void)EnsureEspPostProcess(world);
                gState.lastEntityEspAt = 0.0;
            }
            gState.espReconcilePending = true;
            ReconcileSeparatedEspDepth(world);
            UpdateEspPostProcess(world);
            return Ok(std::string("\"entity_esp\":") +
                (gState.entityEsp ? "true" : "false") +
                ",\"material_path\":\"" + JsonEscape(gState.espMaterialPath) + "\"");
        }



        if (command == "legacy.WBP_ItemOpt.Button_Test5555") {
            SDK::ABPCharacter_Demo_C* Pawn = V3SelectedDemoPawn(world, request);
            if (!native::IsLiveActor(Pawn, world))
                return Fail("target_is_not_game_character");
            if (!IsAProtected(Pawn->PlayerState, SDK::AMP_PS_C::StaticClass()))
                return Fail("test5555_player_state_invalid");
            auto* State = static_cast<SDK::AMP_PS_C*>(Pawn->PlayerState);
            if (!IsAProtected(State->InventoryComponent,
                              SDK::UInventoryComponent::StaticClass()))
                return Fail("test5555_inventory_component_invalid");

            // Validate all required objects/functions before changing inventory.
            // Loading by the full path also handles an as-yet unloaded toy class.
            auto* toyClass = native::LoadClass(
                "/Game/NewInventorySystem/Items/BP_Item_Toy.BP_Item_Toy_C");
            if (!IsLiveUObjectProtected(toyClass) ||
                SDK::ABP_Item_Toy_C::StaticClass() != toyClass)
                return Fail("test5555_toy_class_unavailable");
            auto* toy = SDK::ABP_Item_Toy_C::GetDefaultObj();
            if (!IsAProtected(toy, toyClass))
                return Fail("test5555_toy_default_object_invalid");
            if (!State->Class->GetFunction("MP_PS_C", "SaveInventory") ||
                !Pawn->Class->GetFunction("BPCharacter_Demo_C", "DropAll"))
                return Fail("test5555_inventory_function_unavailable");
            const SDK::int32 OriginalNum = State->Items_Rep.Num();
            if (OriginalNum < 0 || State->Items_Rep.Max() < OriginalNum ||
                (OriginalNum > 0 && !State->Items_Rep.GetDataPtr()))
                return Fail("test5555_inventory_array_invalid");

            // Preserve the requested order, counts and restoration behavior.
            // SDK TArray has no owning destructor: free only our two copies.
            SDK::TArray<SDK::FName> LastItems_Rep;
            AMSEOwnedArray<SDK::FName> lastItemsOwner{LastItems_Rep};
            for (SDK::int32 i = 0; i < OriginalNum; ++i) {
                LastItems_Rep.Add(State->Items_Rep[i]);
            }

            State->InventoryComponent->InventorySize = 5000;
            SDK::TArray<SDK::FName> Items;
            AMSEOwnedArray<SDK::FName> itemsOwner{Items};
            for (int i = 0; i < 5000; ++i) {
                Items.Add(toy->ID);
            }

            TrustedInternalRpcScope trustedRpc;
            State->SaveInventory(Items);
            for (int i = 0; i < 10; ++i) {
                Pawn->DropAll();
            }

            const SDK::int32 BackupNum = LastItems_Rep.Num();
            for (SDK::int32 i = 0; i < BackupNum; ++i) {
                State->Items_Rep.Add(LastItems_Rep[i]);
            }
            State->SaveInventory(LastItems_Rep);
            return Ok("\"inventory_size\":5000,\"toy_count\":5000,"
                      "\"drop_all_calls\":10,\"restored_items\":" +
                      std::to_string(BackupNum));
        }

    }

    if (StartsWith(command, "legacy.WBP_UDWeather.")) {
        constexpr const char* kUdwClassPath =
            "/Game/UltraDynamicSky/Blueprints/Ultra_Dynamic_Weather."
            "Ultra_Dynamic_Weather_C";

        if (command == "legacy.WBP_UDWeather.Button_146") {
            // Exact WBP_UDWeather graph: spawn only Ultra_Dynamic_Weather_C
            // at the identity transform, AlwaysSpawn, then SetReplicates(true).
            SDK::AActor* weather = native::SpawnActor(
                world, kUdwClassPath, SDK::FVector{}, SDK::FRotator{},
                SDK::FVector{1.0f, 1.0f, 1.0f}, nullptr);
            if (!weather) return Fail("Ultra_Dynamic_Weather_C_spawn_failed");
            weather->SetReplicates(true);
            return Ok("\"actor_name\":\"" + JsonEscape(weather->GetName()) + "\"");
        }

        SDK::AActor* weather = native::FindFirstActorByClassName(
            world, "Ultra_Dynamic_Weather_C");
        if (!weather) return Fail("Ultra_Dynamic_Weather_C_not_found");

        if (command == "legacy.WBP_UDWeather.Button_148") {
            // Exact `Flash Lightning(0.0, true, FVector(0,0,0))` call.
            struct FlashLightningParams final {
                float Value = 0.0f;
                bool Enabled = true;
                std::uint8_t Pad[3]{};
                SDK::FVector Location{};
            } params{};
            return native::InvokeRaw(weather, "Flash Lightning", &params)
                ? Ok() : Fail("Ultra_Dynamic_Weather_C.Flash Lightning_not_found");
        }

        if (command == "legacy.WBP_UDWeather.Button_147") {
            const int index = ReadInt(request, "weather_index", 0);
            // Exact `Change Weather Using Type(Index, 0, 2147483648, 0, true)`.
            // The UDW enum is a Blueprint byte enum; padding preserves the
            // reflected parameter layout before the following floats.
            struct ChangeWeatherParams final {
                std::uint8_t WeatherType = 0;
                std::uint8_t Pad0[3]{};
                float TransitionTime = 0.0f;
                float Seed = 2147483648.0f;
                float CloudCoverage = 0.0f;
                bool Force = true;
                std::uint8_t Pad1[3]{};
            } params{};
            params.WeatherType = static_cast<std::uint8_t>(
                std::clamp(index, 0, 255));
            return native::InvokeRaw(
                    weather, "Change Weather Using Type", &params)
                ? Ok("\"weather_index\":" + std::to_string(index))
                : Fail("Ultra_Dynamic_Weather_C.Change Weather Using Type_not_found");
        }
    }

    if (StartsWith(command, "legacy.WBP_AMSE.")) {
        const int index = ReadInt(request, "selection_index", -1);

        auto selectedActorRecord = [&]() -> AMSERecord* {
            if (index < 0 || index >= static_cast<int>(gState.amseRecords.size())) {
                return nullptr;
            }
            return &gState.amseRecords[static_cast<std::size_t>(index)];
        };
        auto captureActorRecord = [&](SDK::AActor* actor) -> AMSERecord {
            AMSERecord record;
            record.actor = actor;
            record.classPath = actor && actor->Class
                ? actor->Class->GetFullName() : std::string{};
            record.name = actor ? actor->GetName() : std::string{};
            if (actor) {
                record.transform = SDK::UKismetMathLibrary::MakeTransform(
                    actor->K2_GetActorLocation(), actor->K2_GetActorRotation(),
                    actor->GetActorScale3D());
                record.metadata = CaptureAMSEActorMetadata(actor);
                record.templatePath=BoundActorTemplatePath(actor);
            }
            return record;
        };

        // WBP_AMSE.Button / Button_1 use GetPlayerPawn(0) and capture the
        // local player's world location. They do not use the crosshair trace.
        if (command == "legacy.WBP_AMSE.Button" ||
            command == "legacy.WBP_AMSE.Button_1") {
            SDK::APawn* playerPawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
            if (!playerPawn) return Fail("amse_local_player_0_not_found");
            const bool pointA = command == "legacy.WBP_AMSE.Button";
            const int slot = pointA ? -100 : -101;
            gState.savedLocations[slot] = playerPawn->K2_GetActorLocation();
            const SDK::FVector location = gState.savedLocations[slot];
            const std::string prefix = pointA ? "amse_point_a" : "amse_point_b";
            return Ok("\"location\":" + JsonVector(location) +
                ",\"" + prefix + "_x\":" + std::to_string(location.X) +
                ",\"" + prefix + "_y\":" + std::to_string(location.Y) +
                ",\"" + prefix + "_z\":" + std::to_string(location.Z));
        }

        // Remove duplicate actor references from the Blueprint `Actors` array.
        if (command == "legacy.WBP_AMSE.Button_7") {
            std::unordered_set<SDK::AActor*> seen;
            const std::size_t before = gState.amseRecords.size();
            gState.amseRecords.erase(
                std::remove_if(
                    gState.amseRecords.begin(), gState.amseRecords.end(),
                    [&](const AMSERecord& record) {
                        if (!record.actor) return false;
                        return !seen.insert(record.actor).second;
                    }),
                gState.amseRecords.end());
            if (gState.amseRecords.size() != before) ++gState.amseRevision;
            return Ok("\"removed\":" +
                std::to_string(before - gState.amseRecords.size()));
        }

        // Add the actor currently hit by the centre-screen trace to `Actors`.
        if (command == "legacy.WBP_AMSE.Button_87") {
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            SDK::FHitResult hit{};
            SDK::AActor* actor = ActorCardCrosshairTrace(world, controller, &hit)
                ? hit.Actor.Get() : nullptr;
            if (!native::IsLiveActor(actor, world)) {
                return Fail("crosshair_actor_not_found");
            }
            gState.amseRecords.push_back(captureActorRecord(actor));
            ++gState.amseRevision;
            return Ok("\"actor_name\":\"" + JsonEscape(actor->GetName()) + "\"");
        }

        // Button_88: remove selected entry only.
        // Button_85: destroy selected live Actor and remove the entry.
        if (command == "legacy.WBP_AMSE.Button_88" ||
            command == "legacy.WBP_AMSE.Button_85") {
            AMSERecord* selected = selectedActorRecord();
            if (!selected) return Fail("amse_selection_index_invalid");
            if (command == "legacy.WBP_AMSE.Button_85" &&
                native::IsLiveActor(selected->actor, world)) {
                selected->actor->K2_DestroyActor();
            }
            gState.amseRecords.erase(gState.amseRecords.begin() + index);
            ++gState.amseRevision;
            return Ok();
        }

        // Button_10 (销毁A): store the selected Actor's soft-object path in
        // DELACTORS, disable replication, destroy it, and remove it from Actors.
        if (command == "legacy.WBP_AMSE.Button_10") {
            AMSERecord* selected = selectedActorRecord();
            if (!selected || !native::IsLiveActor(selected->actor, world)) {
                return Fail("amse_actor_not_live");
            }
            const std::string actorPath = SoftObjectReferencePath(selected->actor);
            if (!actorPath.empty()) gState.amseDeleteActors.push_back(actorPath);
            selected->actor->SetReplicates(false);
            selected->actor->K2_DestroyActor();
            gState.amseRecords.erase(gState.amseRecords.begin() + index);
            ++gState.amseRevision;
            return Ok("\"delete_path\":\"" + JsonEscape(actorPath) + "\"");
        }

        // Button_90 destroys every Actor tracked by `Actors` and then clears
        // the array. Button_89 clears the array without touching the world.
        if (command == "legacy.WBP_AMSE.Button_90" ||
            command == "legacy.WBP_AMSE.Button_89") {
            const bool destroyActors = command == "legacy.WBP_AMSE.Button_90";
            const std::size_t count = gState.amseRecords.size();
            if (destroyActors) {
                for (AMSERecord& record : gState.amseRecords) {
                    if (native::IsLiveActor(record.actor, world)) {
                        record.actor->K2_DestroyActor();
                    }
                }
            }
            gState.amseRecords.clear();
            ++gState.amseRevision;
            return Ok("\"affected\":" + std::to_string(count));
        }

        // Two-point operations use the exact native equivalent of the original
        // BoxOverlapActors graph and explicitly exclude BPCharacter_Demo_C.
        if (command == "legacy.WBP_AMSE.Button_2" ||
            command == "legacy.WBP_AMSE.Button_3" ||
            command == "legacy.WBP_AMSE.Button_4") {
            if (!gState.savedLocations.contains(-100) ||
                !gState.savedLocations.contains(-101)) {
                return Fail("amse_points_a_b_not_captured");
            }
            std::vector<SDK::AActor*> actors = ActorsBetweenAMSEPoints(world);
            int affected = 0;
            for (SDK::AActor* actor : actors) {
                if (!native::IsLiveActor(actor, world)) continue;
                if (command == "legacy.WBP_AMSE.Button_4") {
                    gState.amseRecords.push_back(captureActorRecord(actor));
                } else {
                    if (command == "legacy.WBP_AMSE.Button_3") {
                        const std::string pathValue = SoftObjectReferencePath(actor);
                        if (!pathValue.empty()) {
                            gState.amseDeleteActors.push_back(pathValue);
                        }
                        actor->SetReplicates(false);
                    }
                    actor->K2_DestroyActor();
                }
                ++affected;
            }
            if (command != "legacy.WBP_AMSE.Button_2" || affected > 0) {
                ++gState.amseRevision;
            }
            return Ok("\"affected\":" + std::to_string(affected));
        }

        // Button_6 moves the selected Actor to A but keeps it in Actors.
        // Button_5 (移动A) records the Actor soft path + point A in the
        // MoveActors/MoveTransform arrays, moves it, then removes it from Actors.
        if (command == "legacy.WBP_AMSE.Button_6" ||
            command == "legacy.WBP_AMSE.Button_5") {
            if (!gState.savedLocations.contains(-100)) {
                return Fail("amse_point_a_not_captured");
            }
            AMSERecord* selected = selectedActorRecord();
            if (!selected || !native::IsLiveActor(selected->actor, world)) {
                return Fail("amse_actor_not_live");
            }
            SDK::AActor* actor = selected->actor;
            const SDK::FVector destination = gState.savedLocations[-100];
            const std::string actorPath = SoftObjectReferencePath(actor);
            SDK::FHitResult hit{};
            actor->K2_SetActorLocation(destination, false, &hit, true);
            if (command == "legacy.WBP_AMSE.Button_5") {
                if (!actorPath.empty()) {
                    gState.amseMoveRecords.push_back({
                        actorPath,
                        SDK::UKismetMathLibrary::MakeTransform(
                            actor->K2_GetActorLocation(), actor->K2_GetActorRotation(),
                            actor->GetActorScale3D())});
                }
                gState.amseRecords.erase(gState.amseRecords.begin() + index);
            } else {
                selected->transform = SDK::UKismetMathLibrary::MakeTransform(
                    actor->K2_GetActorLocation(), actor->K2_GetActorRotation(),
                    actor->GetActorScale3D());
            }
            ++gState.amseRevision;
            return Ok("\"move_path\":\"" + JsonEscape(actorPath) +
                "\",\"destination\":" + JsonVector(destination));
        }

        // Save/load AMSE V4. It still preserves the authored Actor/Delete/Move
        // arrays, but Actor entries now also persist safe reflected variables,
        // base Actor/component state, attachment relationships and physics.
        if (command == "legacy.WBP_AMSE.Button_86" ||
            command == "legacy.WBP_AMSE.Button_84") {
            const bool save = command == "legacy.WBP_AMSE.Button_86";
            const std::string rawName = ReadString(
                request, save ? "EditableTextBox" : "EditableTextBox_92",
                "AMSE_Default");
            const std::string name = SanitizeRuntimeFileName(rawName, "AMSE_Default");
            const auto path = RuntimeDataPath("AMSE") / (name + ".amse");
            if (save) {
                return SaveNativeAMSEFile(path, world)
                    ? Ok("\"file\":\"" + JsonEscape(path.string()) + "\"")
                    : Fail("amse_save_failed");
            }
            if (!LoadNativeAMSEFile(path, world, true)) {
                return Fail("amse_file_not_found_or_invalid");
            }
            ++gState.amseRevision;
            return Ok("\"actors\":" + std::to_string(gState.amseRecords.size()) +
                ",\"delete_records\":" +
                std::to_string(gState.amseDeleteActors.size()) +
                ",\"move_records\":" +
                std::to_string(gState.amseMoveRecords.size()));
        }

        // Upgrade old AMB (ActorClass + ActorTransform only) to the current
        // native AMSE file. The authored UI names the source first and target
        // second. Prefer `.amb`; accept the first rewrite's `.amse` only as a
        // compatibility fallback.
        if (command == "legacy.WBP_AMSE.Button_9") {
            const std::string sourceName = SanitizeRuntimeFileName(
                ReadString(request, "EditableTextBox_1", "AMB_Default"),
                "AMB_Default");
            const std::string targetName = SanitizeRuntimeFileName(
                ReadString(request, "EditableTextBox_2", "AMSE_Default"),
                "AMSE_Default");
            const auto directory = RuntimeDataPath("AMSE");
            auto sourcePath = directory / (sourceName + ".amb");
            if (!std::filesystem::exists(sourcePath)) {
                const auto compatibilityPath = directory / (sourceName + ".amse");
                if (std::filesystem::exists(compatibilityPath)) {
                    sourcePath = compatibilityPath;
                }
            }
            if (!LoadNativeAMSEFile(sourcePath, world, false)) {
                return Fail("amb_source_not_found_or_invalid");
            }
            // AMB has no delete/move arrays. Discard any compatibility fields
            // read from a malformed/old native file before writing AMSE.
            gState.amseDeleteActors.clear();
            gState.amseMoveRecords.clear();
            const auto targetPath = directory / (targetName + ".amse");
            if (!SaveNativeAMSEFile(targetPath, world)) {
                return Fail("amse_upgrade_save_failed");
            }
            ++gState.amseRevision;
            return Ok("\"source\":\"" + JsonEscape(sourcePath.string()) +
                "\",\"target\":\"" + JsonEscape(targetPath.string()) + "\"");
        }

        if (command == "legacy.WBP_AMSE.Button_114") {
            const std::string saveName = SanitizeRuntimeFileName(
                ReadString(request, "EditableTextBox_4", "AMSE_Default"),
                "AMSE_Default");
            const std::string mapName = ReadString(request, "地图_1");
            gState.autoLoads.push_back({saveName, mapName});
            ++gState.autoLoadRevision;
            SaveAMSEAutoLoadConfig();
            return Ok();
        }
        if (command == "legacy.WBP_AMSE.Button_115") {
            const int entry = ReadInt(request, "entry_index", -1);
            if (entry < 0 || entry >= static_cast<int>(gState.autoLoads.size())) {
                return Fail("autoload_index_invalid");
            }
            gState.autoLoads.erase(gState.autoLoads.begin() + entry);
            ++gState.autoLoadRevision;
            SaveAMSEAutoLoadConfig();
            return Ok();
        }
        if (command == "legacy.WBP_AMSE.CheckBox_111") {
            gState.amseAutoLoad = ReadBool(
                request, "enabled", ReadBool(request, "CheckBox_111", false));
            gState.toggles[command] = gState.amseAutoLoad;
            SaveAMSEAutoLoadConfig();
            return Ok("\"enabled\":" +
                std::string(gState.amseAutoLoad ? "true" : "false"));
        }
    }

    return Fail("unsupported_native_actor_command: " + command);
}


std::wstring MciErrorText(MCIERROR code) {
    if (code == 0) return {};
    wchar_t buffer[512]{};
    return mciGetErrorStringW(code, buffer, static_cast<UINT>(std::size(buffer)))
        ? std::wstring(buffer) : std::wstring(L"unknown MCI error");
}

GameTaskResult PlayLocalAudio(const std::string& utf8Path) {
    if (utf8Path.empty()) return Fail("music_path_missing");
    const std::wstring path = Utf8ToWide(utf8Path);
    if (path.empty()) return Fail("music_path_invalid_utf8");
    mciSendStringW(L"stop SEMOD4_LOCAL_AUDIO", nullptr, 0, nullptr);
    mciSendStringW(L"close SEMOD4_LOCAL_AUDIO", nullptr, 0, nullptr);
    std::wstring escaped = path;
    std::size_t position = 0;
    while ((position = escaped.find(L'"', position)) != std::wstring::npos) {
        escaped.insert(position, 1, L'"');
        position += 2;
    }
    const std::wstring openCommand =
        L"open \"" + escaped + L"\" alias SEMOD4_LOCAL_AUDIO";
    MCIERROR result = mciSendStringW(openCommand.c_str(), nullptr, 0, nullptr);
    if (result != 0) {
        return Fail("mci_open_failed: " + std::to_string(result));
    }
    result = mciSendStringW(
        L"play SEMOD4_LOCAL_AUDIO repeat", nullptr, 0, nullptr);
    if (result != 0) {
        mciSendStringW(L"close SEMOD4_LOCAL_AUDIO", nullptr, 0, nullptr);
        return Fail("mci_play_failed: " + std::to_string(result));
    }
    gState.localAudioPath = utf8Path;
    gState.localAudioPlaying = true;
    return Ok("\"path\":\"" + JsonEscape(utf8Path) + "\"");
}

GameTaskResult StopLocalAudio() {
    const MCIERROR stopResult =
        mciSendStringW(L"stop SEMOD4_LOCAL_AUDIO", nullptr, 0, nullptr);
    const MCIERROR closeResult =
        mciSendStringW(L"close SEMOD4_LOCAL_AUDIO", nullptr, 0, nullptr);
    gState.localAudioPlaying = false;
    gState.localAudioPath.clear();
    if (stopResult != 0 && closeResult != 0) {
        return Fail("mci_stop_failed: " + std::to_string(stopResult));
    }
    return Ok();
}

GameTaskResult ExecuteOtherCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    native::PlayerHandle target = SelectedPlayer(request);

    if (command ==
        "legacy.WBP_SEMOD_OtherMenu.ComboBoxString.OnSelectionChanged") {
        // The authored selection event copies the selected preset into the
        // adjacent edit box. Python mirrors that visual behaviour; retain the
        // index here so remove/execute commands use the same authoritative
        // selection even when the list is refreshed asynchronously.
        const int requested = ReadInt(
            request, "preset_index", ReadInt(request, "value", -1));
        gState.messagePresetSelectedIndex =
            (requested >= 0 &&
             requested < static_cast<int>(gState.messagePresets.size()))
                ? requested : -1;
        const std::string selected =
            gState.messagePresetSelectedIndex >= 0
                ? gState.messagePresets[
                    static_cast<std::size_t>(gState.messagePresetSelectedIndex)]
                : std::string{};
        bool sent = false;
        if (!selected.empty()) {
            native::PlayerHandle local = native::LocalPlayer(world);
            sent = SubmitChatMessageNative(
                world, local, native::PlayerName(local), selected);
        }
        return Ok("\"message_preset_selected_index\":" +
                  std::to_string(gState.messagePresetSelectedIndex) +
                  ",\"message_preset_selected\":\"" +
                  JsonEscape(selected) + "\"" +
                  ",\"sent\":" + (sent ? "true" : "false"));
    }

    if (command == "legacy.WBP_SEMOD_OtherMenu.SpinBox_72.OnValueChanged") {
        gState.hotkeyFlightDistance = static_cast<int>(std::trunc(ReadFloat(
            request, "value", ReadFloat(
                request, "SpinBox_72", static_cast<float>(gState.hotkeyFlightDistance)))));
        return Ok("\"hotkey_flight_distance\":" +
                  std::to_string(gState.hotkeyFlightDistance));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.SpinBox.OnValueChanged") {
        const int requested = std::clamp(static_cast<int>(std::lround(ReadFloat(
            request, "value", ReadFloat(
                request, "SpinBox", static_cast<float>(gState.maxJoinPlayers))))),
            1, 255);
        SDK::AGameSession* session = nullptr;
        SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
        if (gameMode) session = gameMode->GameSession;
        if (!session) {
            SDK::AActor* actor = SDK::UGameplayStatics::GetActorOfClass(
                world, SDK::AGameSession::StaticClass());
            if (actor && actor->IsA(SDK::AGameSession::StaticClass())) {
                session = static_cast<SDK::AGameSession*>(actor);
            }
        }
        if (!session) return Fail("GameSession_not_found");
        // MaxPlayers is exposed as read-only in the generated SDK. The
        // Blueprint deliberately writes it through reflection.
        SDK::UKismetSystemLibrary::SetIntPropertyByName(
            session, FNameFromUtf8("MaxPlayers"), requested);
        gState.maxJoinPlayers = requested;
        return Ok("\"other_max_players\":" + std::to_string(requested));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.SpinBox_1.OnValueChanged") {
        gState.timedMessageInterval = std::max(0.05f, ReadFloat(
            request, "value", ReadFloat(
                request, "SpinBox_1", gState.timedMessageInterval)));
        if (gState.timedMessage) gState.lastTimedMessageAt = 0.0;
        return Ok("\"timed_message_interval\":" +
                  std::to_string(gState.timedMessageInterval));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.SpinBox_21.OnValueChanged") {
        gState.timedMessageDuration = std::max(0.0f, ReadFloat(
            request, "value", ReadFloat(
                request, "SpinBox_21", gState.timedMessageDuration)));
        return Ok("\"timed_message_duration\":" +
                  std::to_string(gState.timedMessageDuration));
    }
    if (command ==
        "legacy.WBP_SEMOD_OtherMenu.EditableTextBox_5.OnTextChanged") {
        gState.timedMessageText = ReadString(
            request, "text", ReadString(request, "EditableTextBox_5"));
        return Ok("\"timed_message_text\":\"" +
                  JsonEscape(gState.timedMessageText) + "\"");
    }
    if (command ==
        "legacy.WBP_SEMOD_OtherMenu.EditableTextBox_3.OnTextChanged") {
        gState.otherCopyContent = ReadString(
            request, "text", ReadString(request, "EditableTextBox_3"));
        return Ok("\"other_copy_content\":\"" +
                  JsonEscape(gState.otherCopyContent) + "\"");
    }
    if (command ==
        "legacy.WBP_SEMOD_OtherMenu.EditableTextBox_4.OnTextChanged") {
        gState.otherFilePath = ReadString(
            request, "text", ReadString(request, "EditableTextBox_4"));
        return Ok("\"other_file_path\":\"" +
                  JsonEscape(gState.otherFilePath) + "\"");
    }
    if (command ==
        "legacy.WBP_SEMOD_OtherMenu.EditableTextBox_6.OnTextChanged") {
        gState.otherAudioPath = ReadString(
            request, "text", ReadString(request, "EditableTextBox_6"));
        return Ok("\"other_audio_path\":\"" +
                  JsonEscape(gState.otherAudioPath) + "\"");
    }

    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_157") {
        // Exact WBP_SEMOD_OtherMenu.Button_157 -> ALLSHTEXT(TSMESSAGE, XTIME).
        const std::string text = ReadString(
            request, "TSMESSAGE", ReadString(request, "EditableTextBox_5"));
        const float duration = std::max(0.0f, ReadFloat(
            request, "XTIME", ReadFloat(request, "SpinBox_21", 3.0f)));
        BroadcastSubtitle(world, text, duration);
        return Ok("\"subtitle_duration\":" + std::to_string(duration));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_12") {
        // SpinBox_1 owns the timer interval while SpinBox_21 owns XTIME,
        // the subtitle display duration. They are separate authored values.
        gState.timedMessage = ToggleValue(command, request);
        gState.timedMessageInterval = std::max(0.05f, ReadFloat(
            request, "SpinBox_1", gState.timedMessageInterval));
        gState.timedMessageDuration = std::max(0.0f, ReadFloat(
            request, "XTIME", ReadFloat(
                request, "SpinBox_21", gState.timedMessageDuration)));
        gState.timedMessageText = ReadString(
            request, "TSMESSAGE", ReadString(
                request, "EditableTextBox_5", gState.timedMessageText));
        if (gState.timedMessage) gState.lastTimedMessageAt = 0.0;
        return Ok(std::string("\"enabled\":") +
                  (gState.timedMessage ? "true" : "false") +
                  ",\"interval\":" +
                  std::to_string(gState.timedMessageInterval) +
                  ",\"duration\":" +
                  std::to_string(gState.timedMessageDuration));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_14") {
        const std::string text = ReadString(request, "EditableTextBox_2");
        if (text.empty()) return Fail("message_preset_empty");
        gState.messagePresets.push_back(text);
        return Ok("\"count\":" + std::to_string(gState.messagePresets.size()));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_15") {
        int index = ReadInt(
            request, "preset_index",
            ReadInt(request, "ComboBoxString",
                    gState.messagePresetSelectedIndex));
        if (index < 0 || index >= static_cast<int>(gState.messagePresets.size()))
            return Fail("message_preset_index_invalid");
        gState.messagePresets.erase(gState.messagePresets.begin() + index);
        if (gState.messagePresets.empty()) {
            gState.messagePresetSelectedIndex = -1;
        } else {
            gState.messagePresetSelectedIndex = std::min(
                index, static_cast<int>(gState.messagePresets.size()) - 1);
        }
        return Ok("\"message_preset_selected_index\":" +
                  std::to_string(gState.messagePresetSelectedIndex));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_94") {
        // Exact Blueprint path: first WB_Chat_C widget, FS_ChatMessage with
        // user-supplied sender/message and local controller UniqueNetId, then
        // Submit_Chat_Message. Do not replace this with ClientMessage.
        const std::string sender = ReadString(request, "EditableTextBox_64");
        const std::string message = ReadString(request, "EditableTextBox_1");
        SDK::APlayerController* controller =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        if (!controller) return Fail("player_controller_0_not_found");
        native::PlayerHandle local{
            0, controller->PlayerState, controller->K2_GetPawn(), controller, true};
        if (!SubmitChatMessageNative(world, local, sender, message)) {
            return Fail("wb_chat_widget_not_found");
        }
        return Ok();
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_95") {
        // Exact Blueprint path: remove every WB_ChatMessage_C widget from its
        // parent. ConsoleCommand("Clear") is not equivalent.
        const int removed = RemoveWidgetsByClassName(world, "WB_ChatMessage_C");
        return Ok("\"widgets_removed\":" + std::to_string(removed));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_96") {
        const bool visible = ReadBool(request, "enabled", true);
        gState.chatVisible = visible;
        gState.toggles[command] = visible;
        const int changed = SetChatVisibility(world, visible);
        return Ok(std::string("\"chat_visible\":") +
                  (visible ? "true" : "false") +
                  ",\"hidden\":" + (!visible ? "true" : "false") +
                  ",\"widgets_changed\":" + std::to_string(changed));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button") {
        const bool enabled = ToggleValue(command, request);
        return Ok(std::string("\"actor_card_visible\":") + (enabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.CheckBox_415") {
        gState.canFlareEntities = ReadBool(
            request, "enabled", ReadBool(request, "CheckBox_415", false));
        gState.toggles[command] = gState.canFlareEntities;
        if (native::IsLiveActor(gState.flareOtherPlayerController, world)) {
            (void)native::SetBoolProperty(
                gState.flareOtherPlayerController, kAllowEntityPropertyName,
                gState.canFlareEntities);
        }
        return Ok(std::string("\"can_launch_entities\":") +
                  (gState.canFlareEntities ? "true" : "false"));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_10" ||
        command == "legacy.WBP_SEMOD_OtherMenu.Button_1" ||
        command == "legacy.WBP_SEMOD_OtherMenu.Button_2" ||
        command == "legacy.WBP_SEMOD_OtherMenu.Button_11") {
        const bool enabled = ToggleValue(command, request);
        if (command == "legacy.WBP_SEMOD_OtherMenu.Button_1") {
            native::PlayerHandle local = V3GameplayPlayerHandle(world, 0);
            if (enabled && local.state) {
                // WBP_SEMOD_OtherMenu: save original name, NameLen and CurrentName,
                // set the delete/shrink state, then start a 1.0 s looping timer.
                gState.typewriterOriginalName = native::PlayerName(local);
                gState.typewriterCursor = Utf8CharacterCount(gState.typewriterOriginalName);
                gState.typewriterShrinking = true;
                gState.lastTypewriterAt = MonotonicSeconds();
            } else if (!enabled && !gState.typewriterOriginalName.empty()) {
                SetPlayerNameNative(world, local, gState.typewriterOriginalName);
                gState.typewriterOriginalName.clear();
                gState.typewriterCursor = 0;
                gState.typewriterShrinking = true;
            }
        }
        if (command == "legacy.WBP_SEMOD_OtherMenu.Button_2" && enabled) {
            // RGB may be enabled before the skin ComboBox is opened. Build the
            // same GetAllInstancesOf<UCostume>() catalog used by the ComboBox.
            if (!RefreshCostumeCatalogProtected() ||
                gState.costumeObjects.empty()) {
                gState.toggles[command] = false;
                return Fail("costume_catalog_empty");
            }
            gState.rgbCostumeIndex = 0;
            gState.lastRgbAt = MonotonicSeconds();
        }
        if (command == "legacy.WBP_SEMOD_OtherMenu.Button_11" && enabled) {
            gState.lastInfiniteFireAt = MonotonicSeconds();
        }
        if (command == "legacy.WBP_SEMOD_OtherMenu.Button_10") {
            if (enabled) {
                if (!SpawnFlareOtherPlayerController(world)) {
                    gState.toggles[command] = false;
                    return Fail("BP_Flare_OtherPlayerFLY_Controller_spawn_failed");
                }
            } else {
                DestroyFlareOtherPlayerController(world);
                DestroyAllFlareProjectiles(world);
            }
        }
        gState.toggles[command] = enabled;
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_9") {
        // Exact BOOM graph: GetAllActorsOfClass(BP_FireworkProjectile_C),
        // then destroy every array element immediately.
        SDK::TArray<SDK::AActor*> fireworkActors;
        SDK::UGameplayStatics::GetAllActorsOfClass(
            world, SDK::ABP_FireworkProjectile_C::StaticClass(), &fireworkActors);
        int destroyed = 0;
        for (int i = 0; i < fireworkActors.Num(); ++i) {
            if (!fireworkActors.IsValidIndex(i) || !fireworkActors[i]) continue;
            fireworkActors[i]->K2_DestroyActor();
            ++destroyed;
        }
        return Ok("\"destroyed\":" + std::to_string(destroyed));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_4") {
        // Exact V2 dependency graph: GetPlayerController(0) feeds
        // FindSessionsAdvanced. Do not use the reordered native player cache.
        SDK::APlayerController* controller0 =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        if (!controller0) return Fail("local_player_controller_not_found");

        // Preserve the authored AdvancedSessions search call exactly: 999,
        // non-LAN, all servers, lobbies enabled, no extra filters.  A parallel
        // Steamworks result collector supplies the same results to Python
        // without needing the removed WBP callback object.
        SDK::TArray<SDK::FSessionsSearchSetting> filters;
        SDK::UFindSessionsCallbackProxyAdvanced* proxy =
            SDK::UFindSessionsCallbackProxyAdvanced::FindSessionsAdvanced(
                world, controller0, 999, false,
                SDK::EBPServerPresenceSearchType::AllServers,
                filters, false, false, false, true, 0);
        if (!proxy) return Fail("find_sessions_proxy_creation_failed");
        proxy->Activate();

        // Keep the last complete catalog visible while Steam performs the
        // asynchronous search. Clearing here made the first follow-up state
        // response empty; the Fluent combo then retained only its raw lobby-id
        // userData and appeared blank/ID-only after selection.
        steam_lobby::RequestLobbyList(999, [](std::vector<steam_lobby::LobbyInfo> lobbies) {
            std::vector<std::string> ids;
            std::vector<std::string> labels;
            ids.reserve(lobbies.size());
            labels.reserve(lobbies.size());
            for (const auto& lobby : lobbies) {
                const std::string id = std::to_string(lobby.lobbyId);
                std::string name = !lobby.lobbyName.empty()
                    ? lobby.lobbyName
                    : (!lobby.ownerName.empty() ? lobby.ownerName : id);
                std::ostringstream label;
                if (!name.empty() && name != id) label << name << " | ";
                label << "会话ID: " << id << " | 人数: " << lobby.memberCount;
                if (lobby.memberLimit > 0) label << '/' << lobby.memberLimit;
                ids.push_back(id);
                labels.push_back(label.str());
            }
            // Publish aligned label/value arrays atomically. QueryRuntimeOptions
            // can never observe a half-filled catalog.
            std::lock_guard<std::mutex> lock(gSessionCatalogMutex);
            gState.sessionIds = std::move(ids);
            gState.sessionLabels = std::move(labels);
        });
        return Ok("\"sessions_refresh_started\":true");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_5") {
        // Original Blueprint joins the selected FindSessions result.  The
        // Blueprint widget has been removed, so the selected combo value is
        // the corresponding Steam lobby id captured above. Join it through
        // the same Steam subsystem already owned by the game.
        const std::string session = ReadString(request, "ComboBoxString_3");
        const std::uint64_t lobbyId = ParseLobbyIdText(session);
        if (lobbyId == 0) return Fail("session_id_invalid");
        steam_lobby::JoinLobby(lobbyId, [](bool ok, std::string error, steam_lobby::LobbyInfo) {
            if (!ok) {
                LogError("Join lobby failed: %s", error.c_str());
            }
        });
        return Ok("\"join_started\":true,\"lobby_id\":\"" +
                  JsonEscape(session) + "\"");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_6") {
        SDK::FString sessionId;
        SDK::UAdvancedSessionsLibrary::GetCurrentSessionID_AsString(world, &sessionId);
        const std::string id = sessionId.ToString();
        const std::string uri = "steam://joinlobby/1943950/" + id;
        return Ok("\"session_id\":\"" + JsonEscape(id) +
                  "\",\"session_uri\":\"" + JsonEscape(uri) + "\"");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_19") {
        SDK::FString sessionId;
        SDK::UAdvancedSessionsLibrary::GetCurrentSessionID_AsString(world, &sessionId);
        const std::string uri = "steam://joinlobby/1943950/" + sessionId.ToString();
        return CopyUtf8ToClipboard(uri) ? Ok("\"copied\":true")
                                        : Fail("clipboard_copy_failed");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_16") {
        const std::string text = ReadString(
            request, "EditableTextBox_3", ReadString(
                request, "CopyContent", gState.otherCopyContent));
        return CopyUtf8ToClipboard(text) ? Ok("\"copied\":true")
                                         : Fail("clipboard_copy_failed");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_7") {
        // EditableTextBox contains only the lobby id. The Blueprint always
        // prefixes the fixed Backrooms app id URI before LaunchURL.
        const std::string lobbyId = ReadString(request, "EditableTextBox");
        if (lobbyId.empty()) return Fail("lobby_id_missing");
        if (std::find(gState.sessionIds.begin(), gState.sessionIds.end(), lobbyId) ==
            gState.sessionIds.end()) {
            gState.sessionIds.push_back(lobbyId);
            gState.sessionLabels.push_back(
                "会话ID: " + lobbyId + " | 人数: 未知");
        }
        const std::wstring wide = Utf8ToWide(
            "steam://joinlobby/1943950/" + lobbyId);
        if (wide.empty()) return Fail("join_uri_invalid_utf8");
        HINSTANCE result = ShellExecuteW(
            nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<std::uintptr_t>(result) > 32
            ? Ok() : Fail("launch_join_lobby_uri_failed");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_22") {
        const std::string value = ReadString(request, "EditableTextBox_7");
        if (value.empty()) return Fail("steam_command_value_missing");
        // Exact V2 dependency graph: ExecuteConsoleCommand receives
        // GameplayStatics.GetPlayerController(0).
        SDK::APlayerController* controller0 =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        if (!controller0) return Fail("local_player_controller_not_found");
        SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
            world, FStringFromUtf8("open steam." + value), controller0);
        return Ok();
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_13") {
        // The Blueprint spawned SECOMMAND_EDITOR. Python now opens a standalone
        // FluentWindow and executes the same controlled DSL planner as OpenClaw.
        return Ok("\"open_local_editor\":true");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_18") {
        const std::string filePath = ReadString(
            request, "SaveFile", ReadString(
                request, "EditableTextBox_4", gState.otherFilePath));
        if (filePath.empty()) return Fail("run_file_path_missing");
        const std::wstring wide = Utf8ToWide("file:///" + filePath);
        if (wide.empty()) return Fail("run_file_path_invalid_utf8");
        HINSTANCE result = ShellExecuteW(
            nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<std::uintptr_t>(result) > 32
            ? Ok() : Fail("run_file_failed");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_17") {
        const std::string filePath = ReadString(
            request, "SaveFile", ReadString(
                request, "EditableTextBox_4", gState.otherFilePath));
        const std::string content = ReadString(
            request, "CopyContent", ReadString(
                request, "EditableTextBox_3", gState.otherCopyContent));
        if (filePath.empty()) return Fail("write_file_path_missing");
        std::ofstream file(filePath, std::ios::binary | std::ios::trunc);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        return file ? Ok() : Fail("write_test_failed");
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_20") {
        return PlayLocalAudio(ReadString(
            request, "EditableTextBox_6", gState.otherAudioPath));
    }
    if (command == "legacy.WBP_SEMOD_OtherMenu.Button_21") {
        return StopLocalAudio();
    }

    return Fail("unsupported_native_other_command: " + command);
}

bool ExecutePlayer0ConsoleCommands(
    SDK::UWorld* world,
    const wchar_t* const* commands,
    std::size_t count) {
    if (!world || !commands || count == 0) return false;
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, 0);
    if (!controller) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (!commands[i] || !*commands[i]) continue;
        SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
            world, SDK::FString(commands[i]), controller);
    }
    return true;
}

bool ApplyPerformanceOptimization(SDK::UWorld* world) {
    static constexpr const wchar_t* kCommands[] = {
        L"r.RHIThreadEnabled=0",
        L"r.CommandListShared=0",
        L"r.AsyncCompute=0",
        L"r.AsyncPipelineCompile=0",
        L"r.PreRenderDistance=0",
        L"r.MaxQueuedFrames=1",
        L"r.D3D11.MaxFrameLatency=1",
        L"r.DX11.DynamicLatency=0"};
    return ExecutePlayer0ConsoleCommands(
        world, kCommands, std::size(kCommands));
}

bool ApplyMaximumGraphics(SDK::UWorld* world) {
    static constexpr const wchar_t* kCommands[] = {
        L"r.ViewDistanceScale=2.0",
        L"r.DetailMode=2",
        L"r.ShadowQuality=5",
        L"r.ReflectionQuality=4",
        L"r.SSR.Quality=4",
        L"r.AmbientOcclusionQuality=4",
        L"r.PostProcessAAQuality=6",
        L"r.BloomQuality=4",
        L"r.MaxAnisotropy=16",
        L"r.Streaming.PoolSize=4096"};
    return ExecutePlayer0ConsoleCommands(
        world, kCommands, std::size(kCommands));
}

void ExecuteMultiplayerRoomCreateHelper(SDK::UWorld* world) {
    if (!world) return;
    const double now = MonotonicSeconds();
    if (now - gState.lastMaxPlayersActorEnsureAt < 1.0) return;
    gState.lastMaxPlayersActorEnsureAt = now;

    // ModActor creates this authored helper for the multiplayer-room option in
    // MainMenuMap. Do not leave a force-16 helper running in gameplay worlds.
    const std::string levelName =
        SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
    if (levelName != "MainMenuMap") return;

    // Do not touch UI_Menu_ModeSelection, Slider_MaxPlayers, ProgressBar, or
    // MaxPlayers from the DLL. The authored BP_MaxPlayersForce16_C owns that
    // graph and its delegates; native writes here made the widget unresponsive.
    constexpr const char* kMaxPlayersForceClassPath =
        "/Game/Mods/SEMOD_P/SetMaxPlayers/"
        "BP_MaxPlayersForce16.BP_MaxPlayersForce16_C";

    if (native::IsLiveActor(gState.maxPlayersForceActor, world) &&
        gState.maxPlayersForceActor->Class &&
        gState.maxPlayersForceActor->Class->GetName() ==
            "BP_MaxPlayersForce16_C") {
        return;
    }
    gState.maxPlayersForceActor = nullptr;

    if (SDK::AActor* existing =
            native::FindFirstActorByClassName(world, "BP_MaxPlayersForce16_C")) {
        gState.maxPlayersForceActor = existing;
        return;
    }

    SDK::AActor* spawned = native::SpawnActor(
        world,
        kMaxPlayersForceClassPath,
        SDK::FVector{0.0f, 0.0f, 0.0f},
        SDK::FRotator{0.0f, 0.0f, 0.0f},
        SDK::FVector{1.0f, 1.0f, 1.0f},
        nullptr);
    if (!spawned) {
        LogWarning("Failed to spawn authored BP_MaxPlayersForce16_C for world %s.",
            world->GetName().c_str());
        return;
    }
    gState.maxPlayersForceActor = spawned;
    LogInfo("Spawned authored BP_MaxPlayersForce16_C for world %s.",
        world->GetName().c_str());
}

void ProcessDeathSlideTransition(SDK::UWorld* world) {
    if (!world) return;
    const double now = MonotonicSeconds();

    SDK::AActor* deathSlide = gState.deathSlideActor;
    if (!native::IsLiveActor(deathSlide, world)) {
        gState.deathSlideActor = nullptr;
        if (gState.deathSlideResolveComplete ||
            now - gState.lastDeathSlideResolveAt < 1.0) {
            return;
        }
        gState.lastDeathSlideResolveAt = now;

        // Resolve once for DLL injection after BeginPlay. Future streamed or
        // spawned instances are captured by the ReceiveBeginPlay hook below,
        // so an empty room never performs a whole-world scan every 100 ms.
        SDK::UClass* deathSlideClass =
            SDK::UObject::FindClassFast("BP_DeathSlide_C");
        if (deathSlideClass &&
            deathSlideClass->IsSubclassOf(SDK::AActor::StaticClass())) {
            deathSlide = SDK::UGameplayStatics::GetActorOfClass(
                world, deathSlideClass);
            if (native::IsLiveActor(deathSlide, world)) {
                gState.deathSlideActor = deathSlide;
            } else {
                deathSlide = nullptr;
            }
        }
        gState.deathSlideResolveComplete = true;
    }
    if (!deathSlide) return;
    if (now - gState.lastDeathSlideAt < 0.10) return;
    gState.lastDeathSlideAt = now;

    // ModActor.滑梯判断 (project JSON entry point 17449):
    // GetActorOfClass(BP_DeathSlide_C), loop every PlayerController, require
    // K2_GetPawn().GetClass() == BP_SlidingPlayer_C and DeathSlide.IsOpen,
    // then MP_GameMode.LoadLevel(Level974, false, false). This is independent
    // from BP_MaxPlayersForce16 and must never share its checkbox/handler.
    bool isOpen = false;
    if (!native::GetBoolProperty(deathSlide, "IsOpen", &isOpen) || !isOpen) {
        return;
    }

    bool slidingPlayerFound = false;
    for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
        SDK::APawn* pawn = controller ? controller->K2_GetPawn() : nullptr;
        if (!pawn || !pawn->Class) continue;
        if (pawn->Class->GetName() == "BP_SlidingPlayer_C") {
            slidingPlayerFound = true;
            break;
        }
    }
    if (!slidingPlayerFound) return;

    SDK::AActor* gameModeActor = SDK::UGameplayStatics::GetActorOfClass(
        world, SDK::AMP_GameMode_C::StaticClass());
    if (!gameModeActor ||
        !gameModeActor->IsA(SDK::AMP_GameMode_C::StaticClass())) {
        return;
    }
    static_cast<SDK::AMP_GameMode_C*>(gameModeActor)->LoadLevel(
        FNameFromUtf8("Level974"), false, false);
}

void EnsureAddPlayerWActor(SDK::UWorld* world) {
    if (!world) return;
    const double now = MonotonicSeconds();
    if (now - gState.lastAddPlayerActorEnsureAt < 1.0) return;
    gState.lastAddPlayerActorEnsureAt = now;

    // BP_AddPlayerW is authored for every post-menu world.  SplashScreenMap
    // and MainMenuMap are the only excluded levels; spawning it there makes
    // the authored lifecycle tear it down and this watchdog recreate it every
    // second, producing the old spam:
    //   "Spawned authored BP_AddPlayerW_C for world MainMenuMap."
    // Match the original ModActor/BP contract exactly: ensure one instance in
    // every world except those two menu/startup maps.  ResetWorldBoundRuntimeState
    // clears the cached pointer on travel, so no cross-world Actor reuse is
    // permitted.
    const std::string levelName =
        SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
    if (levelName == "SplashScreenMap" || levelName == "MainMenuMap") {
        gState.addPlayerWActor = nullptr;
        return;
    }

    // The DLL must not edit W_Lobby_PlayerList or W_VOIP_PlayerList. The
    // authored BP_AddPlayerW_C owns Refresh/RefreshPlayerList, Entry
    // creation/removal and VOIP synchronization. Ensure one instance in every
    // eligible post-menu world;
    // ResetWorldBoundRuntimeState invalidates this pointer on travel.
    constexpr const char* kAddPlayerWClassPath =
        "/Game/Mods/SEMOD_P/SEMOD_V3/BP_AddPlayerW.BP_AddPlayerW_C";

    if (native::IsLiveActor(gState.addPlayerWActor, world) &&
        gState.addPlayerWActor->Class &&
        gState.addPlayerWActor->Class->GetName() == "BP_AddPlayerW_C") {
        return;
    }
    gState.addPlayerWActor = nullptr;

    // Adopt an existing authored instance to avoid duplicates if ModActor or
    // another loader already spawned it before this Tick.
    if (SDK::AActor* existing =
            native::FindFirstActorByClassName(world, "BP_AddPlayerW_C")) {
        gState.addPlayerWActor = existing;
        return;
    }

    SDK::AActor* spawned = native::SpawnActor(
        world,
        kAddPlayerWClassPath,
        SDK::FVector{0.0f, 0.0f, 0.0f},
        SDK::FRotator{0.0f, 0.0f, 0.0f},
        SDK::FVector{1.0f, 1.0f, 1.0f},
        nullptr);
    if (!spawned) {
        LogWarning("Failed to spawn authored BP_AddPlayerW_C for world %s.",
            world->GetName().c_str());
        return;
    }
    gState.addPlayerWActor = spawned;
    LogInfo("Spawned authored BP_AddPlayerW_C for world %s.",
        world->GetName().c_str());
}

GameTaskResult ExecuteGameControlCommand(
    const std::string& command,
    const std::string& request) {
    if (command != kAllowMidgameJoinCommand) {
        return Fail("unsupported_native_game_control_command: " + command);
    }

    // The old Credits checkbox wrote showlobby/savegame first and then called
    // 设置中途加入. Native persistence follows the same order: record the
    // authoritative target even if the world is still being constructed, so
    // the lifecycle reapply pass can finish it after travel/reset.
    const bool enabled = ReadBool(request, "enabled", false);
    gState.toggles[command] = enabled;
    gState.midJoinApplyValid = false;
    gState.midJoinAppliedWorld = nullptr;

    SDK::UWorld* world = ExecutionWorld();
    std::string implementation;
    const bool applied = ApplyAllowMidgameJoin(world, enabled, &implementation);
    if (!applied) {
        ArmPersistentWorldReapply(0.05);
        return Ok(std::string("\"enabled\":") +
                  (enabled ? "true" : "false") +
                  ",\"pending_reapply\":true");
    }
    return Ok(std::string("\"enabled\":") +
              (enabled ? "true" : "false") +
              ",\"implementation\":\"" + JsonEscape(implementation) + "\"");
}

GameTaskResult ExecuteModSettingsCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");

    if (command == "legacy.WBP_ModSettings.HotkeyDestroyActor") {
        native::PlayerHandle player{};
        player.index = 0;
        player.controller = SDK::UGameplayStatics::GetPlayerController(world, 0);
        player.pawn = SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        player.state = player.controller ? player.controller->PlayerState : nullptr;
        player.local = true;
        if (!player.controller) return Fail("local_player_controller_not_found");
        SDK::AActor* actor = native::CrosshairHitActor(player, 10000.0f);
        if (!native::IsLiveActor(actor, world)) {
            return Fail("crosshair_trace_did_not_hit");
        }
        const std::string actorName = actor->GetName();
        actor->SetReplicates(false);
        actor->K2_DestroyActor();
        return Ok("\"destroyed_actor\":\"" + JsonEscape(actorName) + "\"");
    }

    if (command == "legacy.WBP_ModSettings.HotkeyDestroyAllEntities") {
        return QueueDestroyAllEntityActors(world);
    }

    if (command == "legacy.WBP_ModSettings.HotkeyFlyState") {
        const bool enabled = ReadBool(request, "enabled", false);
        const double now = MonotonicSeconds();
        const bool wasActive = gState.modSettingsHotkeyFlyActive &&
            now <= gState.modSettingsHotkeyFlyLeaseUntil;
        gState.modSettingsHotkeyFlyActive = enabled;
        if (enabled) {
            gState.modSettingsHotkeyFlyLeaseUntil = now + 0.25;
            if (!wasActive) gState.modSettingsHotkeyFlySoundPending = true;
        } else {
            gState.modSettingsHotkeyFlyLeaseUntil = 0.0;
            gState.modSettingsHotkeyFlySoundPending = false;
        }
        return Ok(std::string("\"enabled\":") +
                  (enabled ? "true" : "false"));
    }

    return Fail("unsupported_native_mod_settings_command: " + command);
}

GameTaskResult ExecuteSettingsCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    if (command == "legacy.WBP_ModOPTSettings.SpinBox_MaxRoomPlayers.OnValueChanged") {
        gState.maxRoomPlayers = std::clamp(static_cast<int>(std::lround(ReadFloat(
            request, "value", ReadFloat(request, "SpinBox_MaxRoomPlayers",
                static_cast<float>(gState.maxRoomPlayers))))), 1, 255);
        PublishAdmissionPolicy();
        return Ok("\"max_room_players\":" +
                  std::to_string(gState.maxRoomPlayers));
    }
    if (command == "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers" ||
        command == "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayersAutoBlacklist") {
        if (!admission::Ready()) return Fail("admission_hook_unavailable");
        const bool enabled = ToggleValue(command, request);
        if (command == "legacy.WBP_ModOPTSettings.CheckBox_MaxRoomPlayers") {
            gState.maxRoomPlayersLocked = enabled;
        } else {
            gState.maxRoomPlayersAutoBlacklist = enabled;
        }
        PublishAdmissionPolicy();
        return Ok(std::string("\"max_room_players_locked\":") +
            (gState.maxRoomPlayersLocked ? "true" : "false") +
            ",\"max_room_players_auto_blacklist\":" +
            (gState.maxRoomPlayersAutoBlacklist ? "true" : "false"));
    }
    if (command == "legacy.WBP_ModOPTSettings.SpinBox_91.OnValueChanged") {
        gState.itemLimit = std::max(1, static_cast<int>(std::trunc(ReadFloat(
            request, "value", ReadFloat(request, "SpinBox_91", 500.0f)))));
        return Ok("\"anti_room_crash_item_limit\":" +
                  std::to_string(gState.itemLimit));
    }
    if (command == "legacy.WBP_ModOPTSettings.Button_60") {
        gState.antiRoomCrash = ToggleValue(command, request);
        gState.itemLimit = std::max(1, ReadInt(request, "SpinBox_91", 500));
        return Ok();
    }
    if (command == "legacy.WBP_ModOPTSettings.CheckBox_4" ||
        command == "legacy.WBP_ModOPTSettings.CheckBox" ||
        command == "legacy.WBP_ModOPTSettings.CheckBox_1" ||
        command == "legacy.WBP_ModOPTSettings.CheckBox_2") {
        const bool enabled = ReadBool(request, "enabled", false);
        if (command == "legacy.WBP_ModOPTSettings.CheckBox_2" && enabled) {
            std::string version;
            if (!SupportsLegacyChineseRoomNameFix(&version)) {
                gState.toggles[command] = false;
                return Fail("fix_chinese_room_name_only_supported_below_1_3; game_version=" + version);
            }
            gState.roomNameWorld = nullptr;
            gState.pendingRoomNameWidgets.clear();
            gState.completedRoomNameWidgets.clear();
        }
        gState.toggles[command] = enabled;

        if (command == "legacy.WBP_ModOPTSettings.CheckBox") {
            // The DLL only owns actor lifetime. All max-player UI behavior is
            // executed by the authored BP_MaxPlayersForce16_C Blueprint.
            gState.lastMaxPlayersActorEnsureAt = 0.0;
            if (enabled) {
                ExecuteMultiplayerRoomCreateHelper(world);
            } else if (native::IsLiveActor(gState.maxPlayersForceActor, world)) {
                gState.maxPlayersForceActor->K2_DestroyActor();
                gState.maxPlayersForceActor = nullptr;
            }
        }
        if (command == "legacy.WBP_ModOPTSettings.CheckBox_1") {
            // SEMOD_EX is now compiled into SEMOD4.dll. Preserve the setting
            // surface and persisted state, but never recreate the old file
            // probe, clipboard PowerShell installer, or external injector.
            return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false") +
                      ",\"integrated_into_semod4\":true");
        }
        if (command == "legacy.WBP_ModOPTSettings.CheckBox_2" && !enabled) {
            gState.pendingRoomNameWidgets.clear();
            gState.completedRoomNameWidgets.clear();
            steam_lobby::Reset();
        }
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_ModOPTSettings.Button_76") {
        EnsureNativeBlacklistLoaded();
        // Original graph reads ComboBoxString_100.GetSelectedIndex(), removes
        // that one option, then Array_Remove by the same index.  It does not
        // remove every duplicate matching value.
        const int index = ReadInt(
            request, "blacklist_index", ReadInt(request, "ComboBoxString_100", -1));
        if (index < 0 || index >= static_cast<int>(gState.blacklistSteamIds.size())) {
            return Fail("blacklist_index_invalid");
        }
        const auto removed = gState.blacklistSteamIds[index];
        gState.blacklistSteamIds.erase(gState.blacklistSteamIds.begin() + index);
        if (SaveNativeBlacklist()) return Ok();
        gState.blacklistSteamIds.insert(gState.blacklistSteamIds.begin()+index,removed);
        return Fail("blacklist_save_failed");
    }
    if (command == "legacy.WBP_ModOPTSettings.Button_75") {
        EnsureNativeBlacklistLoaded();
        // Resolve through the same GameState PlayerArray snapshot and SteamID
        // converter used by QueryPlayerList(). This avoids controller-order
        // mismatches while retaining the authored duplicate-append behavior.
        const native::PlayerHandle player = native::Player(
            world, V3SelectedPlayerIndex(request));
        if (player.index < 0) return Fail("selected_player_not_found");
        if (!admission::Ready()) return Fail("admission_hook_unavailable");
        const auto value = admission::CanonicalSteamId(native::SteamId(player));
        if (value.empty()) return Fail("selected_player_steam_id_not_found");
        gState.blacklistSteamIds.push_back(value);
        if (SaveNativeBlacklist()) { RemoveMemberAfterManualBan(world,value); return Ok(); }
        gState.blacklistSteamIds.pop_back();
        return Fail("blacklist_save_failed");
    }
    if (command == "legacy.WBP_ModOPTSettings.Button") {
        EnsureNativeBlacklistLoaded();
        if (!admission::Ready()) return Fail("admission_hook_unavailable");
        const auto value = admission::CanonicalSteamId(ReadString(request,"EditableTextBox_122"));
        if (value.empty()) return Fail("blacklist_steam_id_invalid");
        gState.blacklistSteamIds.push_back(value);
        if (SaveNativeBlacklist()) { RemoveMemberAfterManualBan(world,value); return Ok(); }
        gState.blacklistSteamIds.pop_back();
        return Fail("blacklist_save_failed");
    }
    if (command == "legacy.WBP_ModOPTSettings.Button_103") {
        const bool enabled = ToggleValue(command, request);
        if (enabled) (void)ApplyPerformanceOptimization(world);
        // Disabling only flips the saved state; the Blueprint did not provide
        // an inverse scalability command list.
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false"));
    }
    if (command == "legacy.WBP_ModOPTSettings.Button_1") {
        const bool enabled = ToggleValue(command, request);
        if (enabled) (void)ApplyMaximumGraphics(world);
        // Disabling only flips the saved state; the source has no reset list.
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false"));
    }
    return Fail("unsupported_native_settings_command: " + command);
}


GameTaskResult ExecuteOpenClawEngineCommand(
    const std::string& command,
    const std::string& request) {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    const int playerIndex = ReadInt(request, "player_index", 0);
    native::PlayerHandle player = native::Player(world, playerIndex);
    SDK::AActor* actor = native::CrosshairHitActor(player);
    if (!native::IsLiveActor(actor, world)) return Fail("crosshair_trace_did_not_hit");
    const std::string actorName = actor->GetName();
    SDK::FHitResult hit{};
    bool actionResult = true;

    const SDK::FVector vector = ReadVector(request, "x", "y", "z");
    const SDK::FRotator rotation = ReadRotator(request, "pitch", "yaw", "roll");
    const bool value = ReadBool(request, "value", false);

    if (command == "openclaw.engine.destroy_crosshair_hit_actor") {
        actor->K2_DestroyActor();
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_location") {
        actionResult = actor->K2_SetActorLocation(vector, false, &hit, true);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_location_and_rotation") {
        actionResult = actor->K2_SetActorLocationAndRotation(vector, rotation, false, &hit, true);
    } else if (command == "openclaw.engine.teleport_crosshair_hit_actor") {
        SDK::FRotator destinationRotation = rotation;
        if (request.find("\"pitch\"") == std::string::npos) {
            destinationRotation = actor->K2_GetActorRotation();
        }
        actionResult = actor->K2_TeleportTo(vector, destinationRotation);
    } else if (command == "openclaw.engine.add_crosshair_hit_actor_world_offset") {
        actor->K2_AddActorWorldOffset(vector, false, &hit, true);
    } else if (command == "openclaw.engine.add_crosshair_hit_actor_local_offset") {
        actor->K2_AddActorLocalOffset(vector, false, &hit, true);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_relative_location") {
        actor->K2_SetActorRelativeLocation(vector, false, &hit, true);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_rotation") {
        actionResult = actor->K2_SetActorRotation(rotation, true);
    } else if (command == "openclaw.engine.add_crosshair_hit_actor_world_rotation") {
        actor->K2_AddActorWorldRotation(rotation, false, &hit, true);
    } else if (command == "openclaw.engine.add_crosshair_hit_actor_local_rotation") {
        actor->K2_AddActorLocalRotation(rotation, false, &hit, true);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_relative_rotation") {
        actor->K2_SetActorRelativeRotation(rotation, false, &hit, true);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_scale") {
        actor->SetActorScale3D(vector);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_relative_scale") {
        actor->SetActorRelativeScale3D(vector);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_hidden") {
        actor->SetActorHiddenInGame(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_collision") {
        actor->SetActorEnableCollision(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_tick_enabled") {
        actor->SetActorTickEnabled(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_tick_interval") {
        actor->SetActorTickInterval(ReadFloat(request, "value", 0.0f));
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_tickable_when_paused") {
        actor->SetTickableWhenPaused(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_auto_destroy") {
        actor->SetAutoDestroyWhenFinished(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_life_span") {
        actor->SetLifeSpan(ReadFloat(request, "value", 0.0f));
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_replicates") {
        actor->SetReplicates(value);
    } else if (command == "openclaw.engine.set_crosshair_hit_actor_replicate_movement") {
        actor->SetReplicateMovement(value);
    } else if (command == "openclaw.engine.force_crosshair_hit_actor_net_update") {
        actor->ForceNetUpdate();
    } else if (command == "openclaw.engine.flush_crosshair_hit_actor_net_dormancy") {
        actor->FlushNetDormancy();
    } else if (command == "openclaw.engine.tear_off_crosshair_hit_actor") {
        actor->TearOff();
    } else if (command == "openclaw.engine.enable_crosshair_hit_actor_input" ||
               command == "openclaw.engine.disable_crosshair_hit_actor_input") {
        native::PlayerHandle inputPlayer = native::Player(
            world, ReadInt(request, "input_player_index", 0));
        if (!inputPlayer.controller) return Fail("input_player_controller_not_found");
        if (command == "openclaw.engine.enable_crosshair_hit_actor_input")
            actor->EnableInput(inputPlayer.controller);
        else actor->DisableInput(inputPlayer.controller);
    } else {
        return Fail("unsupported_openclaw_engine_command");
    }
    if (!actionResult) return Fail("engine_function_returned_false");
    return Ok("\"actor_name\":\"" + JsonEscape(actorName) + "\"");
}

std::string JsonStringArray(const std::vector<std::string>& values) {
    std::ostringstream out;
    out << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        out << '"' << JsonEscape(values[i]) << '"';
    }
    out << ']';
    return out.str();
}

std::string JsonIntArray(const std::vector<int>& values) {
    std::ostringstream out;
    out << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        out << values[i];
    }
    out << ']';
    return out.str();
}

std::vector<std::string> RecordNames(const std::vector<ActorRecord>& records) {
    std::vector<std::string> values;
    values.reserve(records.size());
    for (const auto& record : records) values.push_back(record.displayName);
    return values;
}

std::vector<std::string> RecordPaths(const std::vector<ActorRecord>& records) {
    std::vector<std::string> values;
    values.reserve(records.size());
    for (const auto& record : records) values.push_back(record.classPath);
    return values;
}

NativeRuntime& NativeRuntime::Instance() noexcept {
    static NativeRuntime runtime;
    return runtime;
}
void NativeRuntime::OnWorldTransitionBegin() noexcept {
    // Called only on a validated UE game-thread callback. Do not dereference
    // any outgoing actor/world here: reset transient pointers while preserving
    // the user-persisted feature toggles for replay after the new world binds.
    ResetWorldBoundRuntimeState(nullptr, {});
    DriveVehicleSystem::Instance().ResetForWorld(nullptr);
}

void NativeRuntime::UpdateThirdPersonCameraAfterEvent(
    SDK::UObject* object,
    SDK::UFunction* function,
    SDK::UWorld* world) noexcept {
    if (!object || !function || !world ||
        !gState.toggles["legacy.WBP_PlayerPlay.Button_30"] ||
        gState.lastWorld != world) {
        return;
    }
    SDK::APlayerController* controller = gState.thirdPersonController;
    SDK::APawn* pawn = gState.thirdPersonPawn;
    SDK::APlayerCameraManager* cameraManager =
        controller ? controller->PlayerCameraManager : nullptr;
    if (object != cameraManager && object != controller && object != pawn) return;
    MaintainThirdPersonCamera(world);
}



void NativeRuntime::InitializeRuntime() noexcept {
    static bool initialized = false;
    if (initialized) return;
    initialized = true;
    EnsureNativePersistentSettingsLoaded();
    ApplyPersistentToggleMirrors();
    RefreshAntiCheatHookState();
    ResetPersistentFeatureTimersForLifecycle();
    ArmPersistentWorldReapply(0.0);
    InvalidateMutableReadCaches();
    EnsureNativeBlacklistLoaded();
    PublishAdmissionPolicy();
}


GameTaskResult NativeRuntime::Execute(
    const std::string& command,
    const std::string& requestJson) noexcept {
    if (!GameThreadDispatcher::Instance().IsGameThread()) return {false, {}, "native_execute_requires_game_thread"};
    EnsureNativePersistentSettingsLoaded();

    // Normalize public command aliases before installing the persistence guard
    // so one user action cannot serialize/save state twice through recursion.
    const std::string internalCommand = InternalNativeCommand(command);
    if (internalCommand != command) {
        return Execute(internalCommand, requestJson);
    }

    if (command == "secommand.execute_native") {
        std::string target, inner;
        if (!DecodeProNativeEnvelope(requestJson, &target, &inner))
            return {false, {}, "secommand_native_envelope_invalid"};
        return Execute(target, inner);
    }

    const bool transientDebugMutation =
        StartsWith(command, "secommand.resource.") || StartsWith(command, "secommand.asset.") ||
        StartsWith(command, "secommand.batch.") || StartsWith(command,"secommand.runtime.") || StartsWith(command,"secommand.physics.") ||
        command=="secommand.value.release" ||
        command == "debug.add_block_rule" ||
        command == "debug.remove_block_rule" ||
        command == "debug.clear_block_rules" ||
        command == "debug.start_recording" ||
        command == "debug.stop_recording" ||
        command == "debug.clear_records" ||
        command == "debug.write_property" ||
        command == "debug.invoke_function" ||
        command == "secommand.dev.invoke_function" ||
        command == "secommand.dev.write_property" ||
        command == "secommand.hook.register" ||
        command == "secommand.hook.destroy" ||
        command == "secommand.hook.clear" ||
        command == "secommand.hook.set_block" ||
        command == "server.search" || command == "server.join" ||
        StartsWith(command, "server.eos.") ||
        StartsWith(command, "music.");
    // Held flight state is a transient lease.  It must not dirty the
    // persistent settings file or re-arm every read-cache channel on each
    // 70 ms key-repeat packet; doing so was the direct source of the severe
    // frame drop observed while flying.
    const bool transientHotkeyFly =
        command == "legacy.WBP_ModSettings.HotkeyFlyState";
    const bool transientEntityCleanup =
        command == "legacy.WBP_ModSettings.HotkeyDestroyAllEntities" ||
        command == "legacy.WBP_ItemOpt.Button_41";
    const bool mutatingCommand =
        !IsReadOnlyNativeCommand(command) && !transientDebugMutation &&
        !transientHotkeyFly && !transientEntityCleanup;
    struct NativePersistentSaveGuard final {
        bool enabled = false;
        const std::string* command = nullptr;
        ~NativePersistentSaveGuard() noexcept {
            if (!enabled) return;
            gState.persistentStateDirty = true;

            // Toggle clicks are sparse and define long-lived desired state.
            // Commit them immediately to the asynchronous writer instead of
            // waiting for the next slow Tick slice.  The old one-second-only
            // debounce could lose the last toggle when the game travelled,
            // unloaded the DLL or terminated before group-3 maintenance ran.
            // Spin boxes/text setters keep the low-frequency debounce below.
            if (command && IsRestartPersistentToggleCommand(*command)) {
                PersistNativeSettingsIfChanged(false);
                gState.lastPersistentSaveAt = MonotonicSeconds();
            }

            // A successful Setter must never be followed by an old cached
            // Getter that visually flips the control back for one second.
            // Erasing cache entries is thread-safe and cheap; the next explicit
            // poll rebuilds only the small authoritative snapshot once.
            InvalidateMutableReadCaches();
        }
    } persistentSaveGuard{mutatingCommand, &command};

    if (command == "music.get_state") {
        return Ok(VoiceMusicService::Instance().StateJson());
    }
    if (command == "music.set_enabled") {
        const bool enabled = ReadBool(requestJson, "enabled", false);
        std::string error;
        if (!VoiceMusicService::Instance().SetEnabled(enabled, &error)) {
            return Fail(error.empty() ? "music_set_enabled_failed" : error);
        }
        return Ok(std::string("\"enabled\":") + (enabled ? "true" : "false"));
    }
    if (command == "music.prepare") {
        const std::string path = ReadString(requestJson, "path");
        if (path.empty()) return Fail("music_source_path_missing");
        std::string error;
        if (!VoiceMusicService::Instance().PrepareAsync(path, &error)) {
            return Fail(error.empty() ? "music_prepare_start_failed" : error);
        }
        return Ok("\"prepare_started\":true");
    }
    if (command == "music.play_selected") {
        std::vector<std::int32_t> requestedIndices;
        if (!TryExtractJsonInt32Array(
                requestJson, "player_indices", &requestedIndices, 256u)) {
            const int legacyIndex = ReadInt(requestJson, "player_index", -1);
            if (legacyIndex >= 0) requestedIndices.push_back(legacyIndex);
        }
        if (requestedIndices.empty()) return Fail("music_player_indices_missing");
        std::vector<int> playerIndices;
        playerIndices.reserve(requestedIndices.size());
        for (std::int32_t index : requestedIndices) playerIndices.push_back(index);
        bool excludeSelf = false;
        (void)TryExtractJsonBool(requestJson, "exclude_self", &excludeSelf);
        std::string error;
        if (!VoiceMusicService::Instance().PlaySelected(
                playerIndices, excludeSelf, &error)) {
            return Fail(error.empty() ? "music_play_selected_failed" : error);
        }
        return Ok("\"play_started\":true,\"target_mode\":\"selected\",\"target_count\":" +
            std::to_string(playerIndices.size()) +
            ",\"exclude_self\":" + (excludeSelf ? "true" : "false"));
    }
    if (command == "music.play_all") {
        bool excludeSelf = false;
        (void)TryExtractJsonBool(requestJson, "exclude_self", &excludeSelf);
        std::string error;
        if (!VoiceMusicService::Instance().PlayAll(excludeSelf, &error)) {
            return Fail(error.empty() ? "music_play_all_failed" : error);
        }
        return Ok("\"play_started\":true,\"target_mode\":\"all\",\"exclude_self\":" +
            std::string(excludeSelf ? "true" : "false"));
    }
    if (command == "music.seek") {
        const double positionSeconds = static_cast<double>(
            ReadFloat(requestJson, "position_seconds", 0.0f));
        std::string error;
        if (!VoiceMusicService::Instance().Seek(positionSeconds, &error)) {
            return Fail(error.empty() ? "music_seek_failed" : error);
        }
        std::ostringstream out;
        out << "\"seeked\":true,\"position_seconds\":" << positionSeconds;
        return Ok(out.str());
    }
    if (command == "music.stop") {
        VoiceMusicService::Instance().StopPlayback();
        return Ok("\"stopped\":true");
    }
    if (command == "server.get_state") {
        std::string backend = ReadString(requestJson, "backend", "steam");
        std::transform(backend.begin(), backend.end(), backend.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (backend == "steam") return Ok(SteamServerBrowserJson());
        if (backend == "eos") return Ok(EosServerBrowserJson());
        return Fail("unsupported_server_backend");
    }
    if (command == "server.search") {
        std::string backend = ReadString(requestJson, "backend", "steam");
        std::transform(backend.begin(), backend.end(), backend.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (backend == "steam") {
            auto& state = gState.steamServerBrowser;
            if (state.searching || state.joining) return Fail("server_search_busy");
            if (!steam_lobby::Available()) return Fail("steam_lobby_api_unavailable");
            steam_lobby::LobbySearchOptions options;
            options.maxResults = std::clamp(ReadInt(requestJson, "max_results", 999), 1, 9999);
            options.lobbyName = TrimAsciiWhitespace(ReadString(requestJson, "filter_name"));
            options.minMaxPlayers = std::clamp(
                ReadInt(requestJson, "min_max_players", 0), 0, 2100000000);
            options.maxMaxPlayers = std::clamp(
                ReadInt(requestJson, "max_max_players", 0), 0, 2100000000);
            if (options.minMaxPlayers > 0 && options.maxMaxPlayers > 0 &&
                options.minMaxPlayers > options.maxMaxPlayers)
                std::swap(options.minMaxPlayers, options.maxMaxPlayers);
            StartSteamServerSearch(options);
            return Ok("\"search_started\":true,\"backend\":\"steam\",\"transport\":\"Steam API native lobby filters / ISteamMatchmaking\"");
        }
        if (backend == "eos") {
            eos_lobby::Snapshot state = eos_lobby::Service::Instance().GetSnapshot();
            const auto& gameJoin = gState.eosGameJoin;
            if (state.searching || state.joining ||
                gameJoin.searchingLiveSession || gameJoin.joining) {
                return Fail("server_search_busy");
            }
            // A previous game-owned Join error belongs to the old selection,
            // not to this new discovery request. Clear it here so a successful
            // auxiliary search cannot keep rendering a stale Join failure.
            if (!gState.eosGameJoin.error.empty()) {
                gState.eosGameJoin.error.clear();
                ++gState.eosGameJoin.revision;
            }
            eos_lobby::LobbySearchOptions options;
            options.maxResults = static_cast<std::uint32_t>(
                std::clamp(ReadInt(requestJson, "max_results", 200), 1, 200));
            options.lobbyName = TrimAsciiWhitespace(ReadString(requestJson, "filter_name"));
            options.minMaxPlayers = static_cast<std::int64_t>(std::clamp(
                ReadInt(requestJson, "min_max_players", 0), 0, 2100000000));
            options.maxMaxPlayers = static_cast<std::int64_t>(std::clamp(
                ReadInt(requestJson, "max_max_players", 0), 0, 2100000000));
            if (options.minMaxPlayers > 0 && options.maxMaxPlayers > 0 &&
                options.minMaxPlayers > options.maxMaxPlayers)
                std::swap(options.minMaxPlayers, options.maxMaxPlayers);
            if (!eos_lobby::Service::Instance().Search(options)) {
                return Fail("eos_direct_search_start_failed");
            }
            return Ok("\"search_started\":true,\"backend\":\"eos\",\"transport\":\"EOS SDK native LobbySearch filters\"");
        }
        return Fail("unsupported_server_backend");
    }
    if (command == "server.join") {
        std::string backend = ReadString(requestJson, "backend", "steam");
        std::transform(backend.begin(), backend.end(), backend.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const std::string sessionId = ReadString(requestJson, "session_id");
        if (sessionId.empty()) return Fail("session_id_missing");

        if (backend == "steam") {
            auto& state = gState.steamServerBrowser;
            if (state.searching || state.joining) return Fail("server_search_busy");
            const std::uint64_t lobbyId = ParseLobbyIdText(sessionId);
            if (!steam_lobby::IsLobbyId(lobbyId)) return Fail("invalid_lobby_id");
            const auto found = std::find_if(state.servers.begin(), state.servers.end(),
                [lobbyId](const steam_lobby::LobbyInfo& entry) {
                    return entry.lobbyId == lobbyId;
                });
            if (found != state.servers.end() && !found->joinAllowed) {
                return Fail("server_join_not_allowed");
            }
            StartSteamServerJoin(lobbyId);
            return Ok("\"join_started\":true,\"backend\":\"steam\",\"lobby_id\":\"" +
                JsonEscape(sessionId) + "\"");
        }
        if (backend == "eos") {
            const eos_lobby::Snapshot state = eos_lobby::Service::Instance().GetSnapshot();
            // Browser Join no longer depends on the legacy game-owned Session
            // search state.  Only an active EOS browser search/join operation
            // may block the direct console open path.
            if (state.searching || state.joining) {
                return Fail("server_search_busy");
            }
            const auto found = std::find_if(state.servers.begin(), state.servers.end(),
                [&sessionId](const eos_lobby::ServerInfo& entry) {
                    return entry.resultKey == sessionId || entry.lobbyId == sessionId;
                });
            if (found == state.servers.end()) return Fail("eos_lobby_not_in_latest_search");
            if (!found->joinAllowed) return Fail("server_join_not_allowed");

            // EOS discovery remains on SEMOD's isolated SDK Platform, but
            // joining is deliberately handed to UE's normal URL/NetDriver
            // path exactly as requested by the game: open
            // EOS:{ProductUserId}:GameNetDriver:26.  Do not resolve or rebuild
            // a Blueprint SessionResult here.
            std::string puid = ExtractEosProductUserId(found->ownerId);
            if (puid.empty()) puid = ExtractEosProductUserId(found->address);
            if (puid.empty()) return Fail("eos_lobby_owner_puid_missing");
            SDK::UWorld* activeWorld = ExecutionWorld();
            const std::string address = "EOS:" + puid + ":GameNetDriver:26";
            if (!TravelLocalPlayerToServer(activeWorld, address)) {
                return Fail("eos_console_open_failed");
            }
            gState.eosGameJoin = {};
            ++gState.eosGameJoin.revision;
            LogInfo(
                "EOS browser direct join dispatched: lobby=%s puid=%s command=open %s.",
                found->lobbyId.c_str(), puid.c_str(), address.c_str());
            const std::string joinKey =
                found->resultKey.empty() ? found->lobbyId : found->resultKey;
            return Ok("\"join_started\":true,\"backend\":\"eos\",\"join_transport\":\"console_open_eos_puid\",\"puid\":\"" +
                JsonEscape(puid) + "\",\"console_command\":\"open " +
                JsonEscape(address) + "\",\"lobby_id\":\"" +
                JsonEscape(found->lobbyId) + "\",\"search_result_key\":\"" +
                JsonEscape(joinKey) + "\"");
        }
        return Fail("unsupported_server_backend");
    }
    if (command == "server.eos.create_lobbies") {
        const std::string name = ReadString(requestJson, "lobby_name");
        const int count = std::clamp(ReadInt(requestJson, "count", 1), 1, 16);
        const std::int64_t maxPlayers = static_cast<std::int64_t>(
            std::clamp(ReadInt(requestJson, "max_players", 16), 1, 2100000000));
        if (name.empty()) return Fail("eos_lobby_name_missing");

        // SEMOD's private EOS Platform is intentionally isolated from the
        // game's EOS SDK ABI. Snapshot the live GameSession on the UE game
        // thread and publish it as plain metadata to the worker instead of
        // creating an unrelated, non-joinable gameplay identity.
        SDK::UWorld* activeWorld = ExecutionWorld();
        eos_lobby::GameLobbyMapping mapping;
        if (!CaptureCurrentGameLobbyMapping(activeWorld, &mapping)) {
            return Fail("eos_current_game_lobby_missing");
        }
        if (mapping.ownerProductUserId.empty()) {
            return Fail("eos_current_game_owner_puid_missing");
        }
        LogInfo(
            "EOS create aliases mapping snapshot: game_session=%s owner_puid=%s address=%s count=%d.",
            mapping.sessionId.c_str(), mapping.ownerProductUserId.c_str(),
            mapping.address.c_str(), count);
        eos_lobby::Service::Instance().SetGameLobbyMapping(mapping);

        const auto state = eos_lobby::Service::Instance().GetSnapshot();
        if (state.reservedLobbySlots > 16u ||
            static_cast<std::uint32_t>(count) > 16u - state.reservedLobbySlots) {
            return Fail("eos_lobby_limit_exceeded");
        }
        if (!eos_lobby::Service::Instance().CreateLobbies(
                name, maxPlayers, static_cast<std::uint32_t>(count))) {
            return Fail("eos_create_lobbies_rejected");
        }
        return Ok("\"create_started\":true,\"count\":" + std::to_string(count));
    }
    if (command == "server.eos.update_lobby") {
        const std::string lobbyId = ReadString(requestJson, "lobby_id");
        const std::string name = ReadString(requestJson, "lobby_name");
        const std::int64_t maxPlayers = static_cast<std::int64_t>(
            std::clamp(ReadInt(requestJson, "max_players", 16), 1, 2100000000));
        if (lobbyId.empty()) return Fail("eos_lobby_id_missing");
        if (name.empty()) return Fail("eos_lobby_name_missing");
        if (!eos_lobby::Service::Instance().UpdateLobby(
                lobbyId, std::optional<std::string>(name),
                std::optional<std::int64_t>(maxPlayers))) {
            return Fail("eos_update_lobby_rejected");
        }
        return Ok("\"update_started\":true");
    }
    if (command == "server.eos.update_all") {
        const std::string name = ReadString(requestJson, "lobby_name");
        const std::int64_t maxPlayers = static_cast<std::int64_t>(
            std::clamp(ReadInt(requestJson, "max_players", 16), 1, 2100000000));
        if (name.empty()) return Fail("eos_lobby_name_missing");
        if (!eos_lobby::Service::Instance().UpdateAll(
                std::optional<std::string>(name),
                std::optional<std::int64_t>(maxPlayers))) {
            return Fail("eos_update_all_rejected");
        }
        return Ok("\"update_all_started\":true");
    }
    if (command == "server.eos.destroy_lobby") {
        const std::string lobbyId = ReadString(requestJson, "lobby_id");
        if (lobbyId.empty()) return Fail("eos_lobby_id_missing");
        if (!eos_lobby::Service::Instance().DestroyLobby(lobbyId)) {
            return Fail("eos_destroy_lobby_rejected");
        }
        return Ok("\"destroy_started\":true");
    }
    if (command == "server.eos.destroy_all") {
        if (!eos_lobby::Service::Instance().DestroyAll()) {
            return Fail("eos_destroy_all_rejected");
        }
        return Ok("\"destroy_all_started\":true");
    }

    if (command == "debug.scan_classes" || command == "secommand.hook.scan_classes") {
        return DebugFunctionRegistry::Instance().ScanClasses(requestJson);
    }
    if (command == "debug.get_functions" || command == "secommand.hook.get_functions") {
        return DebugFunctionRegistry::Instance().QueryFunctions(requestJson);
    }
    if (command == "debug.get_function_parameters" ||
        command == "secommand.dev.get_function_parameters") {
        return DebugFunctionRegistry::Instance().QueryFunctionParameters(requestJson);
    }
    if (command == "secommand.dev.dump_blueprint") return DebugFunctionRegistry::Instance().DumpBlueprint(requestJson);
    if (command == "secommand.dev.get_function_parameters_batch") {
        return DebugFunctionRegistry::Instance().QueryFunctionParametersBatch(requestJson);
    }
    if (command == "debug.invoke_function" ||
        command == "secommand.dev.invoke_function") {
        return DebugFunctionRegistry::Instance().InvokeFunction(requestJson);
    }
    if (command == "debug.scan_developer_symbols" ||
        command == "secommand.dev.scan_symbols") {
        return DebugFunctionRegistry::Instance().ScanDeveloperSymbols(requestJson);
    }
    if (command == "debug.get_properties" || command == "secommand.dev.get_properties") {
        return DebugFunctionRegistry::Instance().QueryProperties(requestJson);
    }
    if (command == "secommand.dev.get_properties_batch") {
        return DebugFunctionRegistry::Instance().QueryPropertiesBatch(requestJson);
    }
    if (command == "debug.scan_instances" || command == "secommand.dev.scan_instances") {
        return DebugFunctionRegistry::Instance().ScanInstances(requestJson);
    }
    if(command.rfind("secommand.runtime.",0)==0)return DebugFunctionRegistry::Instance().RuntimeResource(command,requestJson);
    if(command.rfind("secommand.physics.",0)==0)return DebugFunctionRegistry::Instance().PhysicsTask(command,requestJson);
    if (command == "secommand.value.release" || command.rfind("secommand.resource.",0)==0 ||
        command.rfind("secommand.asset.",0)==0 || command.rfind("secommand.batch.",0)==0) {
        return DebugFunctionRegistry::Instance().Foundation(command,requestJson);
    }
    if (command == "secommand.dev.get_world_context") {
        SDK::UWorld* world = ExecutionWorld();
        if (!world || world->IsDefaultObject()) return Fail("world_context_not_ready");
        std::ostringstream extra;
        extra << "\"object_index\":" << world->Index
              << ",\"class_index\":" << (world->Class ? world->Class->Index : -1)
              << ",\"full_name\":\"" << JsonEscape(world->GetFullName()) << "\""
              << ",\"class_name\":\"" << JsonEscape(world->Class ? world->Class->GetName() : std::string{}) << "\""
              << ",\"class_full_name\":\"" << JsonEscape(world->Class ? world->Class->GetFullName() : std::string{}) << "\"";
        return Ok(extra.str());
    }
    if (command == "secommand.dev.resolve_class") {
        const std::string query = ReadString(requestJson, "class_name");
        if (query.empty()) return Fail("class_name_missing");
        SDK::UClass* targetClass = FindLoadedClassQuery(query);
        if (!targetClass) return Fail("class_not_loaded");
        SDK::UObject* cdo = targetClass->DefaultObject;
        std::ostringstream extra;
        extra << "\"object_index\":" << targetClass->Index
              << ",\"name\":\"" << JsonEscape(targetClass->GetName()) << "\""
              << ",\"full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
              << ",\"is_actor\":" << ((targetClass->CastFlags & SDK::EClassCastFlags::Actor) ? "true" : "false")
              << ",\"default_object_index\":" << (cdo ? cdo->Index : -1)
              << ",\"default_object_full_name\":\""
              << JsonEscape(cdo ? cdo->GetFullName() : std::string{}) << "\"";
        return Ok(extra.str());
    }
    if (command == "secommand.dev.get_default_object") {
        std::string query = ReadString(requestJson, "class_name");
        if (query.empty()) return Fail("class_name_missing");
        SDK::UClass* targetClass = FindLoadedClassQuery(query);
        if (!targetClass) return Fail("class_not_loaded");
        SDK::UObject* cdo = targetClass->DefaultObject;
        if (!cdo || !cdo->IsDefaultObject()) return Fail("default_object_not_ready");

        std::ostringstream extra;
        extra << "\"object_index\":" << cdo->Index
              << ",\"class_index\":" << targetClass->Index
              << ",\"full_name\":\"" << JsonEscape(cdo->GetFullName()) << "\""
              << ",\"class_name\":\"" << JsonEscape(targetClass->GetName()) << "\""
              << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
              << ",\"is_default_object\":true";
        return Ok(extra.str());
    }
    if (command == "debug.read_property" || command == "secommand.dev.read_property") {
        return DebugFunctionRegistry::Instance().ReadProperty(requestJson);
    }
    if (command == "debug.write_property" || command == "secommand.dev.write_property") {
        return DebugFunctionRegistry::Instance().WriteProperty(requestJson);
    }
    if (command == "secommand.hook.register") {
        return DebugFunctionRegistry::Instance().RegisterScriptHook(requestJson);
    }
    if (command == "secommand.hook.destroy") {
        return DebugFunctionRegistry::Instance().DestroyScriptHook(requestJson);
    }
    if (command == "secommand.hook.clear") {
        return DebugFunctionRegistry::Instance().ClearScriptHooks(requestJson);
    }
    if (command == "secommand.hook.poll") {
        return DebugFunctionRegistry::Instance().QueryScriptHookEvents(requestJson);
    }
    if (command == "secommand.hook.set_block") {
        return DebugFunctionRegistry::Instance().SetScriptHookBlock(requestJson);
    }
    if (command == "debug.get_blocklist") {
        return DebugFunctionRegistry::Instance().QueryBlockList();
    }
    if (command == "debug.add_block_rule") {
        return DebugFunctionRegistry::Instance().AddBlockRule(requestJson);
    }
    if (command == "debug.remove_block_rule") {
        return DebugFunctionRegistry::Instance().RemoveBlockRule(requestJson);
    }
    if (command == "debug.clear_block_rules") {
        return DebugFunctionRegistry::Instance().ClearBlockRules();
    }
    if (command == "debug.get_records") {
        return DebugFunctionRegistry::Instance().QueryRecords(requestJson);
    }
    if (command == "debug.start_recording") {
        return DebugFunctionRegistry::Instance().StartRecording();
    }
    if (command == "debug.stop_recording") {
        return DebugFunctionRegistry::Instance().StopRecording();
    }
    if (command == "debug.clear_records") {
        return DebugFunctionRegistry::Instance().ClearRecords();
    }

    if (command == "system.get_status" || command == "system.ping") {
        // Status/IPC connection must be side-effect free for the game UI.
        GameTaskResult result = QueryStatus();
        PublishReadCache("system.get_status", result);
        return result;
    }
    if (command == "native.anticheat.clear_violation_logs") {
        ClearViolationMessages();
        return Ok("\"runtime_violation_messages\":[]");
    }
    if (command == "system.get_player_list") {
        GameTaskResult result = QueryPlayerList();
        PublishReadCache(command, result);
        return result;
    }
    if (command == "native.player.get_selected_state") {
        const int index = ReadInt(requestJson, "player_index", 0);
        gRequestedSelectedPlayerIndex.store(index, std::memory_order_release);
        GameTaskResult result = QuerySelectedPlayerState(requestJson);
        PublishReadCache(SelectedPlayerCacheKey(index), result);
        return result;
    }
    if (command == "native.get_runtime_state") {
        GameTaskResult result = QueryRuntimeState();
        PublishReadCache(command, result);
        return result;
    }
    if (command == "system.get_resource_catalog") return runtime_catalog::Query(requestJson);
    if (command == "system.get_costume_catalog") {
        GameTaskResult result = QueryCostumeCatalog();
        PublishReadCache(command, result);
        return result;
    }
    if (command == "system.get_runtime_options") {
        if (gState.persistentWorldReapplyPending) {
            const double now = MonotonicSeconds();
            const bool settling = gState.persistentWorldReapplyStartedAt <= 0.0 ||
                now < gState.persistentWorldReapplyStartedAt ||
                now - gState.persistentWorldReapplyStartedAt < 2.0;
            if (settling) return Fail("active_game_world_not_ready");
        }
        const bool refreshSkins = ReadBool(requestJson, "refresh_skins", false);
        const bool refreshTrees = ReadBool(
            requestJson, "refresh_behavior_trees", false);
        if (refreshTrees) {
            (void)ForceAssetRegistryCompletionProtected();
        }
        if (refreshSkins) {
            gState.costumeDisplayNames.clear();
            gState.costumeObjects.clear();
            gState.costumeObjectPaths.clear();
            gState.lastCostumeCatalogRefreshAt = 0.0;
        }
        if (refreshTrees) {
            gState.behaviorTreeDisplayNames.clear();
            gState.behaviorTreeObjectPaths.clear();
            gState.behaviorTreeCatalogLoaded = false;
            gState.behaviorTreeRegistrySearchStarted = false;
            gState.behaviorTreeAllAssetsFallbackAttempted = false;
            gState.lastBehaviorTreeCatalogRefreshAt = 0.0;
        }
        if (ReadBool(requestJson, "refresh_blacklist", false)) {
            gState.blacklistLoaded = false;
            EnsureNativeBlacklistLoaded();
        }
        GameTaskResult result = QueryRuntimeOptions();
        PublishReadCache(command, result);
        return result;
    }
    if (command == "map.get_runtime_state") {
        GameTaskResult result = QueryMapRuntimeState();
        PublishReadCache(command, result);
        return result;
    }
    if (command == "actor.get_runtime_state") {
        const int index = ReadInt(requestJson, "entity_index", -1);
        gRequestedActorEntityIndex.store(index, std::memory_order_release);
        GameTaskResult result = QueryActorRuntimeState(requestJson);
        PublishReadCache(ActorRuntimeCacheKey(index), result);
        return result;
    }
    if (command == "openclaw.get_dynamic_context") return QueryDynamicContext();
    if (command == "openclaw.get_player_transform") return QueryPlayerTransform(requestJson);
    if (command == "openclaw.get_crosshair_trace") return QueryCrosshairTrace(requestJson);
    if (command == "actor.get_spawned_entities") return QuerySpawnedEntities();
    if (command == "actor.get_spawned_objects") return QuerySpawnedObjects();
    if (command == "actor.get_custom_actor_classes") return QueryCollectedClasses();
    if (command == "actor.get_amse_selection_entries") return QueryAMSESelection();
    if (command == "actor.get_amse_autoload_entries") return QueryAMSEAutoLoad();
    if (DriveVehicleSystem::Instance().Handles(command)) {
        SDK::UWorld* activeWorld = ExecutionWorld();
        return DriveVehicleSystem::Instance().Execute(command, requestJson, activeWorld);
    }
    if (StartsWith(command, "openclaw.engine.")) {
        return ExecuteOpenClawEngineCommand(command, requestJson);
    }
    if (command == "actor.spawn_actor.set_state" ||
        command == "actor.spawn_object.set_state" ||
        StartsWith(command, "legacy.WBP_SpawnActor.") ||
        StartsWith(command, "legacy.WBP_SpawnObject.") ||
        StartsWith(command, "legacy.WBP_ItemOpt.") ||
        StartsWith(command, "legacy.WBP_UDWeather.") ||
        StartsWith(command, "legacy.WBP_AMSE.")) {
        return ExecuteActorCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.WBP_MAP") ||
        StartsWith(command, "legacy.WBP_AI.")) {
        return ExecuteMapCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.WBP_SEMOD_OtherMenu.")) {
        return ExecuteOtherCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.SEMOD_AntiLag.")) {
        return ExecuteAntiLagCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.SEMOD_GameControl.")) {
        return ExecuteGameControlCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.WBP_ModSettings.")) {
        return ExecuteModSettingsCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.WBP_ModOPTSettings.")) {
        return ExecuteSettingsCommand(command, requestJson);
    }
    if (StartsWith(command, "legacy.WBP_Player")) {
        return ExecutePlayerCommand(command, requestJson);
    }
    return Fail("unsupported_native_command: " + command);
}

bool NativeRuntime::TryGetCachedReadResult(
    const std::string& command,
    const std::string& requestJson,
    GameTaskResult* result) noexcept {
    if (!result) return false;

    if (ReadBool(requestJson, "force_refresh", false)) return false;

    std::string key;
    std::uint32_t demandBit = 0;
    double refreshAfterSeconds = 2.0;
    if (command == "system.get_status") {
        key = command;
        demandBit = ReadStatus;
        refreshAfterSeconds = 10.0;
    } else if (command == "system.get_player_list") {
        key = command;
        demandBit = ReadPlayers;
        refreshAfterSeconds = 1.5;
    } else if (command == "native.get_runtime_state") {
        key = command;
        demandBit = ReadRuntime;
        // Runtime state contains live counters (notably current_item_count)
        // and must follow the Python UI's periodic GetState poll.  Keep the
        // snapshot cadence bounded so a cache hit never becomes a permanent
        // stale value.
        refreshAfterSeconds = 0.20;
    } else if (command == "map.get_runtime_state") {
        key = command;
        demandBit = ReadMap;
        refreshAfterSeconds = 0.20;
    } else if (command == "native.player.get_selected_state") {
        const int index = ReadInt(requestJson, "player_index", 0);
        gRequestedSelectedPlayerIndex.store(index, std::memory_order_release);
        key = SelectedPlayerCacheKey(index);
        demandBit = ReadSelected;
        refreshAfterSeconds = 0.10;
    } else if (command == "actor.get_runtime_state") {
        const int index = ReadInt(requestJson, "entity_index", -1);
        gRequestedActorEntityIndex.store(index, std::memory_order_release);
        key = ActorRuntimeCacheKey(index);
        demandBit = ReadActor;
        refreshAfterSeconds = 0.10;
    } else if (command == "system.get_runtime_options") {
        // Explicit refresh flags are actions: they must reach the game thread.
        if (ReadBool(requestJson, "refresh_skins", false) ||
            ReadBool(requestJson, "refresh_behavior_trees", false) ||
            ReadBool(requestJson, "refresh_blacklist", false)) {
            return false;
        }
        key = command;
        demandBit = ReadOptions;
        // Options include the live location-character and player blacklist
        // lists, whose authoritative rebuild can enumerate world actors. They
        // are intentionally lower priority than numeric/runtime channels;
        // one refresh per second keeps the lists live without turning every
        // 350 ms UI poll into a world scan.
        refreshAfterSeconds = 1.0;
    } else if (command == "system.get_costume_catalog") {
        key = command;
        refreshAfterSeconds = 60.0;
    } else {
        return false;
    }

    const double now = MonotonicSeconds();
    bool requestRefresh = false;
    {
        std::lock_guard<std::mutex> lock(gReadCacheMutex);
        const auto it = gReadCache.find(key);
        if (it != gReadCache.end() && it->second.publishedAt > 0.0 &&
            now >= it->second.publishedAt) {
            const double age = now - it->second.publishedAt;
            *result = it->second.result;
            // Never turn an old read snapshot into a synchronous game-thread
            // cache miss. Return it immediately from the pipe worker and ask
            // the bounded maintenance lane to refresh it later.
            // World travel and every Setter explicitly invalidate affected
            // snapshots, so an unlimited stale-while-revalidate lifetime is
            // safe and removes the former once-per-minute frame cliff.
            requestRefresh = demandBit != 0 && age >= refreshAfterSeconds;
        } else {
            requestRefresh = demandBit != 0;
            if (requestRefresh) RequestReadCacheRefresh(demandBit);
            if (command == "native.get_runtime_state") {
                gDroppedItemCountRequested.store(true, std::memory_order_release);
            }
            return false;
        }
    }

    // Cache hits return immediately from the pipe thread. Only an actually old
    // snapshot requests one future game-thread refresh; normal UI polling does
    // not enter the game-thread task queue.
    if (requestRefresh) {
        RequestReadCacheRefresh(demandBit);
        if (command == "native.get_runtime_state") {
            gDroppedItemCountRequested.store(true, std::memory_order_release);
        }
    }
    return true;
}

GameTaskResult NativeRuntime::QueryStatus() noexcept {
    // This is the home-page status source. Publish the four values the Python
    // card actually binds instead of only internal bridge metadata. The whole
    // game-thread task already runs behind GameThreadDispatcher's SEH boundary;
    // do not place __try in this RAII-heavy function because MSVC reports C2712.
    EnsureNativePersistentSettingsLoaded();
    SDK::UWorld* world = ExecutionWorld();
    std::string gameVersion =
        SDK::UFancyPlatformUtilsLibrary::GetGameVersion().ToString();
    std::string mapName;
    std::string steamId;
    if (world) {
        mapName = SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
        if (mapName.empty()) mapName = world->GetName();
        steamId = native::SteamId(native::LocalPlayer(world));
    }
    if (gameVersion.empty()) gameVersion = "unknown";
    if (mapName.empty()) mapName = world ? world->GetName() : "world_not_ready";
    if (steamId.empty()) steamId = "not_available";
    const double runTime = std::max(0.0, MonotonicSeconds() - gNativeRuntimeStartedAt);
    std::ostringstream out;
    out << "\"version\":\"5.21\",\"bridge_ready\":"
        << (world ? "true" : "false")
        << ",\"native_runtime\":true,\"blueprint_dependency\":false"
        << ",\"crash_detector_installed\":"
        << (CrashDetector::Instance().IsInstalled() ? "true" : "false")
        << ",\"function_hook_enabled\":"
        << (FunctionHook::IsEnabled() ? "true" : "false")
        << ",\"function_hook_target\":\""
        << FunctionHook::Target() << "\""
        << ",\"native_feature_count\":" << native_manifest::kFeatures.size()
        << ",\"openclaw_ready\":true"
        << ",\"game_version\":\"" << JsonEscape(gameVersion) << "\""
        << ",\"map_name\":\"" << JsonEscape(mapName) << "\""
        << ",\"steam_id\":\"" << JsonEscape(steamId) << "\""
        << ",\"run_time\":" << runTime;
    return Ok(out.str());
}

GameTaskResult NativeRuntime::QueryPlayerList() noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    const auto players = native::Players(world);
    std::vector<std::string> names, steamIds, steamNames;
    std::ostringstream localFlags;
    localFlags << '[';
    for (std::size_t i = 0; i < players.size(); ++i) {
        names.push_back(native::PlayerName(players[i]));
        steamIds.push_back(native::SteamId(players[i]));
        steamNames.push_back(native::SteamName(players[i]));
        if (i) localFlags << ',';
        localFlags << (players[i].local ? "true" : "false");
    }
    localFlags << ']';
    std::ostringstream data;
    data << "\"player_names\":" << JsonStringArray(names)
         << ",\"steam_ids\":" << JsonStringArray(steamIds)
         << ",\"steam_names\":" << JsonStringArray(steamNames)
         << ",\"is_local\":" << localFlags.str();
    return Ok(data.str());
}


GameTaskResult NativeRuntime::QuerySelectedPlayerState(
    const std::string& requestJson) noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");

    const int selectedIndex = V3SelectedPlayerIndex(requestJson);
    SDK::ABPCharacter_Demo_C* demo =
        V3SelectedDemoPawnAt(world, selectedIndex);
    if (!demo) return Fail("selected_v3_player_pawn_not_found");
    SDK::UCharacterMovementComponent* movement = demo->CharacterMovement;

    // Keep the live transform in the same snapshot as the authored Player
    // Attributes values.  The Python UI binds these three fields directly and
    // expects them to follow the selected pawn while the page is open.
    const SDK::FVector playerLocation = demo->K2_GetActorLocation();

    // WBP_PlayerStart stores a GetAllActorsOfClass(APlayerStart) array and
    // indexes it with the selected ComboBox player index.  Rebuild that
    // lightweight array on the game thread so the corresponding XYZ controls
    // are also refreshed by the periodic selected-player getter.  A missing
    // start is represented by an availability flag and does not overwrite the
    // UI's last valid coordinates with a fabricated origin.
    SDK::APlayerStart* playerStart = nullptr;
    SDK::TArray<SDK::AActor*> starts;
    SDK::UGameplayStatics::GetAllActorsOfClass(
        world,
        SDK::TSubclassOf<SDK::AActor>(SDK::APlayerStart::StaticClass()),
        &starts);
    if (starts.IsValidIndex(selectedIndex) && starts[selectedIndex] &&
        starts[selectedIndex]->IsA(SDK::APlayerStart::StaticClass())) {
        playerStart = static_cast<SDK::APlayerStart*>(starts[selectedIndex]);
    }

    // WBP_PlayerAtt.GetValue_0..10 use the widget's cached
    // `As BPCharacter Demo` for character/movement values, but GetValue_8 and
    // GetValue_10 independently resolve GameplayStatics.GetPlayerController
    // with ComBoxString57Current before casting PlayerState to MP_PS_C. Keep
    // that authored split instead of reading a reordered native player array.
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, selectedIndex);
    SDK::AMP_PS_C* playerState = nullptr;
    if (controller && controller->PlayerState &&
        controller->PlayerState->IsA(SDK::AMP_PS_C::StaticClass())) {
        playerState = static_cast<SDK::AMP_PS_C*>(controller->PlayerState);
    }

    const float sanity = playerState ? playerState->Sanity : 0.0f;
    const int level = playerState ? playerState->Level : 0;
    const std::string playerName = V3PlayerStateGetPlayerName(demo);

    std::ostringstream data;
    data << "\"implemented\":true"
         << ",\"player_index\":" << selectedIndex
         << ",\"player_location_available\":true"
         << ",\"player_location_x\":" << playerLocation.X
         << ",\"player_location_y\":" << playerLocation.Y
         << ",\"player_location_z\":" << playerLocation.Z
         << ",\"selected_walk_speed\":" << demo->WalkSpeed
         << ",\"selected_sprint_speed\":" << demo->SprintSpeed
         << ",\"selected_crouch_speed\":"
         << (movement ? movement->MaxWalkSpeedCrouched : 0.0f)
         << ",\"selected_swim_speed\":"
         << (movement ? movement->MaxSwimSpeed : 0.0f)
         << ",\"selected_jump_velocity\":"
         << (movement ? movement->JumpZVelocity : 0.0f)
         << ",\"selected_jump_count\":" << demo->JumpMaxCount
         << ",\"selected_max_acceleration\":"
         << (movement ? movement->MaxAcceleration : 0.0f)
         << ",\"selected_ground_friction\":"
         << (movement ? movement->GroundFriction : 0.0f)
         << ",\"selected_sanity\":" << sanity
         << ",\"selected_max_stamina\":" << demo->MaxStamina
         << ",\"selected_level\":" << level
         << ",\"player_start_location_available\":"
         << (playerStart ? "true" : "false");
    if (playerStart) {
        const SDK::FVector startLocation = playerStart->K2_GetActorLocation();
        data << ",\"player_start_location_x\":" << startLocation.X
             << ",\"player_start_location_y\":" << startLocation.Y
             << ",\"player_start_location_z\":" << startLocation.Z;
    }
    data
         << ",\"selected_player_name\":\""
         << JsonEscape(playerName) << "\""
         // Retain the original widget control name for the manual Get button
         // and older UI builds while the authoritative binding uses the
         // selected_player_name key above.
         << ",\"EditableTextBox_91\":\""
         << JsonEscape(playerName) << "\"";
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryRuntimeState() noexcept {
    EnsureNativePersistentSettingsLoaded();
    EnforceChineseRoomNameVersionGate();
    SDK::UWorld* world = ExecutionWorld();
    if (world) {
        // currentItemCount is maintained by the incremental game-thread scan.
        // A UI GetState request must be a cheap snapshot, never a full world walk.
        SDK::AGameSession* session = gState.cachedGameSession;
        if (!native::IsLiveActor(session, world)) {
            session = nullptr;
            SDK::AGameModeBase* gameMode =
                SDK::UGameplayStatics::GetGameMode(world);
            if (gameMode && gameMode->GameSession &&
                native::IsLiveActor(gameMode->GameSession, world)) {
                session = gameMode->GameSession;
                gState.cachedGameSession = session;
                gState.gameSessionResolveComplete = true;
            } else if (!gState.gameSessionResolveComplete) {
                SDK::AActor* actor = SDK::UGameplayStatics::GetActorOfClass(
                    world, SDK::AGameSession::StaticClass());
                if (actor && actor->IsA(SDK::AGameSession::StaticClass())) {
                    session = static_cast<SDK::AGameSession*>(actor);
                    gState.cachedGameSession = session;
                }
                gState.gameSessionResolveComplete = true;
            }
        }
        if (session) {
            gState.maxJoinPlayers = std::clamp(session->MaxPlayers, 1, 255);
        }
    }
    // Publish a *complete* desired-state table for every visible persistent
    // switch.  Previously only keys already present in gState.toggles were
    // returned.  That makes a UI-side cached `true` impossible to clear when a
    // fresh DLL/state file legitimately has no row for that feature.  Missing
    // canonical toggles are therefore explicitly reported as false.
    std::unordered_map<std::string, bool> runtimeToggles = gState.toggles;
    for (const std::string_view key : kRestartPersistentToggleCommands) {
        runtimeToggles.try_emplace(std::string(key), false);
    }

    std::ostringstream toggles;
    toggles << '{';
    bool first = true;
    for (const auto& [key, value] : runtimeToggles) {
        if (!first) toggles << ',';
        first = false;
        toggles << '"' << JsonEscape(PublicNativeFeatureCommand(key))
                << "\":" << (value ? "true" : "false");
    }
    toggles << '}';
    std::string gameVersion;
    const bool chineseRoomNameFixSupported =
        SupportsLegacyChineseRoomNameFix(&gameVersion);
    std::ostringstream data;
    data << "\"native_feature_count\":" << native_manifest::kFeatures.size()
         << ",\"blueprint_dependency\":false"
         << ",\"persistent_settings_loaded\":"
         << (gState.persistentSettingsLoaded ? "true" : "false")
         << ",\"world_lifecycle_revision\":" << gState.worldLifecycleRevision
         << ",\"toggles\":" << toggles.str()
         << ",\"player_esp_color_index\":"
         << std::clamp(gState.playerEspStencil - 1, 0, 254)
         << ",\"entity_esp_color_index\":"
         << std::clamp(gState.entityEspColor, 0, 254)
         << ",\"view_mode\":\"" << JsonEscape(gState.viewMode) << "\""
         << ",\"chinese_room_name_fix_supported\":"
         << (chineseRoomNameFixSupported ? "true" : "false")
         << ",\"allow_midgame_join\":"
         << ((gState.toggles.find(kAllowMidgameJoinCommand) != gState.toggles.end() &&
              gState.toggles[kAllowMidgameJoinCommand]) ? "true" : "false")
         << ",\"anti_void_enabled\":"
         << (gState.toggles["legacy.WBP_PlayerModels.Button_5"] ? "true" : "false")
         << ",\"player_esp_enabled\":"
         << (gState.toggles["legacy.WBP_PlayerModels.Button_26"] ? "true" : "false")
         << ",\"flare_pull_enabled\":"
         << (gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_10"] ? "true" : "false")
         << ",\"skin_rgb_enabled\":"
         << (gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_2"] ? "true" : "false")
         << ",\"actor_card_visible\":"
         << (gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button"] ? "true" : "false")
         << ",\"game_version\":\"" << JsonEscape(gameVersion) << "\""
         << ",\"chat_visible\":"
         << (gState.chatVisible ? "true" : "false")
         << ",\"anti_room_crash_enabled\":" << (gState.antiRoomCrash ? "true" : "false")
         << ",\"anti_room_crash_item_limit\":" << gState.itemLimit
         << ",\"current_item_count\":" << gState.currentItemCount
         << ",\"entity_cleanup_pending\":" << (gState.entityCleanupPending ? "true" : "false")
         << ",\"entity_cleanup_destroyed\":" << gState.entityCleanupDestroyed
         << ",\"free_ocm_enabled\":"
         << ((gState.freeOcmController || gState.freeOcmPawn ||
              gState.freeOcmBackPawn) ? "true" : "false")
         << ",\"block_server_movement_packets\":"
         << (FunctionHook::ServerMovementBlockEnabled() ? "true" : "false")
         << ",\"block_server_movement_packets_count\":"
         << FunctionHook::ServerMovementBlockedCount()
         << ",\"block_server_movement_reassert_count\":"
         << FunctionHook::ServerMovementReassertCount()
         << ",\"block_server_movement_reassert_failure_count\":"
         << FunctionHook::ServerMovementReassertFailureCount()
         << ",\"anti_lag_shared_enabled\":"
         << (FunctionHook::AntiLagSharedEnabled() ? "true" : "false")
         << ",\"anti_lag_self_enabled\":"
         << (FunctionHook::AntiLagSelfEnabled() ? "true" : "false")
         << ",\"anti_lag_process_local_hook_enabled\":"
         << (FunctionHook::ProcessLocalScriptHookEnabled() ? "true" : "false")
         << ",\"anti_lag_normal_blocked_count\":"
         << FunctionHook::AntiLagNormalBlockedCount()
         << ",\"anti_lag_local_blocked_count\":"
         << FunctionHook::AntiLagLocalBlockedCount()
         << ",\"anti_lag_censor_bypass_count\":"
         << FunctionHook::AntiLagCensorBypassCount()
         << ",\"persistence_write_failure_count\":"
         << gPersistenceWriteFailureCount.load(std::memory_order_relaxed)
         << ",\"anti_void_z\":" << gState.antiVoidZ
         << ",\"automatic_scale\":" << gState.automaticScale
         << ",\"loop_hint_interval\":" << gState.loopHintInterval
         << ",\"loop_hint_duration\":" << gState.loopHintDuration
         << ",\"loop_hint_text\":\"" << JsonEscape(gState.loopHintText) << "\""
         << ",\"player_travel_target\":\"" << JsonEscape(gState.playerTravelTarget) << "\""
         << ",\"player_audio_filter\":\"" << JsonEscape(gState.playerAudioFilter) << "\""
         << ",\"sound_volume\":" << gState.soundVolume
         << ",\"sound_pitch\":" << gState.soundPitch
         << ",\"rotate_speed\":" << gState.rotateSpeed
         << ",\"flight_speed\":" << gState.flightSpeed
         << ",\"long_jump_speed_cap\":" << gState.longJumpSpeedCap
         << ",\"jump_high\":" << gState.jumpHigh
         << ",\"welcome_prefix\":\"" << JsonEscape(gState.welcomePrefix) << "\""
         << ",\"welcome_suffix\":\"" << JsonEscape(gState.welcomeSuffix) << "\""
         << ",\"welcome_sound_path\":\"" << JsonEscape(gState.welcomeSoundPath) << "\""
         << ",\"timed_message_interval\":" << gState.timedMessageInterval
         << ",\"timed_message_duration\":" << gState.timedMessageDuration
         << ",\"timed_message_text\":\"" << JsonEscape(gState.timedMessageText) << "\""
         << ",\"other_copy_content\":\"" << JsonEscape(gState.otherCopyContent) << "\""
         << ",\"other_file_path\":\"" << JsonEscape(gState.otherFilePath) << "\""
         << ",\"other_audio_path\":\"" << JsonEscape(gState.otherAudioPath) << "\""
         << ",\"hotkey_flight_distance\":" << gState.hotkeyFlightDistance
         << ",\"other_max_players\":" << gState.maxJoinPlayers
         << ",\"max_room_players\":" << gState.maxRoomPlayers
         << ",\"max_room_players_locked\":"
         << (gState.maxRoomPlayersLocked ? "true" : "false")
         << ",\"max_room_players_auto_blacklist\":"
         << (gState.maxRoomPlayersAutoBlacklist ? "true" : "false")
         << ",\"entity_esp_enabled\":"
         << (gState.entityEsp ? "true" : "false")
         << ",\"anti_cheat_hook_enabled\":"
         << (gState.antiCheatHookEnabled ? "true" : "false");
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryRuntimeOptions() noexcept {
    EnsureNativeBlacklistLoaded();
    SDK::UWorld* world = ExecutionWorld();
    std::vector<std::string> blacklistLabels;
    blacklistLabels.reserve(gState.blacklistSteamIds.size());
    const std::vector<native::PlayerHandle> optionPlayers =
        world ? native::Players(world) : std::vector<native::PlayerHandle>{};
    for (const auto& steamId : gState.blacklistSteamIds) {
        std::string label = steamId;
        for (const auto& player : optionPlayers) {
            if (native::SteamId(player) == steamId) {
                const std::string name = native::PlayerName(player);
                if (!name.empty()) label = name + " | " + steamId;
                break;
            }
        }
        blacklistLabels.push_back(label);
    }


    SDK::FString currentSession;
    if (world) {
        SDK::UAdvancedSessionsLibrary::GetCurrentSessionID_AsString(
            world, &currentSession);
    }
    const std::string current = currentSession.ToString();

    std::vector<std::string> sessionIds;
    std::vector<std::string> sessionLabels;
    {
        std::lock_guard<std::mutex> lock(gSessionCatalogMutex);
        if (gState.sessionLabels.size() != gState.sessionIds.size()) {
            gState.sessionLabels.clear();
            gState.sessionLabels.reserve(gState.sessionIds.size());
            for (const auto& id : gState.sessionIds) {
                gState.sessionLabels.push_back(id.empty()
                    ? std::string("会话ID: 未知 | 人数: 未知")
                    : std::string("会话ID: ") + id + " | 人数: 未知");
            }
        }
        if (!current.empty() &&
            std::find(gState.sessionIds.begin(), gState.sessionIds.end(), current) ==
                gState.sessionIds.end()) {
            const std::string baseLabel =
                "会话ID: " + current + " | 人数: 未知";
            gState.sessionIds.insert(gState.sessionIds.begin(), current);
            gState.sessionLabels.insert(gState.sessionLabels.begin(), baseLabel);
        }
        sessionIds = gState.sessionIds;
        sessionLabels = gState.sessionLabels;
    }
    if (!current.empty()) {
        const auto it = std::find(sessionIds.begin(), sessionIds.end(), current);
        if (it != sessionIds.end()) {
            const std::size_t index = static_cast<std::size_t>(
                it - sessionIds.begin());
            if (index < sessionLabels.size() &&
                sessionLabels[index].find(" | 当前房间") == std::string::npos) {
                sessionLabels[index] += " | 当前房间";
            }
        }
    }

    const double optionsNow = MonotonicSeconds();
    if (gState.behaviorTreeDisplayNames.empty()) {
        gState.behaviorTreeDisplayNames.push_back("不更改行为树");
        gState.behaviorTreeObjectPaths.push_back("");
    }
    // Never launch a GObjects/AssetRegistry rescan from generic UI polling.
    // The dedicated refresh commands populate these catalogs on connection or
    // ComboBox opening; runtime-options only publishes the last snapshot.
    if (gState.costumeDisplayNames.empty() &&
        gState.lastCostumeCatalogRefreshAt <= 0.0) {
        gState.lastCostumeCatalogRefreshAt = optionsNow;
    }
    if (gState.behaviorTreeDisplayNames.empty()) {
        gState.behaviorTreeDisplayNames.push_back("不更改行为树");
        gState.behaviorTreeObjectPaths.push_back("");
    }
    // Python has no Blueprint ComboBox OnOpening event. The one-second
    // runtime-options poll is the native equivalent: it rebuilds exactly the
    // independent WBP_PlayerLocalition `characetrs` cache and publishes the
    // same actor-order indexes used by Button_50/Button_51.
    RefreshV3LocationCharacterCache(world);
    std::vector<int> locationCharacterIndexes;
    locationCharacterIndexes.reserve(gState.locationCharacters.size());
    for (std::size_t i = 0; i < gState.locationCharacters.size(); ++i) {
        locationCharacterIndexes.push_back(static_cast<int>(i));
    }

    std::vector<int> costumeIndexes;
    costumeIndexes.reserve(gState.costumeObjects.size());
    for (std::size_t index = 0; index < gState.costumeObjects.size(); ++index) {
        costumeIndexes.push_back(static_cast<int>(index));
    }

    std::ostringstream data;
    data << "\"chat_visible\":"
         << (gState.chatVisible ? "true" : "false")
         << ",\"runtime_chat_presets\":" << JsonStringArray(gState.messagePresets)
         << ",\"message_preset_selected_index\":"
         << gState.messagePresetSelectedIndex

         << ",\"runtime_player_blacklist\":" << JsonStringArray(blacklistLabels)
         << ",\"runtime_player_blacklist_values\":" << JsonStringArray(gState.blacklistSteamIds)
         << ",\"runtime_sessions\":" << JsonStringArray(sessionLabels)
         << ",\"runtime_session_values\":" << JsonStringArray(sessionIds)
         << ",\"runtime_player_skins\":" << JsonStringArray(gState.costumeDisplayNames)
         << ",\"runtime_player_skin_values\":" << JsonIntArray(costumeIndexes)
         << ",\"runtime_behavior_trees\":" << JsonStringArray(gState.behaviorTreeDisplayNames)
         << ",\"runtime_behavior_tree_values\":" << JsonStringArray(gState.behaviorTreeObjectPaths)
         << ",\"runtime_location_characters\":" << JsonStringArray(gState.locationCharacterNames)
         << ",\"runtime_location_character_values\":" << JsonIntArray(locationCharacterIndexes)
         << ",\"runtime_violation_messages\":" << JsonStringArray(gState.violationMessages);
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryCostumeCatalog() noexcept {
    // Independent skin catalog: exact live UCostume instances, not Blueprint
    // scanning and not AssetRegistry.  `values` are aligned integer indexes so
    // Python sends the same row back and AssignCostumeRPC receives the cached
    // object reference directly.
    gState.costumeDisplayNames.clear();
    gState.costumeObjects.clear();
    gState.costumeObjectPaths.clear();
    gState.lastCostumeCatalogRefreshAt = 0.0;

    const bool loaded = RefreshCostumeCatalogProtected();
    gState.lastCostumeCatalogRefreshAt = MonotonicSeconds();
    if (!loaded || gState.costumeObjects.empty()) {
        return Fail("costume_instances_empty");
    }

    std::vector<int> indexes;
    indexes.reserve(gState.costumeObjects.size());
    for (std::size_t index = 0; index < gState.costumeObjects.size(); ++index) {
        indexes.push_back(static_cast<int>(index));
    }

    std::ostringstream data;
    data << "\"display_names\":"
         << JsonStringArray(gState.costumeDisplayNames)
         << ",\"object_paths\":"
         << JsonStringArray(gState.costumeObjectPaths)
         << ",\"values\":" << JsonIntArray(indexes)
         << ",\"count\":" << gState.costumeDisplayNames.size();
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryMapRuntimeState() noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");

    int difficultyIndex = gState.difficultyIndex;
    int maxPlayers = gState.maxPlayers;
    float sanityDecrement = gState.sanityDecrementAmount;
    float elevatorSpeed = gState.elevatorMovementSpeed;

    SDK::UGameInstance* gameInstance = SDK::UGameplayStatics::GetGameInstance(world);
    if (gameInstance &&
        gameInstance->IsA(SDK::UBP_MyGameInstance_C::StaticClass())) {
        auto* typed = static_cast<SDK::UBP_MyGameInstance_C*>(gameInstance);
        difficultyIndex = static_cast<int>(typed->Difficulty);
        maxPlayers = typed->MaxPlayers;
    }

    // GameMode and GameState are direct UWorld-owned pointers. Do not pay for
    // three GetActorOfClass world traversals on every high-frequency UI poll.
    SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
    if (gameMode && gameMode->IsA(SDK::AMP_GameMode_C::StaticClass())) {
        sanityDecrement =
            static_cast<SDK::AMP_GameMode_C*>(gameMode)->SanityDecrementAmount;
    }

    SDK::ABP_Elevator_C* elevator = gState.cachedMapElevator;
    if (!native::IsLiveActor(elevator, world)) {
        elevator = nullptr;
        gState.cachedMapElevator = nullptr;
        if (!gState.mapElevatorResolveComplete) {
            SDK::AActor* actor = SDK::UGameplayStatics::GetActorOfClass(
                world, SDK::ABP_Elevator_C::StaticClass());
            if (actor && actor->IsA(SDK::ABP_Elevator_C::StaticClass())) {
                elevator = static_cast<SDK::ABP_Elevator_C*>(actor);
                gState.cachedMapElevator = elevator;
            }
            gState.mapElevatorResolveComplete = true;
        }
    }
    if (elevator) elevatorSpeed = elevator->MovementSpeed;

    SDK::AGameStateBase* gameState = SDK::UGameplayStatics::GetGameState(world);
    if (gameState && gameState->IsA(SDK::ALobby_GS_C::StaticClass())) {
        maxPlayers = static_cast<SDK::ALobby_GS_C*>(gameState)->MaxPlayers;
    }

    difficultyIndex = std::clamp(difficultyIndex, 0, 3);
    static constexpr std::array<const char*, 4> kDifficultyTooltips{
        "当前简单", "当前普通", "当前困难", "当前梦魇"};
    gState.difficultyIndex = difficultyIndex;
    gState.maxPlayers = maxPlayers;
    gState.sanityDecrementAmount = sanityDecrement;
    gState.elevatorMovementSpeed = elevatorSpeed;

    EnsureMapTransformWorldState(world);
    auto& mapState = gState.mapResizerTransform;
    const SDK::FVector activeMapPivot = mapState.worldCenter;
    const int mapVanillaClientCount = world->NetDriver
        ? std::clamp(world->NetDriver->ClientConnections.Num(), 0, 1024)
        : 0;
    const int mapVanillaSyncPending = mapState.attachmentSyncPending
        ? static_cast<int>(mapState.levelActors.size())
        : 0;

    std::ostringstream data;
    data << "\"difficulty_tooltip\":\""
         << kDifficultyTooltips[static_cast<std::size_t>(difficultyIndex)] << "\""
         << ",\"difficulty_index\":" << difficultyIndex
         << ",\"sanity_decrement_amount\":" << sanityDecrement
         << ",\"elevator_movement_speed\":" << elevatorSpeed
         << ",\"max_players\":" << maxPlayers
         << ",\"map_transform_location_x\":" << mapState.translation.X
         << ",\"map_transform_location_y\":" << mapState.translation.Y
         << ",\"map_transform_location_z\":" << mapState.translation.Z
         << ",\"map_transform_rotation_x\":" << mapState.rotation.Pitch
         << ",\"map_transform_rotation_y\":" << mapState.rotation.Yaw
         << ",\"map_transform_rotation_z\":" << mapState.rotation.Roll
         << ",\"map_transform_uniform_scale\":" << mapState.scale.X
         << ",\"map_transform_scale_x\":" << mapState.scale.X
         << ",\"map_transform_scale_y\":" << mapState.scale.Y
         << ",\"map_transform_scale_z\":" << mapState.scale.Z
         << ",\"map_transform_pivot_mode\":\"" << JsonEscape(mapState.pivotMode) << "\""
         << ",\"map_transform_pivot_x\":" << mapState.customPivot.X
         << ",\"map_transform_pivot_y\":" << mapState.customPivot.Y
         << ",\"map_transform_pivot_z\":" << mapState.customPivot.Z
         << ",\"map_transform_active_pivot_x\":" << activeMapPivot.X
         << ",\"map_transform_active_pivot_y\":" << activeMapPivot.Y
         << ",\"map_transform_active_pivot_z\":" << activeMapPivot.Z
         << ",\"map_transform_actor_count\":" << mapState.levelActors.size()
         << ",\"map_transform_model_component_count\":0"
         << ",\"map_transform_skipped_runtime_actors\":0"
         << ",\"map_transform_skipped_nested_actors\":0"
         << ",\"map_transform_skipped_attached_gameplay\":0"
         << ",\"map_transform_vanilla_network_active\":"
         << (mapState.transformed ? "true" : "false")
         << ",\"map_transform_vanilla_client_count\":" << mapVanillaClientCount
         << ",\"map_transform_vanilla_sync_pending\":" << mapVanillaSyncPending
         << ",\"map_transform_state\":\"" << JsonEscape(mapState.status) << "\""
         << ",\"map_transform_sync_phase\":\"" << (mapState.attachmentSyncPending ? "attachment_sync" : "idle") << "\""
         << ",\"map_transform_scale_supported\":true"
         << ",\"map_transform_uniform_scale_only\":false"
         << ",\"map_transform_vanilla_transform_synced\":true"
         << ",\"map_transform_vanilla_unsupported_bsp\":0"
         << ",\"map_transform_last_error\":\"" << JsonEscape(mapState.lastError) << "\""
         << ",\"no_fall_damage_enabled\":" << (gState.noFallDamage ? "true" : "false")
         << ",\"skip_bunker_animation_enabled\":" << (gState.skipBunkerAnimation ? "true" : "false");
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryActorRuntimeState(const std::string& requestJson) noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    // A forced UI refresh can arrive immediately after travel, before the
    // replacement pawn and streamed actor set are ready. Do not turn that
    // request into a synchronous world scan; the next normal poll will retry
    // once the lifecycle reapply window has settled.
    if (gState.persistentWorldReapplyPending) {
        const double now = MonotonicSeconds();
        const bool settling = gState.persistentWorldReapplyStartedAt <= 0.0 ||
            now < gState.persistentWorldReapplyStartedAt ||
            now - gState.persistentWorldReapplyStartedAt < 2.0;
        if (settling || !SDK::UGameplayStatics::GetPlayerPawn(world, 0)) {
            return Fail("active_game_world_not_ready");
        }
    }
    RemoveDeadRecords(&gState.spawnedEntities, world);
    RemoveDeadRecords(&gState.spawnedObjects, world);

    float entitySpeed = 0.0f;
    const int index = ReadInt(requestJson, "entity_index", -1);
    if (index >= 0 && index < static_cast<int>(gState.spawnedEntities.size())) {
        SDK::AActor* actor = gState.spawnedEntities[static_cast<std::size_t>(index)].actor;
        if (actor && actor->IsA(SDK::ACharacter::StaticClass())) {
            auto* character = static_cast<SDK::ACharacter*>(actor);
            if (character->CharacterMovement) entitySpeed = character->CharacterMovement->MaxWalkSpeed;
        }
    }

    // Dynamic Actor/AMSE lists are served by dedicated list commands. Do not
    // build display-name vectors or read the AMSE config file in the periodic
    // actor state Getter; that work used to land on the render thread.
    const int actorCount = static_cast<int>(gState.amseRecords.size());
    const int deleteCount = static_cast<int>(gState.amseDeleteActors.size());
    const int moveCount = static_cast<int>(gState.amseMoveRecords.size());
    const SDK::FVector pointA = gState.savedLocations.contains(-100)
        ? gState.savedLocations[-100] : SDK::FVector{};
    const SDK::FVector pointB = gState.savedLocations.contains(-101)
        ? gState.savedLocations[-101] : SDK::FVector{};

    std::ostringstream data;
    data << "\"spawn_actor_location_x\":" << gState.entitySpawnLocation.X
         << ",\"spawn_actor_location_y\":" << gState.entitySpawnLocation.Y
         << ",\"spawn_actor_location_z\":" << gState.entitySpawnLocation.Z
         << ",\"spawn_actor_scale_x\":" << gState.entitySpawnScale.X
         << ",\"spawn_actor_scale_y\":" << gState.entitySpawnScale.Y
         << ",\"spawn_actor_scale_z\":" << gState.entitySpawnScale.Z
         << ",\"spawn_actor_item_count\":" << gState.itemSpawnCount
         << ",\"spawned_entity_revision\":" << gState.entityRevision
         << ",\"spawned_entity_count\":" << gState.spawnedEntities.size()
         << ",\"spawn_object_location_x\":" << gState.objectSpawnLocation.X
         << ",\"spawn_object_location_y\":" << gState.objectSpawnLocation.Y
         << ",\"spawn_object_location_z\":" << gState.objectSpawnLocation.Z
         << ",\"spawn_object_scale_x\":" << gState.objectSpawnScale.X
         << ",\"spawn_object_scale_y\":" << gState.objectSpawnScale.Y
         << ",\"spawn_object_scale_z\":" << gState.objectSpawnScale.Z
         << ",\"spawn_object_rotation_pitch\":" << gState.objectSpawnRotation.Pitch
         << ",\"spawn_object_rotation_yaw\":" << gState.objectSpawnRotation.Yaw
         << ",\"spawn_object_rotation_roll\":" << gState.objectSpawnRotation.Roll
         << ",\"spawn_object_batch_rows\":" << gState.batchRows
         << ",\"spawn_object_batch_columns\":" << gState.batchColumns
         << ",\"spawn_object_batch_row_spacing\":" << gState.batchRowSpacing
         << ",\"spawn_object_batch_column_spacing\":" << gState.batchColumnSpacing
         << ",\"spawned_object_revision\":" << gState.objectRevision
         << ",\"spawned_object_count\":" << gState.spawnedObjects.size()
         << ",\"custom_class_revision\":" << gState.classRevision
         << ",\"custom_class_count\":" << gState.collectedClasses.size()
         << ",\"entity_movement_speed\":" << entitySpeed
         << ",\"entity_esp_enabled\":" << (gState.entityEsp ? "true" : "false")
         << ",\"entity_esp_color_index\":" << gState.entityEspColor
         << ",\"track_recording_enabled\":" << (gState.recordingTrack ? "true" : "false")
         << ",\"track_preview_active\":" << (gState.trackPreviewActive ? "true" : "false")
         << ",\"track_view_active\":" << (gState.trackViewActive ? "true" : "false")
         << ",\"privileged_runtime_features\":true"
         << ",\"amse_point_a_valid\":" << (gState.savedLocations.contains(-100) ? "true" : "false")
         << ",\"amse_point_a_x\":" << pointA.X << ",\"amse_point_a_y\":" << pointA.Y << ",\"amse_point_a_z\":" << pointA.Z
         << ",\"amse_point_b_valid\":" << (gState.savedLocations.contains(-101) ? "true" : "false")
         << ",\"amse_point_b_x\":" << pointB.X << ",\"amse_point_b_y\":" << pointB.Y << ",\"amse_point_b_z\":" << pointB.Z
         << ",\"amse_auto_load_enabled\":" << (gState.amseAutoLoad ? "true" : "false")
         << ",\"amse_selection_revision\":" << gState.amseRevision
         << ",\"amse_actor_count\":" << actorCount
         << ",\"amse_delete_record_count\":" << deleteCount
         << ",\"amse_move_record_count\":" << moveCount
         << ",\"amse_autoload_revision\":" << gState.autoLoadRevision
         << ",\"amse_autoload_count\":" << gState.autoLoads.size()
         << ",\"runtime_lists_included\":false";
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryDynamicContext() noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    const auto players = native::Players(world);
    std::vector<std::string> names, steamIds, steamNames;
    std::ostringstream localFlags;
    localFlags << '[';
    for (std::size_t i = 0; i < players.size(); ++i) {
        names.push_back(native::PlayerName(players[i]));
        steamIds.push_back(native::SteamId(players[i]));
        steamNames.push_back(native::SteamName(players[i]));
        if (i) localFlags << ',';
        localFlags << (players[i].local ? "true" : "false");
    }
    localFlags << ']';
    std::ostringstream data;
    data << "\"type\":\"SEMOD_DYNAMIC_NATIVE_V3\""
         << ",\"map_name\":\"" << JsonEscape(world->GetName()) << "\""
         << ",\"players\":{\"player_names\":" << JsonStringArray(names)
         << ",\"steam_ids\":" << JsonStringArray(steamIds)
         << ",\"steam_names\":" << JsonStringArray(steamNames)
         << ",\"is_local\":" << localFlags.str() << '}';
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryPlayerTransform(const std::string& requestJson) noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    native::PlayerHandle player = native::Player(world, ReadInt(requestJson, "player_index", 0));
    if (!player.pawn) return Fail("player_pawn_not_found");
    const SDK::FVector location = player.pawn->K2_GetActorLocation();
    const SDK::FRotator actorRotation = player.pawn->K2_GetActorRotation();
    SDK::FRotator controlRotation = actorRotation;
    SDK::FRotator cameraRotation = actorRotation;
    SDK::FVector cameraLocation = location;
    if (player.controller) {
        controlRotation = player.controller->GetControlRotation();
        if (player.controller->PlayerCameraManager) {
            cameraRotation = player.controller->PlayerCameraManager->GetCameraRotation();
            cameraLocation = player.controller->PlayerCameraManager->GetCameraLocation();
        }
    }
    const SDK::FVector actorForward = SDK::UKismetMathLibrary::GetForwardVector(actorRotation);
    const SDK::FVector controlForward = SDK::UKismetMathLibrary::GetForwardVector(controlRotation);
    const SDK::FVector viewForward = SDK::UKismetMathLibrary::GetForwardVector(cameraRotation);
    const SDK::FVector right = SDK::UKismetMathLibrary::GetRightVector(cameraRotation);
    const SDK::FVector up = SDK::UKismetMathLibrary::GetUpVector(cameraRotation);
    std::ostringstream data;
    data << "\"player_index\":" << player.index
         << ",\"available\":true,\"source\":\"native_player_array\""
         << ",\"location_world\":" << JsonVector(location)
         << ",\"location\":" << JsonVector(location)
         << ",\"actor_rotation\":" << JsonRotator(actorRotation)
         << ",\"control_rotation\":" << JsonRotator(controlRotation)
         << ",\"view_rotation\":" << JsonRotator(cameraRotation)
         << ",\"camera_rotation\":" << JsonRotator(cameraRotation)
         << ",\"camera_location\":" << JsonVector(cameraLocation)
         << ",\"view_forward\":" << JsonVector(viewForward)
         << ",\"control_forward\":" << JsonVector(controlForward)
         << ",\"actor_forward\":" << JsonVector(actorForward)
         << ",\"right\":" << JsonVector(right)
         << ",\"up\":" << JsonVector(up)
         << ",\"control_rotation_available\":" << (player.controller ? "true" : "false")
         << ",\"camera_available\":" << (player.controller && player.controller->PlayerCameraManager ? "true" : "false");
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryCrosshairTrace(const std::string& requestJson) noexcept {
    SDK::UWorld* world = ExecutionWorld();
    if (!world) return Fail("active_game_world_not_ready");
    const int playerIndex = ReadInt(requestJson, "player_index", 0);
    SDK::APlayerController* controller =
        SDK::UGameplayStatics::GetPlayerController(world, playerIndex);
    SDK::FHitResult hitResult{};
    const bool traced = ActorCardCrosshairTrace(world, controller, &hitResult);
    SDK::AActor* actor = traced ? hitResult.Actor.Get() : nullptr;
    if (!native::IsLiveActor(actor, world)) {
        return Ok("\"player_index\":" + std::to_string(playerIndex) + ",\"hit\":false");
    }

    const SDK::FVector impactPoint{
        hitResult.ImpactPoint.X,
        hitResult.ImpactPoint.Y,
        hitResult.ImpactPoint.Z};
    const SDK::FVector location = actor->K2_GetActorLocation();
    const std::string actorDisplayName =
        SDK::UKismetSystemLibrary::GetDisplayName(actor).ToString();
    const std::string classDisplayName =
        SDK::UKismetSystemLibrary::GetClassDisplayName(actor->Class).ToString();
    const ActorCardClassification classification = ClassifyActorCardActor(actor);
    const ActorClassPosition classPosition = FindActorClassPosition(world, actor);
    const std::string distanceText = "距离: " +
        SDK::UKismetStringLibrary::Conv_FloatToString(hitResult.Distance).ToString();
    const std::string indexText = classDisplayName + "        " +
        std::to_string(classPosition.index) + "/" +
        std::to_string(classPosition.lastIndex);

    std::ostringstream data;
    data << "\"player_index\":" << playerIndex << ",\"hit\":true"
         << ",\"actor_name\":\"" << JsonEscape(actor->GetName()) << "\""
         << ",\"actor_display_name\":\"" << JsonEscape(actorDisplayName) << "\""
         << ",\"actor_class\":\"" << JsonEscape(native::ClassPath(actor)) << "\""
         << ",\"actor_class_name\":\"" << JsonEscape(actor->Class->GetName()) << "\""
         << ",\"class_display_name\":\"" << JsonEscape(classDisplayName) << "\""
         << ",\"category\":\"" << classification.category << "\""
         << ",\"localized_name\":\"" << JsonEscape(std::string(classification.localizedName)) << "\""
         << ",\"distance\":" << hitResult.Distance
         << ",\"distance_text\":\"" << JsonEscape(distanceText) << "\""
         << ",\"impact_point\":" << JsonVector(impactPoint)
         << ",\"actor_location\":" << JsonVector(location)
         << ",\"actor_rotation\":" << JsonRotator(actor->K2_GetActorRotation())
         << ",\"actor_scale\":" << JsonVector(actor->GetActorScale3D())
         << ",\"same_class_index\":" << classPosition.index
         << ",\"same_class_last_index\":" << classPosition.lastIndex
         << ",\"class_index_text\":\"" << JsonEscape(indexText) << "\"";
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QuerySpawnedEntities() noexcept {
    SDK::UWorld* world = ExecutionWorld();
    RemoveDeadRecords(&gState.spawnedEntities, world);
    return Ok("\"revision\":" + std::to_string(gState.entityRevision) +
        ",\"display_names\":" + JsonStringArray(RecordNames(gState.spawnedEntities)) +
        ",\"class_paths\":" + JsonStringArray(RecordPaths(gState.spawnedEntities)));
}

GameTaskResult NativeRuntime::QuerySpawnedObjects() noexcept {
    SDK::UWorld* world = ExecutionWorld();
    RemoveDeadRecords(&gState.spawnedObjects, world);
    return Ok("\"revision\":" + std::to_string(gState.objectRevision) +
        ",\"display_names\":" + JsonStringArray(RecordNames(gState.spawnedObjects)) +
        ",\"class_paths\":" + JsonStringArray(RecordPaths(gState.spawnedObjects)));
}

GameTaskResult NativeRuntime::QueryCollectedClasses() noexcept {
    std::vector<std::string> display;
    for (const auto& path : gState.collectedClasses) {
        const auto slash = path.find_last_of('/');
        display.push_back(slash == std::string::npos ? path : path.substr(slash + 1));
    }
    return Ok("\"revision\":" + std::to_string(gState.classRevision) +
        ",\"display_names\":" + JsonStringArray(display) +
        ",\"class_paths\":" + JsonStringArray(gState.collectedClasses));
}

GameTaskResult NativeRuntime::QueryAMSESelection() noexcept {
    std::vector<std::string> names;
    names.reserve(
        gState.amseRecords.size() + gState.amseDeleteActors.size() +
        gState.amseMoveRecords.size());
    for (const AMSERecord& record : gState.amseRecords) {
        names.push_back(record.name);
    }
    for (const std::string& pathValue : gState.amseDeleteActors) {
        names.push_back("加载时销毁: " + pathValue);
    }
    for (const AMSEMoveRecord& move : gState.amseMoveRecords) {
        SDK::FVector location{};
        SDK::FRotator rotation{};
        SDK::FVector scale{1.0f, 1.0f, 1.0f};
        SDK::UKismetMathLibrary::BreakTransform(
            move.transform, &location, &rotation, &scale);
        std::ostringstream label;
        label << "移动: " << move.actorPath
              << " 到X: " << location.X
              << " Y: " << location.Y
              << " Z: " << location.Z;
        names.push_back(label.str());
    }
    std::ostringstream data;
    data << "\"revision\":" << gState.amseRevision
         << ",\"actor_count\":" << gState.amseRecords.size()
         << ",\"delete_record_count\":" << gState.amseDeleteActors.size()
         << ",\"move_record_count\":" << gState.amseMoveRecords.size()
         << ",\"display_names\":" << JsonStringArray(names);
    return Ok(data.str());
}

GameTaskResult NativeRuntime::QueryAMSEAutoLoad() noexcept {
    LoadAMSEAutoLoadConfig();
    std::vector<std::string> display, saves, maps;
    for (const auto& item : gState.autoLoads) {
        display.push_back(item.saveName + " @ " + item.mapName);
        saves.push_back(item.saveName);
        maps.push_back(item.mapName);
    }
    return Ok("\"revision\":" + std::to_string(gState.autoLoadRevision) +
        ",\"display_names\":" + JsonStringArray(display) +
        ",\"save_names\":" + JsonStringArray(saves) +
        ",\"map_names\":" + JsonStringArray(maps));
}


bool NativeRuntime::IsAntiCrashEnabled() const noexcept {
    return CrashGuard::Instance().IsEnabled();
}

bool NativeRuntime::IsThirdPersonFrameHookEnabled() noexcept {
    return gThirdPersonFrameHookEnabled.load(std::memory_order_relaxed);
}

bool NativeRuntime::IsDriveHookEnabled() noexcept {
    return DriveVehicleSystem::Instance().HookEnabled();
}

bool NativeRuntime::ShouldDispatchDriveHook(
    SDK::UObject* object,
    SDK::UFunction* function,
    const char* functionName) noexcept {
    return DriveVehicleSystem::Instance().ShouldInspect(
        object, function, functionName);
}

void NativeRuntime::OnPostDriveProcessEvent(
    SDK::UObject* object,
    SDK::UFunction* function,
    const char* functionName) noexcept {
    DriveVehicleSystem::Instance().OnPostProcessEvent(
        object, function, functionName);
}

void NativeRuntime::RecordProcessEventFault(
    SDK::UFunction* function,
    unsigned long sehCode,
    bool originalCall) noexcept {
    CrashGuard::Snapshot snapshot = CrashGuard::ConsumeThreadSnapshot();
    if (snapshot.code == 0) snapshot.code = static_cast<DWORD>(sehCode);
    (void)CrashGuard::Instance().WriteReport(function, originalCall, snapshot);
    std::ostringstream message;
    message << (originalCall ? "ProcessEvent原函数异常" : "SEMOD事件处理异常")
            << " | SEH=0x" << std::hex << std::uppercase << sehCode
            << " | Function=" << (function ? function->GetName() : std::string("<null>"));
    AddViolationMessage(message.str());
}

bool NativeRuntime::ShouldInspectProcessEvent(
    SDK::UObject* object,
    SDK::UFunction* function,
    const char* functionName) noexcept {
    if (!object || !function || !functionName || !*functionName) {
        return false;
    }
    if (DriveVehicleSystem::Instance().ShouldInspect(
            object, function, functionName)) {
        return true;
    }
    if (gTrustedInternalRpcDepth > 0) return false;

    // This is the high-frequency filter for the global ProcessEvent detour.
    // Do not enter the full runtime module for the thousands of unrelated UE4
    // calls made every frame. Every name below corresponds to an actual branch
    // in OnProcessEvent; no gameplay hook is dropped.
    if (std::strcmp(functionName, "ReceiveTick") == 0 ||
        std::strncmp(functionName, "ExecuteUbergraph_", 17) == 0) {
        return IsNativeDisplayShellClass(object);
    }
    if (std::strcmp(functionName, "ReceiveBeginPlay") == 0) {
        if (object->IsA(SDK::APlayerController::StaticClass()) ||
            object->IsA(SDK::APawn::StaticClass())) return true;
        if (IsNativeDisplayShellClass(object)) return true;
        if (object->IsA(SDK::AGameSession::StaticClass()) ||
            IsObjectClassNamed(object, "BP_Elevator_C")) {
            return true;
        }
        if (object->IsA(SDK::AActor::StaticClass()) && object->Class &&
            object->Class->GetName() == "BP_DeathSlide_C") {
            return true;
        }
        if (object->IsA(SDK::AActor::StaticClass())) {
            return true;
        }
        return gState.antiCheatHookEnabled &&
            (IsObjectClassNamed(object, "BP_Dismembered_C") ||
             IsObjectClassNamed(object, "BP_Ragdoll_C"));
    }
    if (std::strcmp(functionName, "UserConstructionScript") == 0) {
        return object->IsA(SDK::AActor::StaticClass());
    }
    if (std::strcmp(functionName, "SR_Update_Chat") == 0 ||
        std::strcmp(functionName, "OC_Update_Chat") == 0) {
        return !gState.blacklistSteamIds.empty() &&
            IsObjectClassNamed(object, "ChatComponent_C");
    }
    if (std::strcmp(functionName, "OnSuccess_C619554E4A736403075EDF9C053CCDC1") == 0 ||
        std::strcmp(functionName, "OnFailure_C619554E4A736403075EDF9C053CCDC1") == 0) {
        return gState.eosGameJoin.searchingLiveSession &&
            object == gState.eosGameJoin.searchFlow &&
            IsObjectClassNamed(object, "BP_FindSessionFlow_C");
    }
    if (!gState.antiCheatHookEnabled) return false;
    return std::strcmp(functionName, "SpawnEquipItem_SERVER") == 0 ||
        std::strcmp(functionName, "StartClimbingBot_SERVER") == 0 ||
        std::strcmp(functionName, "StartPushingActor_SERVER") == 0 ||
        std::strcmp(functionName, "ReceiveUnpossessed") == 0;
}

bool NativeRuntime::OnProcessEvent(
    SDK::UObject* object,
    SDK::UFunction* function,
    void* params) noexcept {
    if (!object || !function) return false;
    const std::string resolvedName = function->GetName();
    return OnProcessEvent(object, function, params, resolvedName.c_str());
}

bool NativeRuntime::OnProcessEvent(
    SDK::UObject* object,
    SDK::UFunction* function,
    void* params,
    const char* functionNameValue) noexcept {
    if (!object || !function || !functionNameValue) return false;

    if (DriveVehicleSystem::Instance().ShouldInspect(
            object, function, functionNameValue)) {
        const bool cancelDrive = DriveVehicleSystem::Instance().OnProcessEvent(
            object, function, params, functionNameValue);
        if (cancelDrive) return true;
        // For observed ServerMove* RPCs continue into the stock runtime hook;
        // no other SEMOD branch matches them, so this remains effectively free.
    }

    // Calls issued by SEMOD's own native implementation must still reach the
    // game's RPC implementation.  In particular, the authored NoHost_Teleport
    // helper intentionally sends StartPushingActor_SERVER with a null
    // PushableActor, which the anti-cheat correctly blocks for untrusted game
    // traffic.  The scoped flag only covers our synchronous internal call.
    if (gTrustedInternalRpcDepth > 0) return false;

    const std::string_view functionName(functionNameValue);

    // BP_FindSessionFlow is used as a short-lived bridge back into the game's
    // initialized OnlineSubsystemEOS. Consume the live result synchronously in
    // this callback; never copy/store FBlueprintSessionResult beyond it.
    if (gState.eosGameJoin.searchingLiveSession &&
        object == gState.eosGameJoin.searchFlow &&
        IsObjectClassNamed(object, "BP_FindSessionFlow_C")) {
        if (functionName == "OnSuccess_C619554E4A736403075EDF9C053CCDC1" && params) {
            auto* call = static_cast<
                SDK::Params::BP_FindSessionFlow_C_OnSuccess_C619554E4A736403075EDF9C053CCDC1*>(
                    params);
            SDK::UWorld* joinWorld = semod::world::CurrentGameWorld();
            if (!joinWorld) joinWorld = gState.eosGameJoin.startWorld;
            HandleGameOwnedEosSearchSuccess(
                joinWorld,
                static_cast<SDK::UBP_FindSessionFlow_C*>(object),
                call->Results_0);
            return false;
        }
        if (functionName == "OnFailure_C619554E4A736403075EDF9C053CCDC1") {
            SetEosGameJoinError("eos_game_live_session_search_failed");
            return false;
        }
    }

    // Tick detects changes to the actual local controller/pawn. AI Pawn
    // BeginPlay must not reset every persistent feature or restart world scans.

    // Playernameshow_C / Playerinvscard_C / Playerstartshow_C are retained
    // only as SCS containers for their authored WidgetComponent templates.
    // Their Blueprint BeginPlay/Tick graphs must never execute: dynamic player
    // counts, host/client selection, transforms and widget data are all driven
    // by the DLL maintainers above. This also neutralizes any stale fixed-36
    // shell Actor left by an older SEMOD build.
    if (IsNativeDisplayShellClass(object) &&
        (functionName == "ReceiveBeginPlay" ||
         functionName == "ReceiveTick" ||
         functionName.starts_with("ExecuteUbergraph_"))) {
        if (functionName == "ReceiveBeginPlay" &&
            !IsDisplayShellFeatureEnabled(object) &&
            object->IsA(SDK::AActor::StaticClass())) {
            static_cast<SDK::AActor*>(object)->K2_DestroyActor();
        }
        return true;
    }

    if (functionName == "ReceiveBeginPlay" &&
        object->IsA(SDK::AActor::StaticClass()) && object->Class &&
        object->Class->GetName() == "BP_DeathSlide_C") {
        gState.deathSlideActor = static_cast<SDK::AActor*>(object);
        gState.deathSlideResolveComplete = true;
    }

    if (functionName == "ReceiveBeginPlay" &&
        object->IsA(SDK::AGameSession::StaticClass())) {
        gState.cachedGameSession = static_cast<SDK::AGameSession*>(object);
        gState.gameSessionResolveComplete = true;
    }
    if (functionName == "ReceiveBeginPlay" &&
        IsObjectClassNamed(object, "BP_Elevator_C")) {
        gState.cachedMapElevator = static_cast<SDK::ABP_Elevator_C*>(object);
        gState.mapElevatorResolveComplete = true;
    }

    if ((functionName == "ReceiveBeginPlay" || functionName == "UserConstructionScript") &&
        gState.entityIndexThreadId == GetCurrentThreadId() &&
        object->IsA(SDK::AActor::StaticClass())) {
        auto* actor = static_cast<SDK::AActor*>(object);
        TrackEntityActor(actor, semod::world::ActorWorld(actor));
    }

    // Persistent entity ESP must include actors created after the switch was
    // enabled. ReceiveBeginPlay runs after the Blueprint's components exist,
    // so apply CustomDepth immediately and request one follow-up sweep for any
    // components the actor creates later in its own BeginPlay graph.
    if ((functionName == "ReceiveBeginPlay" ||
         functionName == "UserConstructionScript") &&
        gState.entityEsp &&
        object->IsA(SDK::AActor::StaticClass())) {
        auto* actor = static_cast<SDK::AActor*>(object);
        if (IsEntityActor(actor)) {
            SetActorCustomDepth(
                actor, true, std::clamp(gState.entityEspColor + 1, 1, 255));
            gState.espReconcilePending = true;
            // World cleanup and post-process creation belong to Tick. An
            // incoming actor can BeginPlay before the viewport publishes it.
        }
    }

    // Chat content blacklist must run at the ChatComponent RPC/event boundary,
    // before WB_ChatMessage widgets are created.  Both the server relay and
    // owning-client receive path are covered so local host/client behavior is
    // identical and no one-frame blocked message flashes on screen.
    if ((functionName == "SR_Update_Chat" || functionName == "OC_Update_Chat") &&
        params && IsObjectClassNamed(object, "ChatComponent_C")) {
        if (functionName == "SR_Update_Chat") {
            auto* call = static_cast<SDK::Params::ChatComponent_C_SR_Update_Chat*>(params);
            if (ChatMessageMatchesBlacklist(call->Message)) return true;
        }
        if (functionName == "OC_Update_Chat") {
            auto* call = static_cast<SDK::Params::ChatComponent_C_OC_Update_Chat*>(params);
            if (ChatMessageMatchesBlacklist(call->Message)) return true;
        }
    }

    const bool hookAntiCheat =
        gState.antiCheatHookEnabled;
    if (!hookAntiCheat) return false;
    const bool isDemo = IsObjectClassNamed(object, "BPCharacter_Demo_C");

    auto findEventPlayer = [&]() -> native::PlayerHandle {
        SDK::UWorld* world = semod::world::CurrentGameWorld();
        if (!world) return {};
        auto players = native::Players(world);
        for (auto& player : players) {
            if (player.pawn == object || player.controller == object || player.state == object) {
                return player;
            }
        }
        return {};
    };

    auto rejectPlayerEvent = [&](const std::string& operation) {
        SDK::UWorld* world = semod::world::CurrentGameWorld();
        native::PlayerHandle player = findEventPlayer();
        LogWarning("Native anti-cheat blocked %s on %s.",
            operation.c_str(), object->GetName().c_str());
        MessageBeep(MB_ICONHAND);
        if (world) {
            TriggerAntiCheatCallback(world, player, operation);
        } else {
            AddViolationRecord(
                player.index >= 0 ? native::PlayerName(player) : object->GetName(),
                player.index >= 0 ? native::SteamId(player) : "unknown_steam_id",
                operation);
        }
    };

    if (hookAntiCheat && isDemo && functionName == "SpawnEquipItem_SERVER") {
        SDK::UClass* itemClass = nullptr;
        if (params) {
            auto* call = static_cast<SDK::Params::BPCharacter_Demo_C_SpawnEquipItem_SERVER*>(params);
            itemClass = call->ItemClass;
        }
        const std::string className = itemClass ? itemClass->GetName() : std::string("NULL");
        const bool validItem = IsValidEquippableItemClass(itemClass);
        if (!validItem) {
            rejectPlayerEvent("手持 " + className + " SEMOD已自动飞踢。");
            return true;
        }
    }

    // Exact SEMOD_EX branches below `if (!EnabledAntiCheat) return;`.
    if (hookAntiCheat && isDemo && functionName == "StartClimbingBot_SERVER") {
        rejectPlayerEvent("违规攀爬，SEMOD已自动飞踢。");
        return true;
    }
    if (hookAntiCheat && isDemo && functionName == "StartPushingActor_SERVER") {
        if (!params) return true;
        auto* call = static_cast<SDK::Params::BPCharacter_Demo_C_StartPushingActor_SERVER*>(params);
        if (!call->PushableActor) {
            rejectPlayerEvent("飞行(违规推电视)，SEMOD已自动飞踢。");
            return true;
        }
    }

    if (hookAntiCheat && functionName == "ReceiveBeginPlay") {
        if (IsObjectClassNamed(object, "BP_Dismembered_C")) {
            auto* dismembered = static_cast<SDK::ABP_Dismembered_C*>(object);
            if (!dismembered->Costume) {
                AddViolationMessage("已拦截无Costume的BP_Dismembered_C崩溃对象 | " + object->GetName());
            }
            // SEMOD_EX cancels and destroys both null and non-null Costume
            // instances; the object is never allowed to run ReceiveBeginPlay.
            dismembered->K2_DestroyActor();
            return true;
        }
        if (IsObjectClassNamed(object, "BP_Ragdoll_C")) {
            auto* ragdoll = static_cast<SDK::ABP_Ragdoll_C*>(object);
            if (!ragdoll->Costume) {
                AddViolationMessage("已拦截无Costume的BP_Ragdoll_C崩溃对象 | " + object->GetName());
            }
            ragdoll->K2_DestroyActor();
            return true;
        }
    }

    if (hookAntiCheat && functionName == "ReceiveUnpossessed" &&
        IsObjectClassNamed(object, "BP_RowBoat_C")) {
        // The original SEMOD_EX branch only cancelled when Context was null;
        // ProcessEvent cannot reach here with a null Context, so preserve it as
        // an explicit no-op rather than inventing different boat behavior.
        return false;
    }

    return false;
}

void RefreshOneReadCacheSnapshot(NativeRuntime& runtime) {
    std::uint32_t pending =
        gReadCacheDemandMask.load(std::memory_order_acquire);
    if (pending == 0) return;

    // Keep one game-thread snapshot per maintenance slice.  V5 previously
    // ran three heavyweight UObject queries back-to-back every 100 ms; that
    // created visible frame cliffs after any setter (especially spawn/object
    // actions) while the UI was already requesting the same channels.  The
    // rotating phase still services every demanded channel without a burst.
    constexpr std::uint32_t kSnapshotsPerSlice = 1;
    std::uint32_t refreshed = 0;
    for (std::uint32_t attempt = 0; attempt < 14 &&
         refreshed < kSnapshotsPerSlice; ++attempt) {
        const std::uint32_t phase = gState.readCacheRefreshPhase++ % 7u;
        const std::uint32_t bit = 1u << phase;
        if ((pending & bit) == 0) continue;
        gReadCacheDemandMask.fetch_and(~bit, std::memory_order_acq_rel);
        pending &= ~bit;
        ++refreshed;
        switch (phase) {
        case 0:
            PublishReadCache("system.get_status", runtime.QueryStatus());
            break;
        case 1:
            PublishReadCache("system.get_player_list", runtime.QueryPlayerList());
            break;
        case 2:
            PublishReadCache("native.get_runtime_state", runtime.QueryRuntimeState());
            break;
        case 3: {
            const int index =
                gRequestedSelectedPlayerIndex.load(std::memory_order_acquire);
            const std::string request =
                std::string("{\"player_index\":") + std::to_string(index) + "}";
            PublishReadCache(
                SelectedPlayerCacheKey(index),
                runtime.QuerySelectedPlayerState(request));
            break;
        }
        case 4:
            PublishReadCache("map.get_runtime_state", runtime.QueryMapRuntimeState());
            break;
        case 5: {
            const int index =
                gRequestedActorEntityIndex.load(std::memory_order_acquire);
            const std::string request =
                std::string("{\"entity_index\":") + std::to_string(index) + "}";
            PublishReadCache(
                ActorRuntimeCacheKey(index),
                runtime.QueryActorRuntimeState(request));
            break;
        }
        case 6:
            PublishReadCache(
                "system.get_runtime_options", runtime.QueryRuntimeOptions());
            break;
        default:
            break;
        }
    }
}

std::uint32_t NativeRuntime::RecommendedPumpIntervalMs() const noexcept {
    // The dispatcher asks this only after a game-thread pump, never from the
    // global ProcessEvent hot path. Keep idle maintenance at 10 Hz and raise
    // the pump to the authored 0.01-second cadence only while a feature needs
    // it. Third person is included here because some game builds do not expose
    // PlayerController/Pawn ReceiveTick through ProcessEvent.
    const bool thirdPerson =
        gState.toggles["legacy.WBP_PlayerPlay.Button_30"];
    if (thirdPerson || NeedsHighFrequencyRuntimeTick()) return 10u;
    // World-space player labels use a transform-only lane. 16 ms keeps their
    // position/rotation visually smooth without pulling player enumeration,
    // widget data binding, or any full-world scan onto the fast path.
    if (HasActiveDisplayShellFollowers()) return 16u;
    if (gState.entityCleanupPending || gState.entityIndexScanning || !gState.entityIndexReady ||
        gState.espScanActive || gState.espReconcilePending ||
        (gState.antiVoidAutoDetectPending &&
         MonotonicSeconds() >= gState.antiVoidAutoDetectAfter)) return 16u;
    return 100u;
}

void NativeRuntime::Tick(SDK::UWorld* world, double nowSeconds) noexcept {
    if (!world) return;
    struct TickTiming final {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ~TickTiming() {
            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            if (elapsedMs >= 16.0) LogWarning(
                "[Performance] NativeRuntime::Tick took %.3f ms.", elapsedMs);
        }
    } timing;
    EnsureNativePersistentSettingsLoaded();

    // Steam discovery/join callbacks belong to the game thread because this
    // service reuses the Steam API already initialized by ETB. Auxiliary EOS
    // discovery ticks on EosLobbyService's owner thread; EOS gameplay Join is
    // resolved asynchronously through ETB's own BP_FindSessionFlow below.
    auto& steamBrowser = gState.steamServerBrowser;
    if (steamBrowser.searching || steamBrowser.joining ||
        !steamBrowser.servers.empty()) {
        steam_lobby::Tick();
    }
    if (steamBrowser.searching && steamBrowser.searchStartedAt > 0.0 &&
        nowSeconds - steamBrowser.searchStartedAt >= 15.0) {
        steamBrowser.searching = false;
        steamBrowser.searchStartedAt = 0.0;
        steamBrowser.error = "server_search_timeout";
        ++steamBrowser.revision;
    }
    if (steamBrowser.joining && steamBrowser.joinStartedAt > 0.0 &&
        nowSeconds - steamBrowser.joinStartedAt >= 20.0) {
        steamBrowser.joining = false;
        steamBrowser.joinStartedAt = 0.0;
        steamBrowser.error = "server_join_timeout";
        ++steamBrowser.revision;
    }

    // Persisted features are intentionally inert until the one-time UI/DLL
    // authorization has completed. This prevents a saved protected toggle from
    // executing during the injection-to-connection window.
    InitializeRuntime();

    // The EOS browser uses the auxiliary SDK only for discovery/managed alias
    // lobbies. Its Join button executes the game-native
    // `open EOS:{PUID}:GameNetDriver:26` immediately; no auxiliary lobby Join
    // or loopback client bridge participates in browser gameplay travel.
    ProcessEosGameJoinMaintenance(world, nowSeconds);

    // Keep every SEMOD-created auxiliary lobby mapped to the CURRENT host
    // GameSession, not merely the session that happened to exist when the
    // create button was clicked. This is game-thread only because
    // CaptureCurrentGameLobbyMapping touches AdvancedSessions/UObjects. The
    // EOS worker receives only plain strings and fans a changed mapping out to
    // all managed aliases.
    if (gState.lastEosAliasMappingSyncAt <= 0.0 ||
        nowSeconds < gState.lastEosAliasMappingSyncAt ||
        nowSeconds - gState.lastEosAliasMappingSyncAt >= 1.0) {
        gState.lastEosAliasMappingSyncAt = nowSeconds;
        const eos_lobby::Snapshot eosState =
            eos_lobby::Service::Instance().GetSnapshot();
        if (!eosState.managedLobbies.empty()) {
            eos_lobby::GameLobbyMapping mapping;
            if (CaptureCurrentGameLobbyMapping(world, &mapping) &&
                !mapping.ownerProductUserId.empty()) {
                eos_lobby::Service::Instance().SetGameLobbyMapping(mapping);
            }
        }
    }

    // Only Steam currently produces a deferred direct-transport travel.
    ProcessServerBrowserPendingTravel(world);

    DriveVehicleSystem::Instance().Tick(world, nowSeconds);
    VoiceMusicService::Instance().Tick(world, nowSeconds);

    // The dispatcher already validates the viewport world at the bounded pump
    // boundary. Use the pointer comparison as the normal fast path, and only
    // resolve the level-name identity twice per second for seamless travel that
    // reuses a UWorld. The previous build created strings and called
    // GetCurrentLevelName at up to 100 Hz.
    const bool worldPointerChanged = gState.lastWorld != world;
    const bool persistentLevelChanged = !worldPointerChanged &&
        gState.lastPersistentLevel != world->PersistentLevel;
    bool worldChanged = worldPointerChanged || persistentLevelChanged;
    if (worldChanged) {
        // UWorld/PersistentLevel pointers are the travel identity. The previous
        // two-second GetCurrentLevelName + UTF string construction produced a
        // visible periodic hitch even when every feature was disabled.
        const std::string worldIdentity = RuntimeWorldIdentity(world);
        ResetWorldBoundRuntimeState(world, worldIdentity);
        LoadAMSEAutoEntriesForWorld(world);
    }

    vest_light_guard::Pump(world);

    // MapResizer-compatible map transform maintenance. The anchor transform is
    // cheap; newly streamed top-level actors are captured every ten seconds and
    // attachment replication is settled after the same one-second delay used by
    // the supplied module.
    TickMapResizerTransform(world, nowSeconds);

    // ResetLevel and respawn can replace the local Controller/Pawn while
    // retaining the same UWorld/PersistentLevel. Detect that lifecycle edge and
    // re-arm only pointer-owned state; never flip the user's enabled switches.
    const bool lifecycleBindingCheckDue = worldChanged ||
        gState.lastPersistentLifecycleBindingCheckAt <= 0.0 ||
        nowSeconds < gState.lastPersistentLifecycleBindingCheckAt ||
        nowSeconds - gState.lastPersistentLifecycleBindingCheckAt >= 0.10;
    if (lifecycleBindingCheckDue) {
        gState.lastPersistentLifecycleBindingCheckAt = nowSeconds;
        SDK::APlayerController* lifecycleController =
            SDK::UGameplayStatics::GetPlayerController(world, 0);
        SDK::APawn* lifecyclePawn =
            SDK::UGameplayStatics::GetPlayerPawn(world, 0);
        const bool controllerChanged =
            lifecycleController != gState.persistentLifecycleController;
        const bool pawnChanged = lifecyclePawn != gState.persistentLifecyclePawn;
        if (controllerChanged || pawnChanged) {
            const bool hadPreviousBinding =
                gState.persistentLifecycleController ||
                gState.persistentLifecyclePawn;
            gState.persistentLifecycleController = lifecycleController;
            gState.persistentLifecyclePawn = lifecyclePawn;
            if (hadPreviousBinding || worldChanged) {
                if (!worldChanged && hadPreviousBinding) {
                    // ResetLevel can rebuild the local Controller/Pawn while the
                    // UWorld/PersistentLevel stays alive. Publish one lifecycle
                    // revision so SEPLUG OnMapChanged can observe reset/rebind.
                    ++gState.worldLifecycleRevision;
                }
                gState.flightEnabled = false;
                gState.flightPawn = nullptr;
                gState.flightController = nullptr;
                ResetLongJumpRuntime();
                gState.thirdPersonCamera = nullptr;
                gState.thirdPersonBackViewTarget = nullptr;
                gState.thirdPersonWorld = nullptr;
                gState.thirdPersonPawn = nullptr;
                gState.thirdPersonAttachedPawn = nullptr;
                gState.thirdPersonController = nullptr;
                ResetPersistentFeatureTimersForLifecycle();
                ArmPersistentWorldReapply(0.05);
            }
        }
    }

    // Keep a 0.01-second fallback for builds that expose neither the camera
    // callback nor local controller/pawn ReceiveTick through ProcessEvent. The
    // normal path is the transform-only frame callback in GameThreadDispatcher;
    // heavy maintenance remains on its independent throttled lane.
    if (gState.toggles["legacy.WBP_PlayerPlay.Button_30"] &&
        (gState.lastCameraTick <= 0.0 ||
         nowSeconds < gState.lastCameraTick ||
         nowSeconds - gState.lastCameraTick >= 0.008)) {
        MaintainThirdPersonCamera(world);
    }

    // Only cached actor transforms run at display cadence. Creation,
    // player-list discovery, widget text/object assignment, and redraw remain
    // in the slow maintenance groups below, so this path is O(visible labels)
    // and never performs GetAllActorsOfClass.
    if (HasActiveDisplayShellFollowers() &&
        (gState.lastDisplayTransformAt <= 0.0 ||
         nowSeconds < gState.lastDisplayTransformAt ||
         nowSeconds - gState.lastDisplayTransformAt >= 0.014)) {
        UpdateDisplayShellTransforms(world);
        gState.lastDisplayTransformAt = nowSeconds;
    }

    // Scan progress is independent of the 100 ms heavy maintenance interval.
    // Each scanner runs at most one bounded slice per dispatcher pump.
    PumpAntiVoidAutoDetection(world, nowSeconds);
    PumpEntityActorIndex(world);
    PumpEntityCleanup(world);
    if (gState.espScanActive || gState.espReconcilePending) PumpEspReconcile(world);

    const double runtimeInterval = NeedsHighFrequencyRuntimeTick()
        ? kPersistentTickInterval
        : kIdleMaintenanceTickInterval;
    const double previousTick = gState.lastTick;
    if (previousTick > 0.0 &&
        nowSeconds >= previousTick &&
        nowSeconds - previousTick < runtimeInterval) {
        return;
    }
    const double deltaSeconds = previousTick > 0.0
        ? std::clamp(nowSeconds - previousTick, 0.0, 0.25)
        : runtimeInterval;
    gState.lastTick = nowSeconds;

    // Spread slow UObject maintenance over four pump slices. Fast movement,
    // camera and trajectory work above/below remains on its authored cadence;
    // unrelated scans can no longer bunch into one render frame.
    const std::uint32_t slowPhase = gState.slowMaintenancePhase++ % 4u;
    const bool runSlowGroup0 = slowPhase == 0u;
    const bool runSlowGroup1 = slowPhase == 1u;
    const bool runSlowGroup2 = slowPhase == 2u;
    const bool runSlowGroup3 = slowPhase == 3u;

    EnsureNativeBlacklistLoaded();
    // Admission itself never performs disk I/O. A newly auto-banned identity
    // is effective immediately in the hook, even if persistence must retry.
    if (nowSeconds >= gState.nextAdmissionAutoBanSaveAt ||
        nowSeconds + 1.0 < gState.nextAdmissionAutoBanSaveAt) {
        gState.nextAdmissionAutoBanSaveAt = nowSeconds + 1.0;
        for (const auto& id : admission::PendingAutoBans()) {
            if (AddSteamIdToBlacklist(id)) admission::AcknowledgeAutoBan(id);
        }
    }
    EnforceChineseRoomNameVersionGate();
    ReapplyPersistentWorldFeatures(world);
    // Persistent map transforms no longer use per-Actor RootComponent network
    // replication. The new path re-instances the Map through MapChange and
    // injects Location/Rotation at the UWorld::AddToWorld boundary.
    // Third-person tracking already ran in the dedicated 0.01-second fast
    // lane above. The remaining code is the throttled maintenance lane.
    if (gState.toggles["legacy.WBP_ModOPTSettings.CheckBox"]) {
        ExecuteMultiplayerRoomCreateHelper(world);
    }
    // The authored BP_AddPlayerW_C owns both lobby and VOIP list behavior.
    // Native code only ensures one actor per world and never edits either UI.
    if (runSlowGroup1) {
        EnsureAddPlayerWActor(world);
        ProcessDeathSlideTransition(world);
    }
    const bool selectedPersistentMaintenance =
        !gState.persistentToggleTargets.empty() ||
        gState.toggles["legacy.WBP_PlayerOPT.Button_118"] ||
        gState.toggles["legacy.WBP_PlayerPlay.Button_5"];
    if (runSlowGroup1 && selectedPersistentMaintenance) {
        ApplyPersistentSelectedPlayerFeatures(world, nowSeconds);
    }

    // Exact ModActor.跳过启动动画 helper: when the current level is
    // SplashScreenMap, execute "Servertravel MainMenuMap" on player 0.
    //
    // This is intentionally a process/session state machine.  The dispatcher
    // can lose and reacquire its anchor several times while a travel is being
    // constructed; using world-bound state here re-issued the command after
    // every rebind and caused the observed SplashScreenMap/MainMenuMap loop.
    // A session is completed as soon as MainMenuMap (or any non-startup map)
    // is observed, and the command itself is consumed before issuing travel.
    const std::string startupLevel =
        SDK::UGameplayStatics::GetCurrentLevelName(world, true).ToString();
    if (!startupLevel.empty()) {
        if (!gState.startupTravelSessionInitialized) {
            gState.startupTravelSessionInitialized = true;
            gState.startupTravelWorld = world;
            gState.startupTravelLevel = startupLevel;
            LogInfo(
                "Startup travel session initialized: world=%p level=%s skip_enabled=%s.",
                static_cast<void*>(world), startupLevel.c_str(),
                gState.toggles["legacy.WBP_ModOPTSettings.CheckBox_4"]
                    ? "true" : "false");
        }

        if (startupLevel == "MainMenuMap") {
            if (!gState.startupTravelMainMenuObserved) {
                LogInfo(
                    "Startup travel session completed on MainMenuMap: world=%p issued=%s.",
                    static_cast<void*>(world),
                    gState.startupTravelIssued ? "true" : "false");
            }
            gState.startupTravelMainMenuObserved = true;
            gState.startupTravelSessionCompleted = true;
        } else if (startupLevel != "SplashScreenMap" &&
                   !gState.startupTravelIssued) {
            // If the game was injected after startup, never treat a later
            // unrelated SplashScreenMap as a new startup sequence.
            gState.startupTravelSessionCompleted = true;
        }

        const bool skipStartupAnimation =
            gState.toggles["legacy.WBP_ModOPTSettings.CheckBox_4"];
        if (runSlowGroup1 && skipStartupAnimation &&
            startupLevel == "SplashScreenMap" &&
            !gState.startupTravelSessionCompleted &&
            !gState.startupTravelIssued &&
            nowSeconds >= gState.startupTravelNextAllowedAt &&
            gState.startupTravelWorld == world) {
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            if (controller) {
                // Consume before dispatching the console command.  A travel
                // boundary can synchronously invalidate the world/anchor, so
                // setting this afterwards is not safe.
                gState.startupTravelIssued = true;
                gState.startupTravelLevel = startupLevel;
                gState.startupTravelNextAllowedAt = nowSeconds + 10.0;
                LogInfo(
                    "Startup travel issued once: world=%p level=%s command=Servertravel MainMenuMap.",
                    static_cast<void*>(world), startupLevel.c_str());
                SDK::UKismetSystemLibrary::ExecuteConsoleCommand(
                    world, SDK::FString(L"Servertravel MainMenuMap"),
                    controller);
            }
        }

        if (startupLevel == "SplashScreenMap" &&
            (skipStartupAnimation || gState.startupTravelIssued) &&
            nowSeconds - gState.lastStartupTravelDiagnosticAt >= 2.0) {
            gState.lastStartupTravelDiagnosticAt = nowSeconds;
            LogInfo(
                "Startup travel state: world=%p level=%s skip_enabled=%s issued=%s completed=%s main_menu_observed=%s.",
                static_cast<void*>(world), startupLevel.c_str(),
                skipStartupAnimation ? "true" : "false",
                gState.startupTravelIssued ? "true" : "false",
                gState.startupTravelSessionCompleted ? "true" : "false",
                gState.startupTravelMainMenuObserved ? "true" : "false");
        }
    }

    // Root ModActor KeyPresses fly key is independent from BP_SE_FLY_C.
    // Python only forwards held/released state; this DLL Tick performs the
    // exact gameplay movement and expires the lease if IPC disappears.
    ProcessModSettingsHotkeyFlight(world, nowSeconds);

    // Native equivalents of BP_SE_FLY_C and BP_SE_LONGJUMP_C Tick. Both
    // operate only on local player 0, exactly like the source Blueprints.
    ProcessNativeFlight(world, static_cast<float>(deltaSeconds));
    ProcessFreeOcmMovement(world, static_cast<float>(deltaSeconds));
    ProcessNativeLongJump(world);

    // Resolve the full player table only for the slow player-maintenance lane.
    // The old unconditional 20/100 Hz call walked PlayerState/Pawn data even
    // when every player feature was disabled, producing periodic frame cliffs.
    const bool playerSnapshotNeeded =
        gState.autoRespawn ||
        gState.toggles["legacy.WBP_PlayerPlay.Button_2"];
    bool playerMaintenanceDue = runSlowGroup1 && playerSnapshotNeeded && (
        worldChanged || gState.lastPlayerMaintenanceAt <= 0.0 ||
        nowSeconds < gState.lastPlayerMaintenanceAt ||
        nowSeconds - gState.lastPlayerMaintenanceAt >= 0.25);
    std::vector<native::PlayerHandle> players;
    if (playerMaintenanceDue) {
        players = native::Players(world);
    } else if (!playerSnapshotNeeded && !gState.lastKnownPawns.empty()) {
        gState.lastKnownPawns.clear();
    }

    if (gState.autoRespawn) {
        // WBP_PlayerOPT automatic respawn timer (0.01 s) executes a fresh
        // GetAllActorsOfClass(PlayerController). It compares each controller's
        // Pawn class exactly to BP_Spectator_C, then destroys/restarts/enables
        // input, calls MP_GameMode.OnPlayerSpawn, and appends 12 empty FNames
        // to that same controller's MP_PS.Items_Rep.
        SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
        auto* mpGameMode = gameMode && gameMode->IsA(SDK::AMP_GameMode_C::StaticClass())
            ? static_cast<SDK::AMP_GameMode_C*>(gameMode)
            : nullptr;
        if (gameMode) {
            for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
                SDK::APawn* spectatorPawn = controller ? controller->K2_GetPawn() : nullptr;
                if (!spectatorPawn ||
                    spectatorPawn->Class != SDK::ABP_Spectator_C::StaticClass()) {
                    continue;
                }
                spectatorPawn->K2_DestroyActor();
                gameMode->RestartPlayer(controller);
                SDK::APawn* restartedPawn = controller->K2_GetPawn();
                if (restartedPawn) restartedPawn->EnableInput(controller);
                if (mpGameMode && restartedPawn &&
                    restartedPawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
                    mpGameMode->OnPlayerSpawn(
                        static_cast<SDK::ABPCharacter_Demo_C*>(restartedPawn));
                }
                SDK::APlayerState* playerState = controller->PlayerState;
                if (playerState && playerState->IsA(SDK::AMP_PS_C::StaticClass())) {
                    auto* mpState = static_cast<SDK::AMP_PS_C*>(playerState);
                    for (int itemIndex = 0; itemIndex <= 11; ++itemIndex) {
                        mpState->Items_Rep.Add(SDK::FName{});
                    }
                }
            }
        }
        // Rebuild on the next group-1 slice instead of adding a second full
        // player scan to the current frame.
        gState.lastPlayerMaintenanceAt = 0.0;
    }

    if (gState.recordingTrack && gState.recordingPawn &&
        nowSeconds - gState.lastTrackSample >= 0.01) {
        if (native::IsLiveActor(gState.recordingPawn, world)) {
            // Blueprint TArray_Add has no artificial point cap and reads the
            // cached `pawn` variable, not a freshly reordered player index.
            gState.moveHistory.push_back({
                gState.recordingPawn->K2_GetActorLocation(),
                gState.recordingPawn->K2_GetActorRotation(),
                gState.recordingPawn->GetActorScale3D()});
        }
        gState.lastTrackSample = nowSeconds;
    }

    // Native equivalents of the two 0.01 s replay timers in WBP_PlayerTracks.
    if (gState.trackPreviewActive) {
        if (!native::IsLiveActor(gState.trackPreviewActor, world) &&
            gState.trackPreviewIndex < gState.moveHistory.size() &&
            gState.trackPreviewSpawnRetries < 3 &&
            nowSeconds >= gState.trackPreviewNextSpawnRetryAt) {
            gState.trackPreviewActor = SpawnTrackPreviewActor(world);
            ++gState.trackPreviewSpawnRetries;
            gState.trackPreviewNextSpawnRetryAt = nowSeconds + 0.05;
            if (native::IsLiveActor(gState.trackPreviewActor, world)) {
                LogInfo("Recovered exact BP_BackCAM_C during track execution (attempt %d).",
                    gState.trackPreviewSpawnRetries);
            }
        }
        if (gState.trackPreviewIndex >= gState.moveHistory.size()) {
            // Execution owns BP_BackCAM_C only for the lifetime of the replay.
            // Destroy it immediately after the final point, matching the user's
            // explicit cleanup contract and preventing stale camera actors.
            StopTrackPreview(world);
        } else {
            const TrackPoint& point = gState.moveHistory[gState.trackPreviewIndex++];
            if (native::IsLiveActor(gState.trackPreviewActor, world)) {
                if (!ApplyTrackPreviewTransform(
                        gState.trackPreviewActor, point.ToTransform())) {
                    LogWarning(
                        "BP_BackCAM_C track execution transform failed at point %zu.",
                        gState.trackPreviewIndex - 1);
                }
                if (gState.trackPreviewIndex >= gState.moveHistory.size()) {
                    StopTrackPreview(world);
                }
            } else {
                gState.trackPreviewActor = nullptr;
                if (gState.trackPreviewSpawnRetries < 3) {
                    // Re-run this same point after the exact authored actor is
                    // recovered; do not silently consume the trajectory.
                    --gState.trackPreviewIndex;
                } else {
                    StopTrackPreview(world);
                    LogError("Exact BP_BackCAM_C disappeared and could not be recovered during track execution.");
                }
            }
        }
    }
    if (gState.trackViewActive) {
        if (!native::IsLiveActor(gState.trackSpectator, world) ||
            gState.trackViewIndex >= gState.moveHistory.size()) {
            StopTrackView(world);
        } else {
            const TrackPoint& point = gState.moveHistory[gState.trackViewIndex++];
            SDK::FHitResult hit{};
            gState.trackSpectator->K2_SetActorTransform(
                point.ToTransform(), false, &hit, false);
        }
    }

    if (gState.loopHint && nowSeconds - gState.lastHintAt >= gState.loopHintInterval) {
        BroadcastSubtitle(world, gState.loopHintText, gState.loopHintDuration);
        gState.lastHintAt = nowSeconds;
    }
    if (gState.timedMessage &&
        nowSeconds - gState.lastTimedMessageAt >= gState.timedMessageInterval) {
        BroadcastSubtitle(
            world, gState.timedMessageText, gState.timedMessageDuration);
        gState.lastTimedMessageAt = nowSeconds;
    }

    if (runSlowGroup0 &&
        gState.toggles["legacy.WBP_PlayerModels.Button_119"] &&
        nowSeconds - gState.lastAllStaminaAt >= 1.0) {
        constexpr float kBlueprintInfiniteStamina = 9.999999843067494e17f;
        for (SDK::AActor* actor : WorldActors(world)) {
            if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
            auto* demo = static_cast<SDK::ABPCharacter_Demo_C*>(actor);
            demo->MaxStamina = kBlueprintInfiniteStamina;
            demo->Stamina = kBlueprintInfiniteStamina;
        }
        gState.lastAllStaminaAt = nowSeconds;
    }

    if (runSlowGroup0 &&
        gState.toggles["legacy.WBP_PlayerModels.Button_9"] &&
        nowSeconds - gState.lastNoCollisionAt >= 1.0) {
        for (SDK::AActor* actor : WorldActors(world)) {
            if (!actor || !actor->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) continue;
            static_cast<SDK::ABPCharacter_Demo_C*>(actor)->SetCanCollide(false);
        }
        gState.lastNoCollisionAt = nowSeconds;
    }

    if (runSlowGroup0 && gState.automaticScaleEnabled &&
        nowSeconds - gState.lastAutomaticScaleAt >= 1.0) {
        const SDK::FVector scale{
            gState.automaticScale, gState.automaticScale, gState.automaticScale};
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            (void)SetActorScaleViaV3Transform(demo, scale);
        }
        gState.lastAutomaticScaleAt = nowSeconds;
    }

    // ModActor.解除卡加载 exact 3-second delegate. It obtains a fresh
    // GetAllActorsOfClass(PlayerController) array, casts each PlayerState to
    // MP_PS, then restarts only controllers with no controlled Pawn and
    // Items_Rep.Length >= 12. Anything below 12 is still loading and must not
    // be operated on. Do not use the reordered GameState player API here.
    if (runSlowGroup0 && gState.autoUnstick &&
        nowSeconds - gState.lastAutoUnstickAt >= 3.0) {
        for (SDK::APlayerController* controller : V3PlayerControllers(world)) {
            if (!controller) continue;
            SDK::APlayerState* playerState = controller->PlayerState;
            if (!playerState || !playerState->IsA(SDK::AMP_PS_C::StaticClass())) continue;
            auto* mpState = static_cast<SDK::AMP_PS_C*>(playerState);
            if (mpState->Items_Rep.Num() < 12 || controller->K2_GetPawn()) continue;

            SDK::AGameModeBase* gameMode = SDK::UGameplayStatics::GetGameMode(world);
            if (!gameMode) continue;
            gameMode->RestartPlayer(controller);
            SDK::APawn* restarted = controller->K2_GetPawn();
            if (restarted) restarted->EnableInput(controller);
        }
        gState.lastAutoUnstickAt = nowSeconds;
        // Do not trigger a second full player-table walk in the same frame.
        // Any enabled player maintenance lane refreshes on its next slice.
        if (playerSnapshotNeeded) gState.lastPlayerMaintenanceAt = 0.0;
    }

    if (runSlowGroup0 && nowSeconds - gState.lastAntiVoidAt >= 1.0) {
        ProcessAntiVoidExact(world);
        gState.lastAntiVoidAt = nowSeconds;
    }
    if (runSlowGroup0) ProcessGodModeTimers(world, nowSeconds);

    if (playerMaintenanceDue) {
        std::unordered_set<int> livePlayerIds;
        for (auto& player : players) {
            const int id = player.state ? player.state->PlayerId : player.index;
            livePlayerIds.insert(id);
            const bool newPawn =
                player.pawn && gState.lastKnownPawns[id] != player.pawn;
            if (player.pawn) gState.lastKnownPawns[id] = player.pawn;
            ApplyPersistentPlayerState(world, player, newPawn);
        }
        for (auto it = gState.lastKnownPawns.begin();
             it != gState.lastKnownPawns.end();) {
            if (!livePlayerIds.contains(it->first)) {
                it = gState.lastKnownPawns.erase(it);
            } else {
                ++it;
            }
        }
        ProcessWelcomeMessages(world, players, nowSeconds);
        gState.lastPlayerMaintenanceAt = nowSeconds;
    }

    if (runSlowGroup1) ProcessSkinStealerDoors(world, nowSeconds);
    // The source timers run at 0.001 s. NativeRuntime itself is intentionally
    // capped at a 0.01 s game-thread cadence, so execute the anti-cheat on every
    // native Tick rather than adding the previous extra 0.1 s delay.
    if (runSlowGroup1 &&
        (gState.toggles["legacy.WBP_PlayerAntiCheat.Button_144"] ||
         gState.toggles["legacy.WBP_PlayerAntiCheat.Button_45"] ||
         gState.toggles["legacy.WBP_PlayerAntiCheat.Button_33"]) &&
        nowSeconds - gState.lastAntiCheatAt >= 0.05) {
        ProcessAntiCheat(world);
        gState.lastAntiCheatAt = nowSeconds;
    }
    if (runSlowGroup1 &&
        gState.toggles["legacy.WBP_PlayerAtt.Button_46"] &&
        nowSeconds - gState.lastAuthoritativeMovementAt >= 1.0) {
        ApplyClientAuthoritativeMovement(world, true);
        gState.lastAuthoritativeMovementAt = nowSeconds;
    }
    ProcessFreeOcmInteraction(world);
    ProcessInfiniteInteraction(world);
    ProcessWorldEffects(world, deltaSeconds, nowSeconds);
    if (runSlowGroup1) ProcessChineseRoomNameFix(world, nowSeconds);

    if (runSlowGroup1 && gState.noFallDamage &&
        nowSeconds - gState.lastNoFallDamageAt >= 1.0) {
        for (SDK::ABPCharacter_Demo_C* demo : V3DemoCharacters(world)) {
            if (demo) demo->HasFallDamage = false;
        }
        gState.lastNoFallDamageAt = nowSeconds;
    }

    // ModActor's Bunker branch runs a looping one-second timer. Every callback
    // executes GetAllActorsOfClass(BP_BasePlayerController_C), then calls
    // VoteToSkipVideo on every result. A single BeginPlay call is too early
    // for late-created controllers and does not match the source graph.
    if (runSlowGroup1 && gState.skipBunkerAnimation &&
        nowSeconds - gState.lastBunkerVoteAt >= 1.0) {
        (void)ApplySkipBunkerVote(world);
        gState.lastBunkerVoteAt = nowSeconds;
    }

    if (runSlowGroup2) UpdateEspPostProcess(world);
    if (runSlowGroup2 && !gState.espScanActive && (gState.espReconcilePending ||
        ((gState.toggles["legacy.WBP_PlayerModels.Button_26"] || gState.entityEsp) &&
         nowSeconds - gState.lastEspReconcileAt >= 0.25))) {
        ReconcileSeparatedEspDepth(world);
    }

    // Slow lane: reconcile player/start counts, create/destroy shells, and
    // refresh widget data. Position/rotation is intentionally NOT tied to this
    // lane; UpdateDisplayShellTransforms follows cached targets at ~60 Hz above.
    const bool nameLabelsEnabled =
        gState.toggles["legacy.WBP_PlayerModels.Button_37"];
    if (runSlowGroup2 &&
        (nameLabelsEnabled || !gState.playerNameLabels.empty()) &&
        (gState.lastPlayerNameLabelAt <= 0.0 ||
         nowSeconds - gState.lastPlayerNameLabelAt >= 0.05)) {
        MaintainPlayerNameLabels(world);
        gState.lastPlayerNameLabelAt = nowSeconds;
    }
    const bool inventoryLabelsEnabled =
        gState.toggles["legacy.WBP_PlayerModels.Button_111"];
    if (runSlowGroup2 &&
        (inventoryLabelsEnabled || !gState.playerInventoryLabels.empty()) &&
        (gState.lastInventoryLabelAt <= 0.0 ||
         nowSeconds - gState.lastInventoryLabelAt >= 0.10)) {
        MaintainPlayerInventoryLabels(world);
        gState.lastInventoryLabelAt = nowSeconds;
    }
    const bool startLabelsEnabled =
        gState.toggles["legacy.WBP_PlayerStart.Button_63"];
    if (runSlowGroup2 &&
        (startLabelsEnabled || !gState.playerStartLabels.empty()) &&
        (gState.lastPlayerStartLabelAt <= 0.0 ||
         nowSeconds - gState.lastPlayerStartLabelAt >= 0.50)) {
        MaintainPlayerStartLabels(world);
        gState.lastPlayerStartLabelAt = nowSeconds;
    }

    if (runSlowGroup3 &&
        gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_1"] &&
        nowSeconds - gState.lastTypewriterAt >= 1.0) {
        // Exact `名字打字机` delegate. It shrinks the saved original name from
        // full length down to one character, then grows back to full length.
        native::PlayerHandle local = V3GameplayPlayerHandle(world, 0);
        if (local.state && !gState.typewriterOriginalName.empty()) {
            const std::size_t fullLength = Utf8CharacterCount(gState.typewriterOriginalName);
            if (gState.typewriterCursor == fullLength) gState.typewriterShrinking = true;
            if (gState.typewriterCursor == 1) gState.typewriterShrinking = false;
            if (gState.typewriterShrinking) {
                if (gState.typewriterCursor > 1) --gState.typewriterCursor;
            } else if (gState.typewriterCursor < fullLength) {
                ++gState.typewriterCursor;
            }
            SetPlayerNameNative(
                world, local, Utf8Left(gState.typewriterOriginalName, gState.typewriterCursor));
        }
        gState.lastTypewriterAt = nowSeconds;
    }

    if (runSlowGroup3 &&
        gState.toggles["legacy.WBP_SEMOD_OtherMenu.Button_2"] &&
        nowSeconds - gState.lastRgbAt >= 1.0) {
        // `皮肤RGB-修改皮肤` retains the authored one-second cadence and
        // player-0 target, while the selectable list comes from the same live
        // GetAllInstancesOf<UCostume>() catalog used by the skin ComboBox.
        if (gState.costumeObjects.empty()) {
            (void)RefreshCostumeCatalogProtected();
        }
        const int costumeCount =
            static_cast<int>(gState.costumeObjects.size());
        if (costumeCount > 0) {
            const int currentIndex =
                std::clamp(gState.rgbCostumeIndex, 0, costumeCount - 1);
            native::PlayerHandle local = V3GameplayPlayerHandle(world, 0);
            if (AssignCostumeByIndex(local, currentIndex)) {
                gState.rgbCostumeIndex = (currentIndex + 1) % costumeCount;
            }
        }
        gState.lastRgbAt = nowSeconds;
    }

    ProcessDroppedItemScan(world, nowSeconds);
    constexpr std::size_t kAntiRoomCrashDestroyPerTick = 12;
    for (std::size_t count = 0;
         count < kAntiRoomCrashDestroyPerTick &&
         !gState.pendingAntiRoomCrashDestroy.empty();
         ++count) {
        SDK::AActor* actor = gState.pendingAntiRoomCrashDestroy.back();
        gState.pendingAntiRoomCrashDestroy.pop_back();
        if (native::IsLiveActor(actor, world)) actor->K2_DestroyActor();
    }

    if (nowSeconds - gState.lastWorldSweepAt >= 0.1) {
        gState.lastWorldSweepAt = nowSeconds;
    }

    // Refresh a small bounded batch of immutable snapshots. Python-style
    // high-frequency UI reads stay on the pipe worker, while requested Actor
    // coordinates can become authoritative on the next 100 ms maintenance slice.
    // During travel the controller/pawn can exist before the new level has
    // finished constructing its actor set. Running Actor/runtime-options
    // snapshots in that window performs world scans on the render thread and
    // is visible as a loading hitch even when the UI is closed. Defer the
    // cache lane until the local pawn is available and the short reapply
    // settling window has elapsed.
    bool worldReadReady = true;
    if (gState.persistentWorldReapplyPending) {
        const bool settling = gState.persistentWorldReapplyStartedAt <= 0.0 ||
            nowSeconds < gState.persistentWorldReapplyStartedAt ||
            nowSeconds - gState.persistentWorldReapplyStartedAt < 2.0;
        if (settling) {
            worldReadReady = false;
        } else {
            SDK::APlayerController* controller =
                SDK::UGameplayStatics::GetPlayerController(world, 0);
            worldReadReady = controller && controller->K2_GetPawn();
        }
    }
    if (runSlowGroup3 && worldReadReady &&
        (gState.lastReadCacheRefreshAt <= 0.0 ||
         nowSeconds < gState.lastReadCacheRefreshAt ||
         nowSeconds - gState.lastReadCacheRefreshAt >= 0.10)) {
        RefreshOneReadCacheSnapshot(*this);
        gState.lastReadCacheRefreshAt = nowSeconds;
    }

    if (runSlowGroup3 &&
        (gState.persistentStateDirty ||
         gPersistenceWriteFailed.load(std::memory_order_acquire)) &&
        nowSeconds - gState.lastPersistentSaveAt >= 1.0) {
        PersistNativeSettingsIfChanged(false);
        gState.lastPersistentSaveAt = nowSeconds;
    }
}

bool NativeRuntime::Handles(const std::string& command) const noexcept {
    // NativeBridge asks this *before* Execute() has a chance to normalize the
    // public IPC name.  The old implementation only searched the generated
    // button manifest, so every live control and built-in hotkey was rejected
    // as unsupported even though Execute()/InternalNativeCommand already had
    // the corresponding native implementation.  Keep one public command
    // contract here and let Execute() perform the exact handler validation.
    if (command == "system.get_status" || command == "system.ping" ||
        command == "system.get_player_list" ||
        command == "native.player.get_selected_state" ||
        command == "native.get_runtime_state" ||
        command == "native.anticheat.clear_violation_logs" ||
        command == "system.get_runtime_options" ||
        command == "system.get_resource_catalog" ||
        command == "system.get_costume_catalog" ||
        command == "map.get_runtime_state" || command == "actor.get_runtime_state" ||
        command == "openclaw.get_dynamic_context" ||
        command == "openclaw.get_player_transform" ||
        command == "openclaw.get_crosshair_trace" ||
        command == "actor.get_spawned_entities" ||
        command == "actor.get_spawned_objects" ||
        command == "actor.get_custom_actor_classes" ||
        command == "actor.get_amse_selection_entries" ||
        command == "actor.get_amse_autoload_entries" ||
        command == "actor.spawn_actor.set_state" ||
        command == "actor.spawn_object.set_state" ||
        command == "server.search" ||
        command == "server.get_state" ||
        command == "server.join" ||
        StartsWith(command, "server.eos.") ||
        StartsWith(command, "music.") ||
        command == "native.hotkey.destroy_crosshair_actor" ||
        command == "native.hotkey.destroy_all_entities" ||
        command == "native.hotkey.fly_state" ||
        command == "native.map.set_view_mode" ||
        StartsWith(command, "debug.") ||
        StartsWith(command, "secommand.") ||
        StartsWith(command, "native.control.") ||
        StartsWith(command, "openclaw.engine.") ||
        DriveVehicleSystem::Instance().Handles(command)) {
        return true;
    }
    return std::any_of(native_manifest::kFeatures.begin(), native_manifest::kFeatures.end(),
        [&command](const native_manifest::Feature& feature) { return feature.command == command; });
}

std::size_t NativeRuntime::RegisteredCommandCount() const noexcept {
    return native_manifest::kFeatures.size();
}

void NativeRuntime::FlushPersistentState() noexcept {
    // Stop auxiliary network services before DLL detach. EOS owns a worker
    // thread and transient UDP sockets; letting static destruction race the
    // loader lock is unsafe. Steam reuses the game's API and only needs its
    // callback bookkeeping cleared.
    VoiceMusicService::Instance().Shutdown();
    eos_lobby::Service::Instance().Shutdown();
    steam_lobby::Reset();
    EnsureNativePersistentSettingsLoaded();
    PersistNativeSettingsIfChanged(true, true);
}

} // namespace semod
