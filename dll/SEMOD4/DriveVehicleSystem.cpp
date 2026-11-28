#include "DriveVehicleSystem.h"

#include "Console.h"
#include "NativeInvoker.h"
#include "Protocol.h"

#include "Backrooms_classes.hpp"
#include "BPCharacter_Demo_classes.hpp"
#include "BPCharacter_Demo_parameters.hpp"
#include "CoreUObject_classes.hpp"
#include "CoreUObject_structs.hpp"
#include "Engine_classes.hpp"
#include "Engine_parameters.hpp"
#include "Engine_structs.hpp"
#include "HE_Subtitle_structs.hpp"
#include "HE_SubtitleSeq_structs.hpp"
#include "MP_PlayerController_classes.hpp"
#include "SmoothSyncPlugin_classes.hpp"
#include "SmoothSyncPlugin_parameters.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace semod {
namespace {

constexpr const char* kTruckClassPath =
    "/Game/Level94/BP_AlmondTruck_2.BP_AlmondTruck_2_C";
constexpr const char* kTruckClassName = "BP_AlmondTruck_2_C";
constexpr const char* kButtonClassPath =
    "/Game/Elevator/Blueprints/Elevator1/BP_button.BP_button_C";
constexpr const char* kButtonClassName = "BP_button_C";

// Authoritative calibration supplied from the actual Level94 truck instance.
// IMPORTANT: the reference truck is NOT yaw zero.  The previous implementation
// subtracted world locations as though it were 0/0/0, which made every attached
// button wrong.  We now derive local transforms from this real reference pose
// with UE's own inverse-transform math, then attach those local transforms to
// every spawned truck.
constexpr SDK::FVector kReferenceTruckWorldLocation{-26549.0f, 23221.0f, 250.0f};
constexpr SDK::FRotator kReferenceTruckWorldRotation{0.0f, -130.0f, 0.0f};

constexpr SDK::FVector kReferenceDriveButtonAWorldLocation{-26710.0f, 23200.0f, 410.0f};
constexpr SDK::FRotator kReferenceDriveButtonAWorldRotation{0.0f, 220.0f, 0.0f};
constexpr SDK::FVector kReferenceDriveButtonBWorldLocation{-26540.0f, 23040.0f, 410.0f};
constexpr SDK::FRotator kReferenceDriveButtonBWorldRotation{0.0f, 50.0f, 0.0f};
constexpr SDK::FVector kReferenceDoorButtonWorldLocation{-26695.0f, 23125.0f, 430.0f};
constexpr SDK::FRotator kReferenceDoorButtonWorldRotation{0.0f, 140.0f, 0.0f};
// Gear-button calibration supplied against the SAME reference truck. This WORLD
// transform is calibration data only -- it is never used as a live hard-coded
// placement. Runtime derives the exact truck-local transform with UE's inverse
// transform functions, then attaches BP_button_C at that local transform so the
// shifter follows arbitrary vehicle translation/yaw/pitch/roll. Required round-trip:
//   truck  (-26549, 23221, 250), rot (0, -130, 0)
//   shifter(-26643, 23158, 413), rot (0, 0, 270)
constexpr SDK::FVector kReferenceGearButtonWorldLocation{-26643.0f, 23158.0f, 413.0f};
constexpr SDK::FRotator kReferenceGearButtonWorldRotation{0.0f, 0.0f, 270.0f};

// Seat calibration supplied against the SAME real reference truck pose above.
// These are WORLD points only for calibration. Every live vehicle converts them
// once through the reference truck transform and then uses the resulting LOCAL
// offsets, so arbitrary truck location/yaw/pitch/roll are handled dynamically.
// Required reference contract:
//   truck     (-26549, 23221, 250), rot (0, -130, 0)
//   driver    (-26650, 23220, 433)
//   passenger (-26550, 23120, 433)
constexpr SDK::FVector kReferenceDriverSeatWorldLocation{-26650.0f, 23220.0f, 433.0f};
constexpr SDK::FVector kReferencePassengerSeatWorldLocation{-26550.0f, 23120.0f, 433.0f};
constexpr float kSeatJumpToggleZUe = 111.0f;
constexpr float kReverseSpeedLimitKmh = 12.0f;

// User-defined speed convention: distance in UE units per second / 50 = km/h.
constexpr float kUeUnitsPerSecondPerKmh = 50.0f;
constexpr double kSubtitleInterval = 0.20;      // 5 Hz, duration stays exactly 0.
constexpr float kEmergencyDoubleTapWindow = 0.50f;
constexpr float kEmergencyBrakeSeconds = 1.0f;
constexpr float kStopEpsilonKmh = 0.12f;
constexpr float kWheelBaseUe = 300.0f;
constexpr float kMaxSteeringDegrees = 38.0f;
constexpr float kSteeringRateDegPerSecond = 145.0f;
constexpr float kSteeringReturnDegPerSecond = 115.0f;
constexpr float kDriverSeatLockInterval = 1.0f / 60.0f;
constexpr float kInputDeadZone = 0.10f;
// UE FSavedMove_Character compressed flag for JumpPressed. We read the flag
// from actual ServerMove RPC payloads; keyboard bindings are irrelevant.
constexpr std::uint8_t kCharacterJumpPressedFlag = 0x01u;
// Vehicle motion is owned by UE4's real rigid-body/PhysX scene. There is NO
// terrain probe, no Landscape special case, no authored TracePoint and no
// "find a floor Actor then write Z" path. A hidden server-side UBoxComponent
// is the rigid chassis; gravity/contact resolution therefore works on every
// collision surface that a normal Pawn can stand on, including ramps, streamed
// static meshes, Landscape, BSP and moving actors.
constexpr float kPhysicsLinearDamping = 0.055f;      // inertia is handled physically
constexpr float kPhysicsAngularDamping = 3.15f;
constexpr float kPhysicsMassKg = 2400.0f;
constexpr float kPhysicsFriction = 0.18f;
constexpr float kPhysicsStaticFriction = 0.22f;
constexpr float kLateralGripPerSecond = 8.8f;
constexpr float kPhysicsFrictionMaximum = 5.0f;
constexpr float kPhysicsStaticToDynamicFrictionRatio =
    kPhysicsStaticFriction / kPhysicsFriction;
constexpr float kYawResponsePerSecond = 10.5f;
constexpr float kRollSoftLimitDegrees = 15.0f;
constexpr float kPitchSoftLimitDegrees = 32.0f;      // do not fight ordinary ramps
constexpr float kRollHardLimitDegrees = 48.0f;
constexpr float kPitchHardLimitDegrees = 72.0f;
constexpr float kUprightRollStrength = 22.0f;
constexpr float kUprightPitchStrength = 7.5f;
constexpr float kUprightAngularDamping = 5.5f;
constexpr float kMaximumDepenetrationVelocity = 260.0f; // never rocket upward from overlap
constexpr float kSleepPlanarSpeedUePerSecond = 2.5f;
constexpr float kSleepVerticalSpeedUePerSecond = 3.0f;

// Direct low-obstacle crossing contract. Height is measured from the CURRENT
// physical chassis bottom plane to the highest sampled top surface of the
// obstacle. Anything strictly below 120 uu is crossed without sacrificing
// longitudinal speed. The helper moves only the hidden authoritative PhysX
// chassis upward/just beyond the blocking face; the visible replicated truck is
// still mirrored from that body and never becomes a second physics authority.
constexpr float kDirectStepMaxHeightUe = 120.0f;
constexpr float kDirectStepClearanceUe = 7.0f;
constexpr float kDirectStepProbeRateHz = 60.0f;

thread_local int gInternalVehicleCallDepth = 0;
std::atomic<bool> gDriveHookEnabled{false};

struct ScopedVehicleInternalCall final {
    ScopedVehicleInternalCall() noexcept { ++gInternalVehicleCallDepth; }
    ~ScopedVehicleInternalCall() { --gInternalVehicleCallDepth; }
};

enum class DrivePermission : std::uint8_t {
    Everyone = 0,
    HostOnly = 1,
    SelectedOnly = 2,
};

enum class DriveButtonKind : std::uint8_t {
    Driver,
    Passenger,
    Door,
    Gear,
};

enum class DriveGear : std::uint8_t {
    Neutral = 0,
    Drive = 1,
    Reverse = 2,
};

enum class SeatRole : std::uint8_t {
    Driver,
    Passenger,
};


struct ManagedVehicle final {
    std::uint32_t id = 0;
    SDK::AActor* truck = nullptr;
    SDK::AActor* driverButtonA = nullptr;
    SDK::AActor* driverButtonB = nullptr;
    SDK::AActor* doorButton = nullptr;
    SDK::AActor* gearButton = nullptr;
    SDK::UPrimitiveComponent* interiorBox = nullptr;

    SDK::ABPCharacter_Demo_C* driver = nullptr;
    SDK::APlayerController* driverController = nullptr;
    bool driverCollisionWasEnabled = true;
    std::string driverSteamId;
    std::string driverName;

    SDK::ABPCharacter_Demo_C* passenger = nullptr;
    SDK::APlayerController* passengerController = nullptr;
    bool passengerCollisionWasEnabled = true;
    std::string passengerSteamId;
    std::string passengerName;
    bool passengerCanOperateDoor = true;
    // Every newly placed truck starts in N. Only the current driver may cycle it.
    DriveGear gear = DriveGear::Neutral;

    // Each seat independently toggles between its calibrated base Z and +111 uu
    // whenever that occupant JUMPS. The latch is edge-triggered so holding Jump
    // across multiple ServerMove packets cannot toggle repeatedly.
    bool driverSeatRaised = false;
    bool passengerSeatRaised = false;
    bool driverJumpPressedLatch = false;
    bool passengerJumpPressedLatch = false;

    DrivePermission permission = DrivePermission::Everyone;
    SDK::APlayerState* allowedPlayerState = nullptr;
    std::string allowedSteamId;
    bool limitEnabled = false;
    float speedLimitKmh = 60.0f;
    float accelerationKmhPerSecond = 14.0f;
    float decelerationKmhPerSecond = 20.0f;
    // Per-vehicle traction setting selected at placement time. 0.18 preserves
    // the exact historical default: dynamic friction 0.18, static friction
    // 0.22, and lateral grip 8.8/s. Lower/higher values scale all three
    // together so the UI setting produces an actual drift/grip difference.
    float physicsFriction = kPhysicsFriction;

    float speedKmh = 0.0f;
    float measuredSpeedKmh = 0.0f;
    float steeringDegrees = 0.0f;
    // Runtime rigid chassis. It is intentionally separate from the authored
    // skeletal mesh: the shipped truck was designed for spline motion, so its
    // visual/door components remain query-only while this hidden UBoxComponent
    // alone participates in rigid-body contacts. The proxy is server-only; the
    // solved transform is mirrored to the replicated truck for vanilla clients.
    SDK::USkeletalMeshComponent* visualMesh = nullptr;
    SDK::UBoxComponent* physicsProxy = nullptr;
    SDK::UPrimitiveComponent* physicsBody = nullptr;
    SDK::UPhysicalMaterial* physicsMaterial = nullptr;
    // NETWORK-ONLY addition over the user-confirmed 20260817
    // interaction_propulsion build.  Host physics/input/propulsion remain
    // byte-for-byte based on that known-good implementation; this pointer is
    // used only to publish the visual truck transform to vanilla clients.
    SDK::USmoothSync* clientSmoothSync = nullptr;
    bool clientSmoothSyncActive = false;
    // Authoritative vanilla-client transform publication. Physics stays server-
    // only. Prefer the truck's authored SmoothSync component as the ONE network
    // pose lane so vanilla clients interpolate rotation/position; if unavailable,
    // fall back to ordinary UE ReplicatedMovement. The two are never active at
    // the same time.
    double lastNetworkForceAt = -100.0;
    double lastReplicationInvariantAt = -100.0;
    std::uint64_t replicationInvariantRepairCount = 0;
    SDK::FVector physicsProxyLocalCenter{};
    SDK::FVector physicsProxyExtent{260.0f, 112.0f, 88.0f};
    bool physicsConfigured = false;
    bool rigidBodyActive = false;
    bool rigidBodyUnavailableLogged = false;
    float veryLowStepProbeCooldown = 0.0f;
    // Historical member name retained to avoid unnecessary layout/config churn.
    // It now stores the previous commanded PLANAR ground-speed magnitude so the
    // <120 uu direct-step recovery cannot create energy during diagonal motion.
    float lastCommandedForwardUe = 0.0f;
    float lastDirectStepHeightUe = 0.0f;
    std::uint64_t directStepCount = 0;

    float yawRateDegPerSecond = 0.0f;
    float throttleAxis = 0.0f;
    float brakeAxis = 0.0f;
    float steerAxis = 0.0f;

    // Listen-server input is captured from BPCharacter_Demo's actual bound
    // axis events, not polled from CharacterMovement. This preserves W and A/D
    // independently while the pawn is attached to the driver's seat.
    float localForwardAxis = 0.0f;
    float localRightAxis = 0.0f;
    double lastLocalForwardAxisAt = -100.0;
    double lastLocalRightAxisAt = -100.0;

    // Vanilla remote clients continue to use stock Character.ServerMove*.
    // InAccel is world-space; View contains the client's view rotation used to
    // reconstruct the original forward/right key axes on the listen server.
    SDK::FVector lastRpcAccelerationWorld{};
    float lastRpcViewYaw = 0.0f;
    bool lastRpcViewYawValid = false;
    double lastRpcInputAt = -100.0;

    // Remote vanilla driver input-transport mode. The stock Character keeps
    // producing ServerMove* so the listen server can read W/A/S/D, but its
    // owner-only replicated walk/sprint/crouch speeds are clamped to a tiny
    // value while driving. That removes local CharacterMovement translation as
    // a competing pose owner. The Character can then use ordinary replicated
    // attachment to follow the truck without ClientAdjustPosition/ClientSetLocation
    // camera tug-of-war. Original values are restored exactly on exit.
    bool remoteInputTransportActive = false;
    float savedWalkSpeed = 0.0f;
    float savedSprintSpeed = 0.0f;
    float savedCrouchWalkSpeed = 0.0f;
    float savedMaxWalkSpeed = 0.0f;
    float savedMaxWalkSpeedCrouched = 0.0f;
    bool savedIgnoreClientMovementErrorChecksAndCorrection = false;
    bool savedServerAcceptClientAuthoritativePosition = false;

    // Passenger uses the same vanilla-Character movement transport suppression
    // as the remote driver so replicated attachment remains the only seat-follow
    // pose lane. Unlike the driver, none of the passenger ServerMove axes are
    // consumed by vehicle propulsion.
    bool passengerRemoteTransportActive = false;
    float passengerSavedWalkSpeed = 0.0f;
    float passengerSavedSprintSpeed = 0.0f;
    float passengerSavedCrouchWalkSpeed = 0.0f;
    float passengerSavedMaxWalkSpeed = 0.0f;
    float passengerSavedMaxWalkSpeedCrouched = 0.0f;
    bool passengerSavedIgnoreClientMovementErrorChecksAndCorrection = false;
    bool passengerSavedServerAcceptClientAuthoritativePosition = false;
    float lastRemoteRawAccel2D = 0.0f;
    float lastRemoteNormalizedAccel = 0.0f;
    std::uint64_t remoteMovePacketCount = 0;
    std::uint64_t suppressedClientTransformRpcCount = 0;
    float lastRemoteMoveTimestamp = 0.0f;
    std::uint8_t lastRemoteMovementMode = 0;
    bool lastRemoteMoveTimestampValid = false;
    double lastRemoteTimestampAt = -100.0;
    bool rearDoorClosed = true;
    bool brakeWasDown = false;
    bool crouchWasDown = false;
    bool passengerCrouchWasDown = false;
    double lastBrakePressAt = -100.0;
    bool emergencyBraking = false;
    float emergencyStartSpeedKmh = 0.0f;
    float emergencyElapsed = 0.0f;
    bool engineRunning = false;

    double lastTickAt = 0.0;
    double lastSubtitleAt = 0.0;
    double lastSeatLockAt = 0.0;
    double lastRemoteMoveRpcAt = 0.0;
    SDK::FVector lastMeasuredLocation{};
    bool measuredLocationInitialized = false;
};

struct DriveState final {
    std::vector<ManagedVehicle> vehicles;
    std::uint32_t nextId = 1;
    SDK::UWorld* world = nullptr;
    bool placementValid = false;
    SDK::FVector placementLocation{};
    SDK::FRotator placementRotation{};
};

DriveState gDrive;

// ServerMovePacked keeps its compressed move payload opaque in this generated
// SDK. While the ORIGINAL ServerMovePacked ProcessEvent is running, UE decodes
// jump intent and reaches Character.CanJumpInternal. Keep a thread-local scope
// only to remember whether THIS packed RPC actually reached that decision point;
// the jump itself is blocked directly by returning false from CanJumpInternal.
// No replicated Character property is temporarily rewritten.
struct PackedSeatJumpHookScope final {
    SDK::ABPCharacter_Demo_C* occupant = nullptr;
    bool sawCanJumpInternal = false;
    bool active = false;
};

thread_local PackedSeatJumpHookScope gPackedSeatJumpHook{};

// DriveVehicleSystem::Tick receives the same GetTickCount64-based monotonic time
// from NativeRuntime. A couple of immediate network publications also need that
// clock outside Tick; keep the helper local to this translation unit so the two
// call sites cannot accidentally refer to a missing global NowSeconds symbol.
double NowSeconds() noexcept {
    return static_cast<double>(GetTickCount64()) / 1000.0;
}

float Clamp(float value, float lo, float hi) noexcept {
    return std::max(lo, std::min(hi, value));
}

float MoveTowards(float current, float target, float maxDelta) noexcept {
    if (current < target) return std::min(target, current + maxDelta);
    return std::max(target, current - maxDelta);
}

float DegreesToRadians(float degrees) noexcept {
    return degrees * 0.01745329251994329577f;
}

float VectorLength2D(const SDK::FVector& v) noexcept {
    return std::sqrt(v.X * v.X + v.Y * v.Y);
}

float Distance(const SDK::FVector& a, const SDK::FVector& b) noexcept {
    const float dx = a.X - b.X;
    const float dy = a.Y - b.Y;
    const float dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float Dot2D(const SDK::FVector& a, const SDK::FVector& b) noexcept {
    return a.X * b.X + a.Y * b.Y;
}

std::wstring Utf8ToWideDrive(const std::string& value) {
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

SDK::FString FStringFromUtf8Drive(const std::string& value) {
    thread_local std::array<std::wstring, 8> buffers;
    thread_local std::size_t cursor = 0;
    std::wstring& wide = buffers[cursor++ % buffers.size()];
    wide = Utf8ToWideDrive(value);
    return SDK::FString(wide.c_str());
}

SDK::FName FNameFromUtf8Drive(const char* value) {
    return SDK::UKismetStringLibrary::Conv_StringToName(
        FStringFromUtf8Drive(value ? value : ""));
}

void SendDriveSubtitle(
    SDK::APlayerController* controller,
    const std::string& text) noexcept {
    if (!controller || text.empty() ||
        !controller->IsA(SDK::AMP_PlayerController_C::StaticClass())) {
        return;
    }
    SDK::FHE_Subtitle subtitle{};
    subtitle.SubtitleText_6_6BCC1FAE4AA18AB3A2C109B289F03ECC =
        SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8Drive(text));
    subtitle.SubtitleSound_7_F7B3336B46D26792EC7D11B38686BB07 = nullptr;
    subtitle.Soundis3D_29_AC97CC71400FF9784591338B5C6BC8B7 = false;
    // Contract: vehicle HUD subtitles are persistent/continuously refreshed and
    // MUST use the exact authored duration 0.
    subtitle.ModifyDuration_or_Sec_46_08FC403D464A20C6CBF55A82BF774C1F = 0.0f;
    SDK::FHE_SubtitleSeq sequence{};
    sequence.AddSubtitle_55_08FC403D464A20C6CBF55A82BF774C1F.Add(subtitle);
    sequence._DelayBeforeStartSequenceSec_51_81E5F8174699CC734A4E6C803D4C9618 = 0.0f;
    static_cast<SDK::AMP_PlayerController_C*>(controller)->HE_Subtitle(sequence);
}

GameTaskResult OkDrive(const std::string& extra = {}) {
    std::ostringstream out;
    out << "{\"implemented\":true,\"native\":true";
    if (!extra.empty()) out << ',' << extra;
    out << '}';
    return {true, out.str(), {}};
}

GameTaskResult FailDrive(const std::string& error) {
    return {false, {}, error};
}

float JsonFloat(const std::string& json, const char* key, float fallback) {
    float value = fallback;
    return TryExtractJsonFloat(json, key, &value) ? value : fallback;
}

int JsonInt(const std::string& json, const char* key, int fallback) {
    std::int32_t value = fallback;
    return TryExtractJsonInt32(json, key, &value) ? value : fallback;
}

bool JsonBool(const std::string& json, const char* key, bool fallback) {
    bool value = fallback;
    return TryExtractJsonBool(json, key, &value) ? value : fallback;
}

std::string JsonString(
    const std::string& json,
    const char* key,
    const std::string& fallback = {}) {
    const std::string value = ExtractJsonString(json, key);
    return value.empty() ? fallback : value;
}

bool IsClassName(const SDK::UObject* object, const char* name) noexcept {
    return object && object->Class && name && object->Class->GetName() == name;
}

ManagedVehicle* VehicleById(std::uint32_t id) noexcept {
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.id == id) return &vehicle;
    }
    return nullptr;
}

ManagedVehicle* VehicleByTruck(const SDK::UObject* object) noexcept {
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.truck == object) return &vehicle;
    }
    return nullptr;
}

SDK::UObject* ResolveSeatCandidate(const SDK::UObject* object) noexcept {
    if (!object) return nullptr;
    SDK::UObject* candidate = const_cast<SDK::UObject*>(object);
    // Character ServerMove* RPCs are UCharacterMovementComponent functions,
    // while Jump/Crouch can be Character functions. Normalize both to the pawn.
    if (object->IsA(SDK::UActorComponent::StaticClass())) {
        auto* component = static_cast<SDK::UActorComponent*>(candidate);
        if (SDK::AActor* owner = component->GetOwner()) candidate = owner;
    }
    return candidate;
}

ManagedVehicle* VehicleByDriver(const SDK::UObject* object) noexcept {
    SDK::UObject* candidate = ResolveSeatCandidate(object);
    if (!candidate) return nullptr;
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.driver == candidate) return &vehicle;
    }
    return nullptr;
}

ManagedVehicle* VehicleByPassenger(const SDK::UObject* object) noexcept {
    SDK::UObject* candidate = ResolveSeatCandidate(object);
    if (!candidate) return nullptr;
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.passenger == candidate) return &vehicle;
    }
    return nullptr;
}

ManagedVehicle* VehicleByOccupant(
    const SDK::UObject* object,
    SeatRole* role = nullptr) noexcept {
    SDK::UObject* candidate = ResolveSeatCandidate(object);
    if (!candidate) return nullptr;
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.driver == candidate) {
            if (role) *role = SeatRole::Driver;
            return &vehicle;
        }
        if (vehicle.passenger == candidate) {
            if (role) *role = SeatRole::Passenger;
            return &vehicle;
        }
    }
    return nullptr;
}

ManagedVehicle* VehicleByButton(
    const SDK::UObject* object,
    DriveButtonKind* kind) noexcept {
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.driverButtonA == object) {
            if (kind) *kind = DriveButtonKind::Driver;
            return &vehicle;
        }
        if (vehicle.driverButtonB == object) {
            if (kind) *kind = DriveButtonKind::Passenger;
            return &vehicle;
        }
        if (vehicle.doorButton == object) {
            if (kind) *kind = DriveButtonKind::Door;
            return &vehicle;
        }
        if (vehicle.gearButton == object) {
            if (kind) *kind = DriveButtonKind::Gear;
            return &vehicle;
        }
    }
    return nullptr;
}

bool IsAttachedToTruckRecursive(
    SDK::AActor* actor,
    SDK::AActor* truck) noexcept {
    if (!actor || !truck) return false;
    SDK::AActor* current = actor;
    // Passenger blueprints may attach the pawn to an intermediate seat/child
    // actor rather than directly to the truck. Walk a short parent chain; this
    // is relationship-based and intentionally never guesses occupancy by
    // position, so nearby players do not receive the in-vehicle HUD.
    for (int depth = 0; depth < 8 && current; ++depth) {
        SDK::AActor* parent = current->GetAttachParentActor();
        if (!parent) return false;
        if (parent == truck) return true;
        if (parent == current) return false;
        current = parent;
    }
    return false;
}

bool IsPlayerAboardStockTruck(
    const ManagedVehicle& vehicle,
    SDK::AActor* actor) noexcept {
    if (!actor || !vehicle.truck) return false;
    if (actor == vehicle.driver || actor == vehicle.passenger) return true;
    if (IsAttachedToTruckRecursive(actor, vehicle.truck)) return true;
    // BP_AlmondTruck_2's authored Box is the same stock overlap volume used by
    // its begin/end overlap graph.  Passengers that use the vanilla rear-door
    // path can remain physically inside this volume instead of being attached,
    // so use the authored component rather than guessing from world position.
    return vehicle.interiorBox && vehicle.interiorBox->IsOverlappingActor(actor);
}

native::PlayerHandle PlayerByPawn(
    SDK::UWorld* world,
    SDK::APawn* pawn) noexcept {
    for (auto player : native::Players(world)) {
        if (player.pawn == pawn) return player;
    }
    return {};
}

const char* GearText(DriveGear gear) noexcept {
    switch (gear) {
    case DriveGear::Drive: return "D";
    case DriveGear::Reverse: return "R";
    case DriveGear::Neutral:
    default: return "N";
    }
}

void CycleGear(ManagedVehicle& vehicle) noexcept {
    switch (vehicle.gear) {
    case DriveGear::Neutral:
        vehicle.gear = DriveGear::Drive;
        break;
    case DriveGear::Drive:
        vehicle.gear = DriveGear::Reverse;
        break;
    case DriveGear::Reverse:
    default:
        vehicle.gear = DriveGear::Neutral;
        break;
    }
    // A gear click starts a fresh drivetrain decision on the next fixed step.
    vehicle.emergencyBraking = false;
    vehicle.emergencyElapsed = 0.0f;
    if (vehicle.gear == DriveGear::Neutral) vehicle.engineRunning = false;
}

bool PermissionAllows(
    ManagedVehicle& vehicle,
    const native::PlayerHandle& player,
    SDK::UWorld* world) noexcept {
    if (!player.pawn || !player.controller) return false;
    if (vehicle.permission == DrivePermission::Everyone) return true;
    if (vehicle.permission == DrivePermission::HostOnly) {
        const native::PlayerHandle host = native::LocalPlayer(world);
        return host.controller && host.controller == player.controller;
    }
    if (vehicle.allowedPlayerState && player.state == vehicle.allowedPlayerState) {
        return true;
    }
    const std::string steamId = native::SteamId(player);
    return !vehicle.allowedSteamId.empty() && steamId == vehicle.allowedSteamId;
}

SDK::FVector TransformLocalPoint(
    SDK::AActor* actor,
    const SDK::FVector& local) noexcept {
    if (!actor) return local;
    const SDK::FTransform transform = actor->GetTransform();
    return SDK::UKismetMathLibrary::TransformLocation(transform, local);
}

struct CalibratedRelativeTransform final {
    SDK::FVector location{};
    SDK::FRotator rotation{};
};

CalibratedRelativeTransform RelativeFromReference(
    const SDK::FVector& referenceWorldLocation,
    const SDK::FRotator& referenceWorldRotation) noexcept {
    const SDK::FTransform referenceTruck = SDK::UKismetMathLibrary::MakeTransform(
        kReferenceTruckWorldLocation,
        kReferenceTruckWorldRotation,
        SDK::FVector{1.0f, 1.0f, 1.0f});
    CalibratedRelativeTransform out{};
    out.location = SDK::UKismetMathLibrary::InverseTransformLocation(
        referenceTruck, referenceWorldLocation);
    out.rotation = SDK::UKismetMathLibrary::NormalizedDeltaRotator(
        referenceWorldRotation, kReferenceTruckWorldRotation);
    return out;
}

CalibratedRelativeTransform GearRelativeFromReference(
    const SDK::FVector& referenceWorldLocation,
    const SDK::FRotator& referenceWorldRotation) noexcept {
    const SDK::FTransform referenceTruck = SDK::UKismetMathLibrary::MakeTransform(
        kReferenceTruckWorldLocation,
        kReferenceTruckWorldRotation,
        SDK::FVector{1.0f, 1.0f, 1.0f});
    CalibratedRelativeTransform out{};
    out.location = SDK::UKismetMathLibrary::InverseTransformLocation(
        referenceTruck, referenceWorldLocation);
    // Unlike the existing yaw-only buttons, the supplied gear-button world
    // rotation has a 270-degree roll. Use full transform rotation inversion so
    // the reference pose round-trips exactly instead of relying on Euler delta.
    out.rotation = SDK::UKismetMathLibrary::InverseTransformRotation(
        referenceTruck, referenceWorldRotation);
    return out;
}

SDK::FVector CalibratedSeatBaseLocal(SeatRole role) noexcept {
    const SDK::FTransform referenceTruck = SDK::UKismetMathLibrary::MakeTransform(
        kReferenceTruckWorldLocation,
        kReferenceTruckWorldRotation,
        SDK::FVector{1.0f, 1.0f, 1.0f});
    const SDK::FVector referenceWorld = role == SeatRole::Driver
        ? kReferenceDriverSeatWorldLocation
        : kReferencePassengerSeatWorldLocation;
    return SDK::UKismetMathLibrary::InverseTransformLocation(
        referenceTruck, referenceWorld);
}

SDK::FVector SeatLocal(const ManagedVehicle& vehicle, SeatRole role) noexcept {
    const SDK::FVector baseLocal = CalibratedSeatBaseLocal(role);
    const bool raised = role == SeatRole::Driver
        ? vehicle.driverSeatRaised : vehicle.passengerSeatRaised;
    if (!raised) return baseLocal;

    // The user contract says the occupant's WORLD Z changes by exactly 111.
    // Do not blindly add 111 to truck-local Z: on a pitched/rolled vehicle that
    // would move along the cab's Up vector instead of the world's Z axis. Build
    // the calibrated seat in world space, add exactly +111 world-Z, then convert
    // that point back to the truck-relative location required by Attachment.
    if (vehicle.truck) {
        const SDK::FTransform truckTransform = vehicle.truck->GetTransform();
        SDK::FVector raisedWorld = SDK::UKismetMathLibrary::TransformLocation(
            truckTransform, baseLocal);
        raisedWorld.Z += kSeatJumpToggleZUe;
        return SDK::UKismetMathLibrary::InverseTransformLocation(
            truckTransform, raisedWorld);
    }

    SDK::FVector fallback = baseLocal;
    fallback.Z += kSeatJumpToggleZUe;
    return fallback;
}

SDK::FVector DriverSeatLocal(const ManagedVehicle& vehicle) noexcept {
    return SeatLocal(vehicle, SeatRole::Driver);
}

SDK::FVector PassengerSeatLocal(const ManagedVehicle& vehicle) noexcept {
    return SeatLocal(vehicle, SeatRole::Passenger);
}

float DecompressAxisFromShort(std::uint16_t value) noexcept {
    return static_cast<float>(value) * (360.0f / 65536.0f);
}

float ViewYawFromPacked(std::uint32_t view) noexcept {
    // UE4 Character::ServerMove packs Pitch in the low 16 bits and Yaw in the
    // high 16 bits. Use the client's own view yaw rather than a potentially
    // one-packet-late server Controller rotation when reconstructing W/A/S/D.
    return DecompressAxisFromShort(static_cast<std::uint16_t>(view >> 16));
}

void PrimeManagedActorNetworkFlags(
    SDK::AActor* actor,
    bool replicateMovement,
    float netUpdateFrequency,
    float netPriority) noexcept {
    if (!actor) return;
    actor->bNetTemporary = false;
    actor->bNetStartup = false;
    actor->bTearOff = false;
    actor->SetReplicates(true);
    actor->SetReplicateMovement(replicateMovement);
    actor->bAlwaysRelevant = true;
    actor->bOnlyRelevantToOwner = false;
    actor->bNetUseOwnerRelevancy = false;
    actor->bNetLoadOnClient = true;
    actor->SetNetDormancy(SDK::ENetDormancy::DORM_Never);
    actor->NetCullDistanceSquared = 1.0e12f;
    actor->NetUpdateFrequency = netUpdateFrequency;
    actor->MinNetUpdateFrequency = netUpdateFrequency;
    actor->NetPriority = netPriority;
    actor->bAutoDestroyWhenFinished = false;
    actor->SetLifeSpan(0.0f);
    actor->SetActorHiddenInGame(false);
}

SDK::AActor* SpawnManagedReplicatedActor(
    SDK::UWorld* world,
    const char* classPath,
    const SDK::FVector& location,
    const SDK::FRotator& rotation,
    const SDK::FVector& scale,
    SDK::AActor* owner,
    bool replicateMovement,
    float netUpdateFrequency,
    float netPriority) noexcept {
    if (!world || !classPath) return nullptr;
    SDK::UClass* actorClass = native::LoadClass(classPath);
    if (!actorClass) return nullptr;

    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        location, rotation, scale);
    SDK::AActor* actor = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
        world, actorClass, transform,
        SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn, owner);
    if (!actor) return nullptr;

    // Set the network contract BEFORE FinishSpawning. Deferred spawn exists
    // specifically so properties can be configured before Blueprint construction
    // and BeginPlay. This guarantees the NetDriver sees a persistent replicated
    // actor from its first finalized frame instead of relying on a post-spawn
    // SetReplicates repair that can race initial channel creation.
    PrimeManagedActorNetworkFlags(
        actor, replicateMovement, netUpdateFrequency, netPriority);

    actor = SDK::UGameplayStatics::FinishSpawningActor(actor, transform);
    if (!actor) return nullptr;

    // Construction scripts are allowed to overwrite defaults, so immediately
    // reassert the same invariant after construction/BeginPlay as well.
    PrimeManagedActorNetworkFlags(
        actor, replicateMovement, netUpdateFrequency, netPriority);
    actor->FlushNetDormancy();
    actor->ForceNetUpdate();
    return actor;
}

SDK::AActor* SpawnAttachedButton(
    SDK::UWorld* world,
    SDK::AActor* truck,
    const CalibratedRelativeTransform& relative) noexcept {
    if (!world || !truck) return nullptr;

    // Spawn at the truck origin, attach first, then write the authored LOCAL
    // transform directly.  This avoids accumulating two transform conversions
    // (local->world before spawn, then world->relative during KeepWorld attach),
    // which was the source of visible button offsets on rotated/sloped trucks.
    SDK::AActor* button = SpawnManagedReplicatedActor(
        world, kButtonClassPath,
        truck->K2_GetActorLocation(),
        truck->K2_GetActorRotation(),
        SDK::FVector{1.0f, 1.0f, 1.0f}, truck, true, 30.0f, 3.0f);
    if (!button || !IsClassName(button, kButtonClassName)) {
        if (button) button->K2_DestroyActor();
        return nullptr;
    }
    button->SetActorEnableCollision(true);
    button->ForceNetUpdate();

    // BP_button does NOT use its DefaultSceneRoot for interaction.  The parent
    // InteractableActor supplies a Box component whose authored collision
    // profile is literally "Interactable".  A previous build only touched the
    // root (which is a plain SceneComponent), so it did nothing to protect the
    // actual interaction primitive.  Restore that authored Box explicitly and
    // make every other primitive query-only/no-physics so the button can never
    // fight the truck rigid body.
    SDK::UPrimitiveComponent* interactBox = nullptr;
    SDK::UObject* boxObject = nullptr;
    if (native::GetObjectProperty(button, "Box", &boxObject) &&
        boxObject && boxObject->IsA(SDK::UPrimitiveComponent::StaticClass())) {
        interactBox = static_cast<SDK::UPrimitiveComponent*>(boxObject);
        interactBox->SetSimulatePhysics(false);
        interactBox->SetCollisionEnabled(SDK::ECollisionEnabled::QueryOnly);
        interactBox->SetCollisionProfileName(FNameFromUtf8Drive("Interactable"), true);
    }
    const auto buttonPrimitives = button->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UPrimitiveComponent::StaticClass()));
    // Property lookup on inherited Blueprint components can vary between SDK
    // dumps. Fall back to the actual UBoxComponent so we never accidentally
    // disable the real interaction box when the reflected "Box" property is
    // absent from a particular cooked layout.
    if (!interactBox) {
        for (SDK::UActorComponent* component : buttonPrimitives) {
            if (component && component->IsA(SDK::UBoxComponent::StaticClass())) {
                interactBox = static_cast<SDK::UPrimitiveComponent*>(component);
                break;
            }
        }
    }
    for (SDK::UActorComponent* component : buttonPrimitives) {
        if (!component || !component->IsA(SDK::UPrimitiveComponent::StaticClass())) continue;
        auto* primitive = static_cast<SDK::UPrimitiveComponent*>(component);
        primitive->SetSimulatePhysics(false);
        if (primitive == interactBox) {
            primitive->SetCollisionEnabled(SDK::ECollisionEnabled::QueryOnly);
            primitive->SetCollisionProfileName(FNameFromUtf8Drive("Interactable"), true);
        }
        // Preserve every non-Box component's authored query response. The only
        // regression was the hidden chassis participating in scene queries;
        // changing decorative component profiles here would be unnecessary and
        // could break game-specific interaction traces.
    }
    button->K2_AttachToActor(
        truck, SDK::FName{},
        SDK::EAttachmentRule::SnapToTarget,
        SDK::EAttachmentRule::SnapToTarget,
        SDK::EAttachmentRule::KeepWorld,
        false);
    SDK::FHitResult hit{};
    button->K2_SetActorRelativeLocation(relative.location, false, &hit, true);
    button->K2_SetActorRelativeRotation(relative.rotation, false, &hit, true);
    return button;
}

void SetRemoteDriverInputTransportMode(ManagedVehicle& vehicle, bool enabled) noexcept;
void SetRemotePassengerTransportMode(ManagedVehicle& vehicle, bool enabled) noexcept;

void DestroyVehicleActors(ManagedVehicle& vehicle) noexcept {
    if (vehicle.driver) {
        SetRemoteDriverInputTransportMode(vehicle, false);
        vehicle.driver->K2_DetachFromActor(
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld);
        vehicle.driver->SetActorEnableCollision(vehicle.driverCollisionWasEnabled);
    }
    if (vehicle.passenger) {
        SetRemotePassengerTransportMode(vehicle, false);
        vehicle.passenger->K2_DetachFromActor(
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld,
            SDK::EDetachmentRule::KeepWorld);
        vehicle.passenger->SetActorEnableCollision(vehicle.passengerCollisionWasEnabled);
    }
    for (SDK::AActor* button : {
             vehicle.driverButtonA, vehicle.driverButtonB, vehicle.doorButton,
             vehicle.gearButton}) {
        if (button) button->K2_DestroyActor();
    }
    if (vehicle.truck) vehicle.truck->K2_DestroyActor();
    vehicle = {};
}

bool InvokeVehicleFunction(
    ManagedVehicle& vehicle,
    const char* functionName) noexcept {
    if (!vehicle.truck || !functionName) return false;
    ScopedVehicleInternalCall trusted;
    return native::InvokeNoArgs(vehicle.truck, functionName);
}

void StartEngineIfNeeded(ManagedVehicle& vehicle) noexcept {
    if (vehicle.engineRunning) return;
    // CRITICAL VANILLA-CLIENT ISOLATION:
    // Never call BP_AlmondTruck_2.StartCar for a SEMOD-managed truck. The DLL
    // exists only on the listen server, so any authored multicast/replicated
    // side effect reached by StartCar would execute unfiltered on a vanilla
    // client and could re-enable ReceiveTick/MoveTruck/timeline movement there.
    // SEMOD owns propulsion completely; engineRunning is only our local state.
    vehicle.engineRunning = true;
}

void StopEngineIfNeeded(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.engineRunning) return;
    // MC_Brake is an authored network-facing path. Do not broadcast it to
    // vanilla clients: client-side Blueprint route logic must never get a chance
    // to become a second transform owner for the replicated visual truck.
    vehicle.engineRunning = false;
}

void ApplyRearDoorState(
    ManagedVehicle& vehicle,
    bool closed) noexcept {
    if (!vehicle.truck) return;
    vehicle.rearDoorClosed = closed;
    // Closed is the ONLY networked door state. Vanilla clients receive the
    // replicated property and run their stock OnRep_Closed locally. Avoid
    // OpenDoors/CloseDoors entry points on the server because their authored
    // graphs are not filtered on vanilla clients if they ever fan out to RPCs.
    (void)native::SetBoolProperty(vehicle.truck, "Closed", closed);
    // RepNotify does not execute automatically on authority for a direct write.
    // Invoke only the local notification under the trusted call window.
    (void)InvokeVehicleFunction(vehicle, "OnRep_Closed");
    vehicle.truck->ForceNetUpdate();
}

void ToggleRearDoor(ManagedVehicle& vehicle) noexcept {
    ApplyRearDoorState(vehicle, !vehicle.rearDoorClosed);
}

void EnforceRearDoorOwnership(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck) return;
    bool authoredClosed = vehicle.rearDoorClosed;
    if (!native::GetBoolProperty(vehicle.truck, "Closed", &authoredClosed)) return;
    if (authoredClosed == vehicle.rearDoorClosed) return;
    // Some stock graph path changed Closed directly.  SEMOD owns the rear-door
    // state for managed vehicles, so restore it before the next replication.
    (void)native::SetBoolProperty(vehicle.truck, "Closed", vehicle.rearDoorClosed);
    vehicle.truck->ForceNetUpdate();
}

SDK::ABPCharacter_Demo_C* SeatPawn(ManagedVehicle& vehicle, SeatRole role) noexcept {
    return role == SeatRole::Driver ? vehicle.driver : vehicle.passenger;
}

SDK::APlayerController* SeatController(ManagedVehicle& vehicle, SeatRole role) noexcept {
    return role == SeatRole::Driver ? vehicle.driverController : vehicle.passengerController;
}

bool& SeatJumpRaised(ManagedVehicle& vehicle, SeatRole role) noexcept {
    return role == SeatRole::Driver ? vehicle.driverSeatRaised : vehicle.passengerSeatRaised;
}

bool& SeatJumpLatch(ManagedVehicle& vehicle, SeatRole role) noexcept {
    return role == SeatRole::Driver
        ? vehicle.driverJumpPressedLatch : vehicle.passengerJumpPressedLatch;
}

void SetSeatTransform(ManagedVehicle& vehicle, SeatRole role) noexcept {
    SDK::ABPCharacter_Demo_C* pawn = SeatPawn(vehicle, role);
    if (!pawn || !vehicle.truck) return;

    SDK::FHitResult hit{};
    const SDK::FVector desiredLocal = SeatLocal(vehicle, role);
    // Keep explicit driver/passenger branches here: both are autonomous vanilla
    // Characters, but preserving role-specific pointers makes it impossible to
    // accidentally feed passenger movement into the driver control lane.
    if (role == SeatRole::Driver && vehicle.driver &&
        vehicle.driver->GetAttachParentActor() == vehicle.truck) {
        bool needsSeatRepair = true;
        if (vehicle.driver->RootComponent) {
            const SDK::FVector rel = vehicle.driver->RootComponent->RelativeLocation;
            const float dx = rel.X - desiredLocal.X;
            const float dy = rel.Y - desiredLocal.Y;
            const float dz = rel.Z - desiredLocal.Z;
            needsSeatRepair = (dx * dx + dy * dy + dz * dz) > 4.0f; // >2 uu
        }
        if (needsSeatRepair) {
            vehicle.driver->K2_SetActorRelativeLocation(desiredLocal, false, &hit, true);
            SDK::USceneComponent* PawnRoot = vehicle.driver->K2_GetRootComponent();
            const float RelativeYaw = PawnRoot ? PawnRoot->RelativeRotation.Yaw : 0.0f;
            vehicle.driver->K2_SetActorRelativeRotation({ 0.0f, RelativeYaw, 0.0f }, false, nullptr, true);
            vehicle.driver->ForceNetUpdate();
        }
        return;
    }
    if (role == SeatRole::Passenger && vehicle.passenger &&
        vehicle.passenger->GetAttachParentActor() == vehicle.truck) {
        bool needsSeatRepair = true;
        if (vehicle.passenger->RootComponent) {
            const SDK::FVector rel = vehicle.passenger->RootComponent->RelativeLocation;
            const float dx = rel.X - desiredLocal.X;
            const float dy = rel.Y - desiredLocal.Y;
            const float dz = rel.Z - desiredLocal.Z;
            needsSeatRepair = (dx * dx + dy * dy + dz * dz) > 4.0f; // >2 uu
        }
        if (needsSeatRepair) {
            vehicle.passenger->K2_SetActorRelativeLocation(desiredLocal, false, &hit, true);
            SDK::USceneComponent* PawnRoot = vehicle.passenger->K2_GetRootComponent();
            const float RelativeYaw = PawnRoot ? PawnRoot->RelativeRotation.Yaw : 0.0f;
            vehicle.passenger->K2_SetActorRelativeRotation({ 0.0f, RelativeYaw, 0.0f }, false, nullptr, true);
            vehicle.passenger->ForceNetUpdate();
        }
        return;
    }

    const SDK::FVector seatWorld = TransformLocalPoint(vehicle.truck, desiredLocal);
    const SDK::FRotator rotation = vehicle.truck->K2_GetActorRotation();
    pawn->K2_SetActorLocationAndRotation(
        seatWorld, rotation, false, &hit, true);
}

void SetDriverSeatTransform(ManagedVehicle& vehicle) noexcept {
    SetSeatTransform(vehicle, SeatRole::Driver);
}

void SetPassengerSeatTransform(ManagedVehicle& vehicle) noexcept {
    SetSeatTransform(vehicle, SeatRole::Passenger);
}

void ToggleOccupantJumpHeight(ManagedVehicle& vehicle, SeatRole role) noexcept {
    SDK::ABPCharacter_Demo_C* pawn = SeatPawn(vehicle, role);
    if (!pawn || !vehicle.truck) return;
    SeatJumpRaised(vehicle, role) = !SeatJumpRaised(vehicle, role);
    SetSeatTransform(vehicle, role);
    pawn->ForceNetUpdate();
    vehicle.truck->ForceNetUpdate();
}

void HandleSeatJumpPressed(ManagedVehicle& vehicle, SeatRole role) noexcept {
    bool& latch = SeatJumpLatch(vehicle, role);
    if (latch) return;
    latch = true;
    ToggleOccupantJumpHeight(vehicle, role);
}

void HandleSeatJumpReleased(ManagedVehicle& vehicle, SeatRole role) noexcept {
    SeatJumpLatch(vehicle, role) = false;
}

void HandleCompressedSeatJumpFlag(
    ManagedVehicle& vehicle,
    SeatRole role,
    std::uint8_t flags) noexcept {
    if ((flags & kCharacterJumpPressedFlag) != 0u) {
        HandleSeatJumpPressed(vehicle, role);
    } else {
        HandleSeatJumpReleased(vehicle, role);
    }
}

void ConsumeCompressedSeatJumpFlag(
    ManagedVehicle& vehicle,
    SeatRole role,
    std::uint8_t& flags) noexcept {
    // Non-packed ServerMove variants expose the exact FSavedMove compressed
    // flags.  Read the real network Jump edge for our seat toggle, then REMOVE
    // FLAG_JumpPressed before the stock Character RPC sees it.  The remainder
    // of ServerMove (W/A/S/D, view, ACK protocol, timestamps...) stays native.
    HandleCompressedSeatJumpFlag(vehicle, role, flags);
    flags = static_cast<std::uint8_t>(
        flags & static_cast<std::uint8_t>(~kCharacterJumpPressedFlag));
}

void BeginPackedSeatJumpSuppression(
    ManagedVehicle&,
    SeatRole,
    SDK::ABPCharacter_Demo_C* occupant) noexcept {
    if (!occupant) return;
    // ProcessEvent is synchronous. Overwrite any stale marker from an aborted
    // earlier call; there is no Character-property state to restore and no
    // ManagedVehicle pointer is retained across the original engine call.
    gPackedSeatJumpHook = {};
    gPackedSeatJumpHook.occupant = occupant;
    gPackedSeatJumpHook.active = true;
}

void EndPackedSeatJumpSuppression(SDK::UObject* expectedOccupant) noexcept {
    if (!gPackedSeatJumpHook.active) return;
    if (expectedOccupant && gPackedSeatJumpHook.occupant != expectedOccupant) return;
    gPackedSeatJumpHook = {};
}

void MarkRemoteDriverTransportSpeedsDirty(SDK::ABPCharacter_Demo_C* driver) noexcept {
    if (!driver) return;
    SDK::UNetPushModelHelpers::MarkPropertyDirty(
        driver, FNameFromUtf8Drive("WalkSpeed"));
    SDK::UNetPushModelHelpers::MarkPropertyDirty(
        driver, FNameFromUtf8Drive("SprintSpeed"));
    SDK::UNetPushModelHelpers::MarkPropertyDirty(
        driver, FNameFromUtf8Drive("CrouchWalkSpeed"));
}

void SetRemoteDriverInputTransportMode(
    ManagedVehicle& vehicle,
    bool enabled) noexcept {
    if (!vehicle.driver || !vehicle.driver->CharacterMovement) return;

    auto* driver = vehicle.driver;
    auto* movement = driver->CharacterMovement;

    if (enabled) {
        if (vehicle.remoteInputTransportActive) return;
        vehicle.savedWalkSpeed = driver->WalkSpeed;
        vehicle.savedSprintSpeed = driver->SprintSpeed;
        vehicle.savedCrouchWalkSpeed = driver->CrouchWalkSpeed;
        vehicle.savedMaxWalkSpeed = movement->MaxWalkSpeed;
        vehicle.savedMaxWalkSpeedCrouched = movement->MaxWalkSpeedCrouched;
        vehicle.savedIgnoreClientMovementErrorChecksAndCorrection =
            movement->bIgnoreClientMovementErrorChecksAndCorrection;
        vehicle.savedServerAcceptClientAuthoritativePosition =
            movement->bServerAcceptClientAuthoritativePosition;
        vehicle.remoteInputTransportActive = true;

        // Keep the vanilla autonomous proxy producing ServerMove* input while
        // making its local walking displacement negligible. More importantly,
        // suppress UE's OWN server->client position correction during driving.
        // The server intentionally seat-locks its copy while the client predicts
        // CharacterMovement, so normal error checking would eventually emit a
        // stock ClientAdjustPosition and cause the intermittent camera/ground
        // snap reported by the user.
        constexpr float kInputTransportWalkSpeed = 1.0f;
        driver->WalkSpeed = kInputTransportWalkSpeed;
        driver->SprintSpeed = kInputTransportWalkSpeed;
        driver->CrouchWalkSpeed = kInputTransportWalkSpeed;
        movement->MaxWalkSpeed = kInputTransportWalkSpeed;
        movement->MaxWalkSpeedCrouched = kInputTransportWalkSpeed;
        movement->bIgnoreClientMovementErrorChecksAndCorrection = true;
        // Never let UE copy the client's locally predicted seat drift back onto
        // the authoritative server Character while corrections are ignored.
        movement->bServerAcceptClientAuthoritativePosition = false;
    } else {
        if (!vehicle.remoteInputTransportActive) return;
        driver->WalkSpeed = vehicle.savedWalkSpeed;
        driver->SprintSpeed = vehicle.savedSprintSpeed;
        driver->CrouchWalkSpeed = vehicle.savedCrouchWalkSpeed;
        movement->MaxWalkSpeed = vehicle.savedMaxWalkSpeed;
        movement->MaxWalkSpeedCrouched = vehicle.savedMaxWalkSpeedCrouched;
        movement->bIgnoreClientMovementErrorChecksAndCorrection =
            vehicle.savedIgnoreClientMovementErrorChecksAndCorrection;
        movement->bServerAcceptClientAuthoritativePosition =
            vehicle.savedServerAcceptClientAuthoritativePosition;
        vehicle.remoteInputTransportActive = false;
    }

    MarkRemoteDriverTransportSpeedsDirty(driver);
    driver->ForceNetUpdate();
}

void MaintainRemoteDriverInputTransportMode(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.remoteInputTransportActive || !vehicle.driver ||
        !vehicle.driver->CharacterMovement) {
        return;
    }

    constexpr float kInputTransportWalkSpeed = 1.0f;
    auto* driver = vehicle.driver;
    auto* movement = driver->CharacterMovement;
    bool repaired = false;
    if (driver->WalkSpeed != kInputTransportWalkSpeed) {
        driver->WalkSpeed = kInputTransportWalkSpeed;
        repaired = true;
    }
    if (driver->SprintSpeed != kInputTransportWalkSpeed) {
        driver->SprintSpeed = kInputTransportWalkSpeed;
        repaired = true;
    }
    if (driver->CrouchWalkSpeed != kInputTransportWalkSpeed) {
        driver->CrouchWalkSpeed = kInputTransportWalkSpeed;
        repaired = true;
    }
    if (movement->MaxWalkSpeed != kInputTransportWalkSpeed) {
        movement->MaxWalkSpeed = kInputTransportWalkSpeed;
        repaired = true;
    }
    if (movement->MaxWalkSpeedCrouched != kInputTransportWalkSpeed) {
        movement->MaxWalkSpeedCrouched = kInputTransportWalkSpeed;
        repaired = true;
    }
    if (!movement->bIgnoreClientMovementErrorChecksAndCorrection) {
        movement->bIgnoreClientMovementErrorChecksAndCorrection = true;
        repaired = true;
    }
    if (movement->bServerAcceptClientAuthoritativePosition) {
        movement->bServerAcceptClientAuthoritativePosition = false;
        repaired = true;
    }
    if (repaired) {
        MarkRemoteDriverTransportSpeedsDirty(driver);
        driver->ForceNetUpdate();
    }
}


void SetRemotePassengerTransportMode(
    ManagedVehicle& vehicle,
    bool enabled) noexcept {
    if (!vehicle.passenger || !vehicle.passenger->CharacterMovement) return;

    auto* passenger = vehicle.passenger;
    auto* movement = passenger->CharacterMovement;
    if (enabled) {
        if (vehicle.passengerRemoteTransportActive) return;
        vehicle.passengerSavedWalkSpeed = passenger->WalkSpeed;
        vehicle.passengerSavedSprintSpeed = passenger->SprintSpeed;
        vehicle.passengerSavedCrouchWalkSpeed = passenger->CrouchWalkSpeed;
        vehicle.passengerSavedMaxWalkSpeed = movement->MaxWalkSpeed;
        vehicle.passengerSavedMaxWalkSpeedCrouched = movement->MaxWalkSpeedCrouched;
        vehicle.passengerSavedIgnoreClientMovementErrorChecksAndCorrection =
            movement->bIgnoreClientMovementErrorChecksAndCorrection;
        vehicle.passengerSavedServerAcceptClientAuthoritativePosition =
            movement->bServerAcceptClientAuthoritativePosition;
        vehicle.passengerRemoteTransportActive = true;

        constexpr float kSeatTransportWalkSpeed = 1.0f;
        passenger->WalkSpeed = kSeatTransportWalkSpeed;
        passenger->SprintSpeed = kSeatTransportWalkSpeed;
        passenger->CrouchWalkSpeed = kSeatTransportWalkSpeed;
        movement->MaxWalkSpeed = kSeatTransportWalkSpeed;
        movement->MaxWalkSpeedCrouched = kSeatTransportWalkSpeed;
        movement->bIgnoreClientMovementErrorChecksAndCorrection = true;
        movement->bServerAcceptClientAuthoritativePosition = false;
    } else {
        if (!vehicle.passengerRemoteTransportActive) return;
        passenger->WalkSpeed = vehicle.passengerSavedWalkSpeed;
        passenger->SprintSpeed = vehicle.passengerSavedSprintSpeed;
        passenger->CrouchWalkSpeed = vehicle.passengerSavedCrouchWalkSpeed;
        movement->MaxWalkSpeed = vehicle.passengerSavedMaxWalkSpeed;
        movement->MaxWalkSpeedCrouched = vehicle.passengerSavedMaxWalkSpeedCrouched;
        movement->bIgnoreClientMovementErrorChecksAndCorrection =
            vehicle.passengerSavedIgnoreClientMovementErrorChecksAndCorrection;
        movement->bServerAcceptClientAuthoritativePosition =
            vehicle.passengerSavedServerAcceptClientAuthoritativePosition;
        vehicle.passengerRemoteTransportActive = false;
    }

    MarkRemoteDriverTransportSpeedsDirty(passenger);
    passenger->ForceNetUpdate();
}

void MaintainRemotePassengerTransportMode(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.passengerRemoteTransportActive || !vehicle.passenger ||
        !vehicle.passenger->CharacterMovement) {
        return;
    }
    constexpr float kSeatTransportWalkSpeed = 1.0f;
    auto* passenger = vehicle.passenger;
    auto* movement = passenger->CharacterMovement;
    bool repaired = false;
    if (passenger->WalkSpeed != kSeatTransportWalkSpeed) {
        passenger->WalkSpeed = kSeatTransportWalkSpeed;
        repaired = true;
    }
    if (passenger->SprintSpeed != kSeatTransportWalkSpeed) {
        passenger->SprintSpeed = kSeatTransportWalkSpeed;
        repaired = true;
    }
    if (passenger->CrouchWalkSpeed != kSeatTransportWalkSpeed) {
        passenger->CrouchWalkSpeed = kSeatTransportWalkSpeed;
        repaired = true;
    }
    if (movement->MaxWalkSpeed != kSeatTransportWalkSpeed) {
        movement->MaxWalkSpeed = kSeatTransportWalkSpeed;
        repaired = true;
    }
    if (movement->MaxWalkSpeedCrouched != kSeatTransportWalkSpeed) {
        movement->MaxWalkSpeedCrouched = kSeatTransportWalkSpeed;
        repaired = true;
    }
    if (!movement->bIgnoreClientMovementErrorChecksAndCorrection) {
        movement->bIgnoreClientMovementErrorChecksAndCorrection = true;
        repaired = true;
    }
    if (movement->bServerAcceptClientAuthoritativePosition) {
        movement->bServerAcceptClientAuthoritativePosition = false;
        repaired = true;
    }
    if (repaired) {
        MarkRemoteDriverTransportSpeedsDirty(passenger);
        passenger->ForceNetUpdate();
    }
}

bool EnterDriver(
    ManagedVehicle& vehicle,
    const native::PlayerHandle& player,
    SDK::UWorld* world) noexcept {
    if (!world || vehicle.driver || !player.pawn || !player.controller ||
        !player.pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass()) ||
        VehicleByOccupant(player.pawn, nullptr) != nullptr) {
        return false;
    }
    if (!PermissionAllows(vehicle, player, world)) return false;

    vehicle.driver = static_cast<SDK::ABPCharacter_Demo_C*>(player.pawn);
    vehicle.driverController = player.controller;
    vehicle.driverCollisionWasEnabled = vehicle.driver->GetActorEnableCollision();
    vehicle.driverSteamId = native::SteamId(player);
    vehicle.driverName = native::PlayerName(player);
    if (vehicle.driverName.empty()) vehicle.driverName = "Player";
    vehicle.speedKmh = std::max(0.0f, vehicle.speedKmh);
    vehicle.lastCommandedForwardUe = vehicle.speedKmh * kUeUnitsPerSecondPerKmh;
    vehicle.lastDirectStepHeightUe = 0.0f;
    vehicle.brakeWasDown = false;
    vehicle.crouchWasDown = vehicle.driver->CharacterMovement &&
        (vehicle.driver->CharacterMovement->bWantsToCrouch || vehicle.driver->bIsCrouched);
    vehicle.emergencyBraking = false;
    vehicle.lastRemoteMoveRpcAt = 0.0;
    vehicle.lastRemoteRawAccel2D = 0.0f;
    vehicle.lastRemoteNormalizedAccel = 0.0f;
    vehicle.remoteMovePacketCount = 0;
    vehicle.suppressedClientTransformRpcCount = 0;
    vehicle.driverSeatRaised = false;
    vehicle.driverJumpPressedLatch = false;

    // Keep CharacterMovement alive so vanilla remote clients continue sending
    // their normal ServerMove* RPCs. For a REMOTE autonomous pawn, first clamp
    // owner-only movement speeds to input-transport speed; then use ONE ordinary
    // replicated attachment for seat following. There are no per-frame client
    // position/rotation correction RPCs, so mouse look remains entirely local.
    vehicle.driver->SetActorEnableCollision(false);
    if (!vehicle.driverController->IsLocalController()) {
        SetRemoteDriverInputTransportMode(vehicle, true);
    }
    SetDriverSeatTransform(vehicle);
    vehicle.driver->K2_AttachToActor(
        vehicle.truck, SDK::FName{},
        SDK::EAttachmentRule::KeepWorld,
        SDK::EAttachmentRule::KeepWorld,
        SDK::EAttachmentRule::KeepWorld,
        false);
    // Canonicalize the replicated attachment immediately. KeepWorld is used only
    // to avoid a one-frame snap during Attach; after that the seat is always the
    // authored truck-local transform and never a competing world-space pose.
    SetDriverSeatTransform(vehicle);
    vehicle.driver->ForceNetUpdate();
    vehicle.truck->ForceNetUpdate();

    if (!vehicle.driverController->IsLocalController()) {
        vehicle.lastRemoteMoveTimestamp = 0.0f;
        vehicle.lastRemoteMovementMode = vehicle.driver->ReplicatedMovementMode;
        vehicle.lastRemoteMoveTimestampValid = false;
        vehicle.lastRemoteTimestampAt = -100.0;
    }
    return true;
}


bool EnterPassenger(
    ManagedVehicle& vehicle,
    const native::PlayerHandle& player,
    SDK::UWorld* world) noexcept {
    if (!world || vehicle.passenger || !player.pawn || !player.controller ||
        !player.pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass()) ||
        VehicleByOccupant(player.pawn, nullptr) != nullptr) {
        return false;
    }

    vehicle.passenger = static_cast<SDK::ABPCharacter_Demo_C*>(player.pawn);
    vehicle.passengerController = player.controller;
    vehicle.passengerCollisionWasEnabled = vehicle.passenger->GetActorEnableCollision();
    vehicle.passengerSteamId = native::SteamId(player);
    vehicle.passengerName = native::PlayerName(player);
    if (vehicle.passengerName.empty()) vehicle.passengerName = "Player";
    vehicle.passengerSeatRaised = false;
    vehicle.passengerJumpPressedLatch = false;
    vehicle.passengerCrouchWasDown = vehicle.passenger->CharacterMovement &&
        (vehicle.passenger->CharacterMovement->bWantsToCrouch ||
         vehicle.passenger->bIsCrouched);

    // Passenger is a pure seat occupant. Keep its vanilla ServerMove transport
    // alive only for network protocol/jump detection; NEVER consume its axes for
    // throttle, brake or steering.
    vehicle.passenger->SetActorEnableCollision(false);
    if (!vehicle.passengerController->IsLocalController()) {
        SetRemotePassengerTransportMode(vehicle, true);
    }
    SetPassengerSeatTransform(vehicle);
    vehicle.passenger->K2_AttachToActor(
        vehicle.truck, SDK::FName{},
        SDK::EAttachmentRule::KeepWorld,
        SDK::EAttachmentRule::KeepWorld,
        SDK::EAttachmentRule::KeepWorld,
        false);
    SetPassengerSeatTransform(vehicle);
    vehicle.passenger->ForceNetUpdate();
    vehicle.truck->ForceNetUpdate();
    return true;
}

SDK::USkeletalMeshComponent* TruckVisualMesh(ManagedVehicle& vehicle) noexcept {
    if (vehicle.visualMesh) return vehicle.visualMesh;
    if (!vehicle.truck || !vehicle.truck->IsA(SDK::ASkeletalMeshActor::StaticClass())) {
        return nullptr;
    }
    auto* skeletalActor = static_cast<SDK::ASkeletalMeshActor*>(vehicle.truck);
    vehicle.visualMesh = skeletalActor->SkeletalMeshComponent;
    return vehicle.visualMesh;
}

SDK::FVector RotatedLocalVector(
    const SDK::FRotator& rotation,
    const SDK::FVector& local) noexcept {
    const SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        SDK::FVector{}, rotation, SDK::FVector{1.0f, 1.0f, 1.0f});
    return SDK::UKismetMathLibrary::TransformLocation(transform, local);
}

SDK::FVector ProxyWorldCenterFromTruck(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck) return {};
    const SDK::FRotator rotation = vehicle.truck->K2_GetActorRotation();
    const SDK::FVector origin = vehicle.truck->K2_GetActorLocation();
    const SDK::FVector offset = RotatedLocalVector(rotation, vehicle.physicsProxyLocalCenter);
    return SDK::FVector{origin.X + offset.X, origin.Y + offset.Y, origin.Z + offset.Z};
}

SDK::FVector TruckWorldOriginFromProxy(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.physicsProxy) {
        return vehicle.truck ? vehicle.truck->K2_GetActorLocation() : SDK::FVector{};
    }
    const SDK::FRotator rotation = vehicle.physicsProxy->K2_GetComponentRotation();
    const SDK::FVector center = vehicle.physicsProxy->K2_GetComponentLocation();
    const SDK::FVector offset = RotatedLocalVector(rotation, vehicle.physicsProxyLocalCenter);
    return SDK::FVector{center.X - offset.X, center.Y - offset.Y, center.Z - offset.Z};
}

bool CreatePhysicsProxy(ManagedVehicle& vehicle) noexcept {
    if (vehicle.physicsProxy) {
        vehicle.physicsBody = vehicle.physicsProxy;
        return true;
    }
    if (!vehicle.truck) return false;

    SDK::USkeletalMeshComponent* mesh = TruckVisualMesh(vehicle);
    if (mesh && mesh->SkeletalMesh) {
        const SDK::FBoxSphereBounds bounds = mesh->SkeletalMesh->GetBounds();
        const SDK::FVector scale = mesh->K2_GetComponentScale();
        const float sx = std::max(0.01f, std::fabs(scale.X));
        const float sy = std::max(0.01f, std::fabs(scale.Y));
        const float sz = std::max(0.01f, std::fabs(scale.Z));

        // Convert the actual mesh-bounds centre through the component transform,
        // then back into TRUCK local space. This matters because a cooked mesh
        // component is not guaranteed to have identity relative transform.
        const SDK::FVector meshCenterWorld = SDK::UKismetMathLibrary::TransformLocation(
            mesh->K2_GetComponentToWorld(), bounds.Origin);
        vehicle.physicsProxyLocalCenter = SDK::UKismetMathLibrary::InverseTransformLocation(
            vehicle.truck->GetTransform(), meshCenterWorld);

        const float fullHalfX = std::fabs(bounds.BoxExtent.X) * sx;
        const float fullHalfY = std::fabs(bounds.BoxExtent.Y) * sy;
        const float fullHalfZ = std::fabs(bounds.BoxExtent.Z) * sz;
        vehicle.physicsProxyExtent = SDK::FVector{
            Clamp(fullHalfX * 0.90f, 190.0f, 360.0f),
            Clamp(fullHalfY * 0.84f, 78.0f, 145.0f),
            Clamp(fullHalfZ * 0.68f, 62.0f, 118.0f)};

        // Shrink the roof/body volume but KEEP the physical bottom at the same
        // world height as the authored mesh bounds. This avoids floating above
        // ramps while preventing the cab roof/decorative geometry from snagging.
        const float removedHalfHeight = std::max(
            0.0f, fullHalfZ - vehicle.physicsProxyExtent.Z);
        vehicle.physicsProxyLocalCenter.Z -= removedHalfHeight;
        vehicle.physicsProxyLocalCenter.Z += 2.0f; // 2 UE skin above exact mesh bottom
    }

    SDK::FTransform identity{};
    identity.Rotation.W = 1.0f;
    identity.Scale3D = SDK::FVector{1.0f, 1.0f, 1.0f};
    SDK::UActorComponent* component = vehicle.truck->AddComponentByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UBoxComponent::StaticClass()),
        true, identity, false);
    if (!component || !component->IsA(SDK::UBoxComponent::StaticClass())) {
        return false;
    }

    vehicle.physicsProxy = static_cast<SDK::UBoxComponent*>(component);
    vehicle.physicsBody = vehicle.physicsProxy;
    vehicle.physicsProxy->SetBoxExtent(vehicle.physicsProxyExtent, false);

    SDK::FHitResult ignored{};
    vehicle.physicsProxy->K2_SetWorldLocationAndRotation(
        ProxyWorldCenterFromTruck(vehicle), vehicle.truck->K2_GetActorRotation(),
        false, &ignored, true);
    return true;
}

SDK::UPrimitiveComponent* TruckPhysicsBody(ManagedVehicle& vehicle) noexcept {
    if (vehicle.physicsBody) return vehicle.physicsBody;
    return CreatePhysicsProxy(vehicle) ? vehicle.physicsBody : nullptr;
}

void SyncPhysicsProxyFromTruck(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck || !vehicle.physicsProxy) return;
    SDK::FHitResult ignored{};
    vehicle.physicsProxy->K2_SetWorldLocationAndRotation(
        ProxyWorldCenterFromTruck(vehicle), vehicle.truck->K2_GetActorRotation(),
        false, &ignored, true);
}

bool EnforceAlwaysReplicatedActor(
    SDK::AActor* actor,
    bool replicateMovement,
    float netUpdateFrequency,
    float netPriority) noexcept {
    if (!actor) return false;

    bool repaired = false;

    // These Blueprint assets were not authored as SEMOD network actors. Do not
    // trust a one-time SetReplicates() at spawn: construction scripts, stock
    // Blueprint logic, dormancy and tear-off can all leave a later client with no
    // usable actor channel. Managed vehicle actors therefore keep this as a
    // runtime invariant for their whole lifetime.
    // Clear one-shot/terminal network modes BEFORE enabling replication. This is
    // important for Blueprint classes whose CDO was never designed as a dynamic
    // replicated vehicle: the first network registration must already be persistent.
    if (actor->bNetTemporary) {
        actor->bNetTemporary = false;
        repaired = true;
    }
    // Runtime-spawned managed trucks/buttons must never be treated as map-startup
    // actors. BP_AlmondTruck_2 was authored for a level, so explicitly clear the
    // startup bit both before FinishSpawning and for the lifetime invariant.
    if (actor->bNetStartup) {
        actor->bNetStartup = false;
        repaired = true;
    }
    if (actor->bTearOff) {
        actor->bTearOff = false;
        repaired = true;
    }
    if (!actor->bReplicates) {
        actor->SetReplicates(true);
        repaired = true;
    }
    // Enforce this as an EXACT transport choice. Managed trucks that use the
    // authored SmoothSync interpolator must keep UE ReplicatedMovement OFF,
    // otherwise vanilla clients receive two independent transform writers.
    // Buttons and the fallback truck path still request ReplicatedMovement ON.
    if (actor->bReplicateMovement != replicateMovement) {
        actor->SetReplicateMovement(replicateMovement);
        repaired = true;
    }
    if (!actor->bAlwaysRelevant) {
        actor->bAlwaysRelevant = true;
        repaired = true;
    }
    if (actor->bOnlyRelevantToOwner) {
        actor->bOnlyRelevantToOwner = false;
        repaired = true;
    }
    if (actor->bNetUseOwnerRelevancy) {
        actor->bNetUseOwnerRelevancy = false;
        repaired = true;
    }
    if (!actor->bNetLoadOnClient) {
        actor->bNetLoadOnClient = true;
        repaired = true;
    }
    if (actor->NetDormancy != SDK::ENetDormancy::DORM_Never) {
        actor->SetNetDormancy(SDK::ENetDormancy::DORM_Never);
        actor->FlushNetDormancy();
        repaired = true;
    }

    // Keep relevance independent of distance and prevent adaptive throttling from
    // reducing a moving managed vehicle to an unusably low publication rate.
    constexpr float kManagedVehicleCullDistanceSquared = 1.0e12f;
    if (actor->NetCullDistanceSquared < kManagedVehicleCullDistanceSquared) {
        actor->NetCullDistanceSquared = kManagedVehicleCullDistanceSquared;
        repaired = true;
    }
    if (actor->NetUpdateFrequency != netUpdateFrequency) {
        actor->NetUpdateFrequency = netUpdateFrequency;
        repaired = true;
    }
    if (actor->MinNetUpdateFrequency != netUpdateFrequency) {
        actor->MinNetUpdateFrequency = netUpdateFrequency;
        repaired = true;
    }
    if (actor->NetPriority != netPriority) {
        actor->NetPriority = netPriority;
        repaired = true;
    }

    if (repaired) actor->ForceNetUpdate();
    return repaired;
}

void ConfigureVehicleNetworkSync(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck) return;

    // Vanilla clients do not run SEMOD code. A plain replicated AActor therefore
    // receives discrete transform snapshots and has no CharacterMovement-style
    // presentation smoothing. That is especially visible during yaw changes:
    // straight-line motion can look acceptable while rotation advances in small
    // network steps and the attached first-person camera exposes every step.
    //
    // BP_AlmondTruck_2 already contains the stock SmoothSync component whose
    // purpose is exactly to buffer/interpolate those snapshots. Use it correctly
    // as the ONE pose transport when available: actor replication stays enabled
    // for existence/properties, while UE ReplicatedMovement is disabled. If the
    // authored component cannot be resolved, fall back to ordinary RepMovement.
    SDK::UObject* smoothObject = nullptr;
    bool found = native::GetObjectProperty(vehicle.truck, "SmoothSync", &smoothObject);
    if ((!found || !smoothObject) &&
        native::GetObjectProperty(vehicle.truck, "SmoothSync_GEN_VARIABLE", &smoothObject)) {
        found = smoothObject != nullptr;
    }

    vehicle.clientSmoothSync = nullptr;
    vehicle.clientSmoothSyncActive = false;

    if (found && smoothObject && smoothObject->IsA(SDK::USmoothSync::StaticClass())) {
        vehicle.clientSmoothSync = static_cast<SDK::USmoothSync*>(smoothObject);
        vehicle.clientSmoothSyncActive = true;

        // Keep the actor channel permanent/relevant, but do NOT publish movement
        // through FRepMovement. Smooth Sync's own documentation explicitly
        // requires Replicate Movement to be unchecked because it replaces it.
        (void)EnforceAlwaysReplicatedActor(vehicle.truck, false, 60.0f, 4.0f);

        // Only sender-side cadence/thresholds are changed. Do not change sync
        // modes or compression flags here: those must remain identical to the
        // vanilla client's authored component settings for packet decoding.
        vehicle.clientSmoothSync->SetIsReplicated(true);
        vehicle.clientSmoothSync->SetComponentTickEnabled(true);
        vehicle.clientSmoothSync->sendRate = 60.0f;
        vehicle.clientSmoothSync->sendPositionThreshold = 0.10f;
        vehicle.clientSmoothSync->sendRotationThreshold = 0.01f;
        vehicle.clientSmoothSync->sendVelocityThreshold = 0.10f;
        vehicle.clientSmoothSync->sendAngularVelocityThreshold = 0.01f;

        // These calls are local component control, not transform multicasts. The
        // component's ordinary UNRELIABLE ServerSendsTransformToEveryone stream
        // is allowed below and performs the interpolation on vanilla clients.
        {
            ScopedVehicleInternalCall internalCall;
            vehicle.clientSmoothSync->clearBuffer();
            vehicle.clientSmoothSync->enableSmoothSync(true);
            vehicle.clientSmoothSync->forceStateSendNextFrame();
        }
    } else {
        // Safety fallback for a modified/missing truck asset. This is not as
        // visually smooth in turns, but remains authoritative and client-visible.
        (void)EnforceAlwaysReplicatedActor(vehicle.truck, true, 60.0f, 4.0f);
    }

    vehicle.lastNetworkForceAt = -100.0;
    vehicle.lastReplicationInvariantAt = -100.0;
    vehicle.replicationInvariantRepairCount = 0;
    vehicle.truck->ForceNetUpdate();
}

void MaintainVehicleReplicationInvariant(
    ManagedVehicle& vehicle,
    double nowSeconds) noexcept {
    if (!vehicle.truck) return;

    // Parked vehicles run the shared maintenance lane at 10 Hz; active vehicles
    // can tick much faster. 100 ms is therefore the common self-heal cadence and
    // guarantees that replication remains enabled for the complete lifetime of
    // the truck instead of only immediately after spawn.
    constexpr double kReplicationInvariantInterval = 0.10;
    if (vehicle.lastReplicationInvariantAt >= 0.0 &&
        nowSeconds - vehicle.lastReplicationInvariantAt < kReplicationInvariantInterval) {
        return;
    }
    vehicle.lastReplicationInvariantAt = nowSeconds;

    const bool useSmoothPoseTransport =
        vehicle.clientSmoothSyncActive && vehicle.clientSmoothSync;
    bool repaired = EnforceAlwaysReplicatedActor(
        vehicle.truck, !useSmoothPoseTransport, 60.0f, 4.0f);
    if (vehicle.truck->bHidden) {
        vehicle.truck->SetActorHiddenInGame(false);
        repaired = true;
    }
    if (vehicle.truck->InitialLifeSpan != 0.0f) {
        vehicle.truck->SetLifeSpan(0.0f);
        repaired = true;
    }
    if (vehicle.truck->bAutoDestroyWhenFinished) {
        vehicle.truck->bAutoDestroyWhenFinished = false;
        repaired = true;
    }
    // The stock truck is spline/timeline driven. Keep its server Tick disabled
    // for the complete managed lifetime; SEMOD physics is the only authority.
    if (vehicle.truck->IsActorTickEnabled()) {
        vehicle.truck->SetActorTickEnabled(false);
        repaired = true;
    }
    // Do not repeatedly call enableSmoothSync() here. Reinitializing an
    // interpolator every maintenance tick destroys its state buffer and causes
    // exactly the turn hitching we are trying to remove. Stock attempts to
    // disable the managed component are blocked in OnProcessEvent instead.
    for (SDK::AActor* button : {
             vehicle.driverButtonA, vehicle.driverButtonB, vehicle.doorButton}) {
        // Buttons must also exist on every vanilla client, otherwise interaction
        // can randomly disappear even while the truck mesh itself is visible.
        repaired = EnforceAlwaysReplicatedActor(button, true, 30.0f, 3.0f) || repaired;
    }
    if (repaired) ++vehicle.replicationInvariantRepairCount;
}

void PushVehicleNetworkSync(
    ManagedVehicle& vehicle,
    double nowSeconds,
    bool forceImmediate = false) noexcept {
    if (!vehicle.truck) return;

    // Mirror the real PhysX velocity onto the visual root so UE's
    // GatherCurrentMovement() can publish a useful LinearVelocity along with the
    // absolute transform. This does not alter the physics proxy or propulsion.
    if (vehicle.truck->RootComponent && vehicle.physicsBody) {
        vehicle.truck->RootComponent->ComponentVelocity =
            vehicle.physicsBody->GetPhysicsLinearVelocity(SDK::FName{});
    }

    // Keep the actor channel/property state hot at up to 60 Hz while active.
    // When SmoothSync owns the pose this does NOT send FRepMovement because
    // bReplicateMovement is false; the component independently emits its normal
    // unreliable transform state stream for client interpolation.
    constexpr double kForceNetInterval = 1.0 / 60.0;
    if (forceImmediate || vehicle.lastNetworkForceAt < 0.0 ||
        nowSeconds - vehicle.lastNetworkForceAt >= kForceNetInterval) {
        vehicle.truck->ForceNetUpdate();
        vehicle.lastNetworkForceAt = nowSeconds;
    }

    // IMPORTANT: no Reliable teleport/hard-correction multicast is ever used.
    // If the authored SmoothSync component exists, its ordinary UNRELIABLE state
    // stream is the sole movement transport and interpolates on vanilla clients.
    // Otherwise FRepMovement is the sole fallback. The two lanes are never on at
    // the same time, so smooth turning does not reintroduce the old transform race.

}

void SyncTruckFromPhysicsProxy(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck || !vehicle.physicsProxy) return;
    const SDK::FRotator rotation = vehicle.physicsProxy->K2_GetComponentRotation();
    const SDK::FVector origin = TruckWorldOriginFromProxy(vehicle);
    SDK::FHitResult ignored{};
    // Never sweep the visual actor here: PhysX already solved the collision on
    // the proxy. A second Actor sweep would fight the solver on ramps/Landscape.
    vehicle.truck->K2_SetActorLocationAndRotation(origin, rotation, false, &ignored, true);
    PushVehicleNetworkSync(vehicle, NowSeconds());
}

void MakeAuthoredTruckGeometryQueryOnly(ManagedVehicle& vehicle) noexcept {
    if (!vehicle.truck) return;
    const auto components = vehicle.truck->K2_GetComponentsByClass(
        SDK::TSubclassOf<SDK::UActorComponent>(SDK::UPrimitiveComponent::StaticClass()));
    for (SDK::UActorComponent* component : components) {
        if (!component || !component->IsA(SDK::UPrimitiveComponent::StaticClass())) continue;
        auto* primitive = static_cast<SDK::UPrimitiveComponent*>(component);
        if (primitive == vehicle.physicsBody) continue;
        // Preserve all authored query/overlap behaviour (rear-door passenger
        // interaction, interior Box, traces), but remove physical contact so no
        // component on the same truck can push the hidden rigid chassis upward.
        primitive->SetSimulatePhysics(false);
        primitive->SetCollisionEnabled(SDK::ECollisionEnabled::QueryOnly);
    }
}

void ConfigureVehicleCollision(ManagedVehicle& vehicle) noexcept {
    if (vehicle.physicsConfigured) return;
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (!body) return;

    MakeAuthoredTruckGeometryQueryOnly(vehicle);

    body->SetMobility(SDK::EComponentMobility::Movable);
    // The hidden chassis must exist in the PHYSICS scene but must never exist
    // in gameplay scene queries.  QueryAndPhysics made the invisible box win
    // the player's Interactable trace before the two cab buttons.
    body->SetCollisionProfileName(FNameFromUtf8Drive("BlockAllDynamic"), true);
    body->SetCollisionEnabled(SDK::ECollisionEnabled::PhysicsOnly);

    // Use Pawn as the proxy object type intentionally. Any surface on which an
    // unmodified BPCharacter_Demo can stand must block Pawn, so this gives us a
    // map-independent support contract without naming Landscape or any actor.
    body->SetCollisionObjectType(SDK::ECollisionChannel::ECC_Pawn);
    body->SetCollisionResponseToAllChannels(SDK::ECollisionResponse::ECR_Block);
    body->SetCollisionResponseToChannel(
        SDK::ECollisionChannel::ECC_Pawn, SDK::ECollisionResponse::ECR_Ignore);
    body->SetCollisionResponseToChannel(
        SDK::ECollisionChannel::ECC_Camera, SDK::ECollisionResponse::ECR_Ignore);
    body->SetNotifyRigidBodyCollision(false);
    body->SetGenerateOverlapEvents(false);
    body->SetEnableGravity(true);
    body->SetUseCCD(true, SDK::FName{});
    body->SetAllUseCCD(true);

    // Heavy chassis, high solver iterations and bounded depenetration make a
    // spawned/teleported truck settle instead of being catapulted by an initial
    // overlap. No artificial upward force is ever applied by SEMOD.
    body->SetMassOverrideInKg(SDK::FName{}, kPhysicsMassKg, true);
    body->BodyInstance.PositionSolverIterationCount = 16;
    body->BodyInstance.VelocitySolverIterationCount = 8;
    body->BodyInstance.bOverrideMaxDepenetrationVelocity = true;
    body->BodyInstance.MaxDepenetrationVelocity = kMaximumDepenetrationVelocity;

    if (!vehicle.physicsMaterial) {
        SDK::UObject* materialObject = SDK::UGameplayStatics::SpawnObject(
            SDK::TSubclassOf<SDK::UObject>(SDK::UPhysicalMaterial::StaticClass()),
            vehicle.truck);
        if (materialObject && materialObject->IsA(SDK::UPhysicalMaterial::StaticClass())) {
            vehicle.physicsMaterial = static_cast<SDK::UPhysicalMaterial*>(materialObject);
            vehicle.physicsMaterial->Friction = vehicle.physicsFriction;
            vehicle.physicsMaterial->StaticFriction =
                vehicle.physicsFriction * kPhysicsStaticToDynamicFrictionRatio;
            vehicle.physicsMaterial->FrictionCombineMode = SDK::EFrictionCombineMode::Min;
            vehicle.physicsMaterial->bOverrideFrictionCombineMode = true;
            vehicle.physicsMaterial->Restitution = 0.0f;
            vehicle.physicsMaterial->RestitutionCombineMode = SDK::EFrictionCombineMode::Min;
            vehicle.physicsMaterial->bOverrideRestitutionCombineMode = true;
            body->SetPhysMaterialOverride(vehicle.physicsMaterial);
        }
    }

    body->SetLinearDamping(kPhysicsLinearDamping);
    body->SetAngularDamping(kPhysicsAngularDamping);
    body->SetCenterOfMass(
        SDK::FVector{-20.0f, 0.0f, -vehicle.physicsProxyExtent.Z * 0.58f},
        SDK::FName{});
    body->SetPhysicsMaxAngularVelocityInDegrees(120.0f, false, SDK::FName{});
    vehicle.physicsConfigured = true;
}

bool EnsureRigidBodySimulation(ManagedVehicle& vehicle) noexcept {
    ConfigureVehicleCollision(vehicle);
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (!body) return false;

    if (body->IsSimulatingPhysics(SDK::FName{})) {
        vehicle.rigidBodyActive = true;
        return true;
    }

    SyncPhysicsProxyFromTruck(vehicle);
    body->SetSimulatePhysics(true);
    // Eliminate any stale velocity inherited from component creation/teleport;
    // gravity starts naturally on the engine's next physics step.
    body->SetPhysicsLinearVelocity(SDK::FVector{}, false, SDK::FName{});
    body->SetPhysicsAngularVelocityInDegrees(SDK::FVector{}, false, SDK::FName{});
    body->WakeAllRigidBodies();
    vehicle.rigidBodyActive = body->IsSimulatingPhysics(SDK::FName{});
    if (!vehicle.rigidBodyActive && !vehicle.rigidBodyUnavailableLogged) {
        vehicle.rigidBodyUnavailableLogged = true;
        LogWarning(
            "[DriveVehicle] rigid UBox physics chassis could not simulate; "
            "vehicle physics is disabled instead of falling back to fake terrain sampling.\n");
    }
    return vehicle.rigidBodyActive;
}

void ParkVehiclePhysics(ManagedVehicle& vehicle) noexcept {
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (!body) return;
    if (body->IsSimulatingPhysics(SDK::FName{})) {
        SyncTruckFromPhysicsProxy(vehicle);
        body->SetPhysicsLinearVelocity(SDK::FVector{}, false, SDK::FName{});
        body->SetPhysicsAngularVelocityInDegrees(SDK::FVector{}, false, SDK::FName{});
        body->PutRigidBodyToSleep(SDK::FName{});
        body->SetSimulatePhysics(false);
    }
    SyncPhysicsProxyFromTruck(vehicle);
    vehicle.rigidBodyActive = false;
}

float NormalizeDegrees(float degrees) noexcept {
    while (degrees > 180.0f) degrees -= 360.0f;
    while (degrees < -180.0f) degrees += 360.0f;
    return degrees;
}

float RigidForwardSpeedKmh(ManagedVehicle& vehicle) noexcept {
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (!body) return vehicle.speedKmh;
    const SDK::FVector velocity = body->GetPhysicsLinearVelocity(SDK::FName{});
    // Despite the historical helper name, vehicle speed is real horizontal
    // ground-speed magnitude. A 3D body-forward dot product changes when the
    // truck yaws/pitches/rolls and can report a fake acceleration with unchanged
    // kinetic velocity.
    return VectorLength2D(velocity) / kUeUnitsPerSecondPerKmh;
}

void RefreshPhysicalSpeed(ManagedVehicle& vehicle) noexcept {
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (body && body->IsSimulatingPhysics(SDK::FName{})) {
        vehicle.rigidBodyActive = true;
        vehicle.speedKmh = RigidForwardSpeedKmh(vehicle);
    }
}

void DecodeRemoteAccelerationAxes(
    ManagedVehicle& vehicle,
    const SDK::FVector& accelerationWorld,
    float inputYaw,
    float maxAcceleration,
    float* forwardAxis,
    float* rightAxis) noexcept {
    if (!forwardAxis || !rightAxis) return;
    *forwardAxis = 0.0f;
    *rightAxis = 0.0f;

    const float planarLength = std::sqrt(
        accelerationWorld.X * accelerationWorld.X +
        accelerationWorld.Y * accelerationWorld.Y);
    vehicle.lastRemoteRawAccel2D = planarLength;
    if (planarLength <= 0.05f) {
        vehicle.lastRemoteNormalizedAccel = 0.0f;
        return;
    }

    const SDK::FRotator inputRotation{0.0f, inputYaw, 0.0f};
    const SDK::FVector inputForward =
        SDK::UKismetMathLibrary::GetForwardVector(inputRotation);
    const SDK::FVector inputRight =
        SDK::UKismetMathLibrary::GetRightVector(inputRotation);

    // Direction is much more trustworthy than magnitude for the remote input
    // transport. CharacterMovement may clamp the autonomous pawn to the tiny
    // 1 uu/s seat-transport speed, and different ServerMove variants/packed
    // decoding can expose a very small acceleration magnitude even while W/A/S/D
    // is physically held. Normalize the direction first, then preserve analog
    // magnitude when it is healthy; if it is implausibly tiny but non-zero,
    // promote it to full digital intent instead of producing a 0.x km/h truck.
    const SDK::FVector direction{
        accelerationWorld.X / planarLength,
        accelerationWorld.Y / planarLength,
        0.0f};
    const float forwardDirection = Clamp(Dot2D(direction, inputForward), -1.0f, 1.0f);
    const float rightDirection = Clamp(Dot2D(direction, inputRight), -1.0f, 1.0f);
    const float safeMaxAcceleration = std::max(1.0f, maxAcceleration);
    const float rawMagnitude = Clamp(planarLength / safeMaxAcceleration, 0.0f, 1.0f);
    // The current vehicle control is digital W/A/S/D. NetQuantize/packed-move
    // variants occasionally expose an acceleration magnitude far below the
    // client's actual held-key intent even though the direction is correct. A
    // sub-65% non-zero sample therefore means "digital key held", not a 0.2
    // throttle. Healthy full-size samples preserve their measured magnitude.
    const float effectiveMagnitude =
        (rawMagnitude > 0.0f && rawMagnitude < 0.65f) ? 1.0f : rawMagnitude;
    vehicle.lastRemoteNormalizedAccel = effectiveMagnitude;

    // For a keyboard diagonal, both direction components are about 0.707. Keep
    // that natural ratio. The propulsion code already accepts simultaneous
    // throttle+steering and does not need artificial component saturation.
    *forwardAxis = Clamp(forwardDirection * effectiveMagnitude, -1.0f, 1.0f);
    *rightAxis = Clamp(rightDirection * effectiveMagnitude, -1.0f, 1.0f);
}

void CaptureDriverInput(ManagedVehicle& vehicle, double nowSeconds) noexcept {
    if (!vehicle.driver || !vehicle.driverController) {
        vehicle.throttleAxis = 0.0f;
        vehicle.brakeAxis = 0.0f;
        vehicle.steerAxis = 0.0f;
        return;
    }

    float forwardAxis = 0.0f;
    float rightAxis = 0.0f;

    if (vehicle.driverController->IsLocalController()) {
        // Do not infer host WASD from CharacterMovement.Acceleration. The pawn
        // is attached/seat-locked while driving, and CharacterMovement is free
        // to consume or zero that acceleration. BPCharacter_Demo's generated
        // axis-event UFunctions carry the exact independent key axes each frame.
        const bool forwardFresh = nowSeconds - vehicle.lastLocalForwardAxisAt <= 0.20;
        const bool rightFresh = nowSeconds - vehicle.lastLocalRightAxisAt <= 0.20;
        if (forwardFresh) forwardAxis = vehicle.localForwardAxis;
        if (rightFresh) rightAxis = vehicle.localRightAxis;

        // Fallback only covers the first frame after entering before the next
        // Blueprint axis event arrives. It is not the primary driving source.
        if (!forwardFresh) {
            forwardAxis = Clamp(vehicle.driver->GetInputAxisValue(
                FNameFromUtf8Drive("MoveForward")), -1.0f, 1.0f);
        }
        if (!rightFresh) {
            rightAxis = Clamp(vehicle.driver->GetInputAxisValue(
                FNameFromUtf8Drive("MoveRight")), -1.0f, 1.0f);
        }
    } else if (nowSeconds - vehicle.lastRpcInputAt <= 0.50) {
        // Remote vanilla client. Use the client-view yaw carried by ServerMove
        // when available and decode intent from acceleration DIRECTION first.
        // A 500 ms freshness window tolerates packet combination/jitter without
        // creating false 0 km/h gaps; a zero-acceleration release packet still
        // clears the axes immediately because it updates lastRpcInputAt.
        float inputYaw = vehicle.driverController->GetControlRotation().Yaw;
        if (vehicle.lastRpcViewYawValid) inputYaw = vehicle.lastRpcViewYaw;
        SDK::UCharacterMovementComponent* movement = vehicle.driver->CharacterMovement;
        const float maxAcceleration = movement
            ? movement->GetMaxAcceleration() : 2048.0f;
        DecodeRemoteAccelerationAxes(
            vehicle, vehicle.lastRpcAccelerationWorld, inputYaw, maxAcceleration,
            &forwardAxis, &rightAxis);
    } else {
        // ServerMovePacked has opaque bits in the generated SDK. After UE has
        // decoded it, the post-ProcessEvent hook samples authoritative movement
        // acceleration. Controller rotation is now the decoded view fallback.
        if (SDK::UCharacterMovementComponent* movement = vehicle.driver->CharacterMovement) {
            const SDK::FVector acceleration = movement->GetCurrentAcceleration();
            const float maxAcceleration = std::max(1.0f, movement->GetMaxAcceleration());
            SDK::FRotator control = vehicle.driverController->GetControlRotation();
            control.Pitch = 0.0f;
            control.Roll = 0.0f;
            DecodeRemoteAccelerationAxes(
                vehicle, acceleration, control.Yaw, maxAcceleration,
                &forwardAxis, &rightAxis);
        }
    }

    if (std::fabs(forwardAxis) < kInputDeadZone) forwardAxis = 0.0f;
    if (std::fabs(rightAxis) < kInputDeadZone) rightAxis = 0.0f;
    vehicle.throttleAxis = std::max(0.0f, forwardAxis);
    vehicle.brakeAxis = std::max(0.0f, -forwardAxis);
    vehicle.steerAxis = rightAxis;

    const bool brakeDown = vehicle.brakeAxis > 0.20f;
    if (brakeDown && !vehicle.brakeWasDown) {
        if (nowSeconds - vehicle.lastBrakePressAt <= kEmergencyDoubleTapWindow) {
            vehicle.emergencyBraking = true;
            vehicle.emergencyStartSpeedKmh = vehicle.speedKmh;
            vehicle.emergencyElapsed = 0.0f;
        }
        vehicle.lastBrakePressAt = nowSeconds;
    }
    vehicle.brakeWasDown = brakeDown;
}

SDK::FVector FindSafeExit(
    SDK::UWorld* world,
    ManagedVehicle& vehicle,
    SeatRole role) noexcept {
    static constexpr std::array<SDK::FVector, 6> kExitCandidates{{
        {70.0f, 185.0f, 120.0f},
        {70.0f, -185.0f, 120.0f},
        {-90.0f, 185.0f, 120.0f},
        {-90.0f, -185.0f, 120.0f},
        {245.0f, 0.0f, 120.0f},
        {-345.0f, 0.0f, 120.0f},
    }};
    SDK::FVector best = TransformLocalPoint(vehicle.truck, kExitCandidates[0]);
    float bestDistance = std::numeric_limits<float>::max();
    const SDK::FVector seat = TransformLocalPoint(vehicle.truck, SeatLocal(vehicle, role));
    for (const auto& local : kExitCandidates) {
        const SDK::FVector worldCandidate = TransformLocalPoint(vehicle.truck, local);
        SDK::FVector start{worldCandidate.X, worldCandidate.Y, worldCandidate.Z + 120.0f};
        SDK::FVector end{worldCandidate.X, worldCandidate.Y, worldCandidate.Z - 260.0f};
        SDK::TArray<SDK::AActor*> ignored;
        ignored.Add(vehicle.truck);
        if (vehicle.driver) ignored.Add(vehicle.driver);
        if (vehicle.passenger) ignored.Add(vehicle.passenger);
        SDK::FHitResult hit{};
        if (!SDK::UKismetSystemLibrary::LineTraceSingleByProfile(
                world, start, end, FNameFromUtf8Drive("BlockAll"),
                false, ignored, SDK::EDrawDebugTrace::None, &hit,
                true, SDK::FLinearColor{}, SDK::FLinearColor{}, 0.0f) ||
            !hit.bBlockingHit) {
            continue;
        }
        SDK::FVector candidate{
            worldCandidate.X, worldCandidate.Y, hit.ImpactPoint.Z + 96.0f};
        const float distance = Distance(candidate, seat);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = candidate;
        }
    }
    return best;
}

bool IsRemoteVanillaDriver(const ManagedVehicle& vehicle) noexcept {
    return vehicle.driver && vehicle.driverController &&
        !vehicle.driverController->IsLocalController();
}

bool IsRemoteVanillaPassenger(const ManagedVehicle& vehicle) noexcept {
    return vehicle.passenger && vehicle.passengerController &&
        !vehicle.passengerController->IsLocalController();
}

bool IsRemoteVanillaOccupant(
    ManagedVehicle& vehicle,
    SeatRole role) noexcept {
    return role == SeatRole::Driver
        ? IsRemoteVanillaDriver(vehicle)
        : IsRemoteVanillaPassenger(vehicle);
}

void ExitDriver(
    SDK::UWorld* world,
    ManagedVehicle& vehicle) noexcept {
    if (!vehicle.driver) return;
    StopEngineIfNeeded(vehicle);
    SDK::ABPCharacter_Demo_C* driver = vehicle.driver;
    const SDK::FRotator truckRotation = vehicle.truck
        ? vehicle.truck->K2_GetActorRotation() : SDK::FRotator{};
    const SDK::FVector exit = vehicle.truck
        ? FindSafeExit(world, vehicle, SeatRole::Driver) : driver->K2_GetActorLocation();
    // Restore the remote owner's normal CharacterMovement limits BEFORE
    // detaching. The replicated attachment has been the only seat-follow lane,
    // so there is no stale independently predicted world position to correct.
    // In particular, do not call ClientSetLocation here: even a one-shot version
    // carries a rotation and can visibly snap the local camera on dismount.
    SetRemoteDriverInputTransportMode(vehicle, false);
    driver->K2_DetachFromActor(
        SDK::EDetachmentRule::KeepWorld,
        SDK::EDetachmentRule::KeepWorld,
        SDK::EDetachmentRule::KeepWorld);
    driver->SetActorEnableCollision(vehicle.driverCollisionWasEnabled);
    {
        // The driving guard blocks unsolicited ClientSetLocation/Rotation RPCs,
        // but this authoritative dismount teleport is intentional and must be
        // allowed to reach the owning vanilla client.
        ScopedVehicleInternalCall allowDismountClientTransform;
        (void)driver->K2_TeleportTo(exit, truckRotation);
    }
    driver->ForceNetUpdate();
    if (vehicle.truck) vehicle.truck->ForceNetUpdate();
    vehicle.driver = nullptr;
    vehicle.driverController = nullptr;
    vehicle.driverSteamId.clear();
    vehicle.driverName.clear();
    vehicle.throttleAxis = 0.0f;
    vehicle.brakeAxis = 0.0f;
    vehicle.steerAxis = 0.0f;
    vehicle.localForwardAxis = 0.0f;
    vehicle.localRightAxis = 0.0f;
    vehicle.lastLocalForwardAxisAt = -100.0;
    vehicle.lastLocalRightAxisAt = -100.0;
    vehicle.lastRpcViewYawValid = false;
    vehicle.lastRemoteMoveTimestamp = 0.0f;
    vehicle.lastRemoteMoveTimestampValid = false;
    vehicle.lastRemoteTimestampAt = -100.0;
    vehicle.brakeWasDown = false;
    vehicle.crouchWasDown = false;
    vehicle.driverSeatRaised = false;
    vehicle.driverJumpPressedLatch = false;
    vehicle.emergencyBraking = false;
    vehicle.speedKmh = 0.0f;
    vehicle.lastCommandedForwardUe = 0.0f;
    vehicle.lastDirectStepHeightUe = 0.0f;
    ParkVehiclePhysics(vehicle);
}

float Dot3D(const SDK::FVector& a, const SDK::FVector& b) noexcept {
    return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
}

bool VeryLowObstacleTrace(
    const ManagedVehicle& vehicle,
    const SDK::FVector& start,
    const SDK::FVector& end,
    SDK::FHitResult* hit) noexcept {
    if (!vehicle.truck || !hit) return false;

    SDK::TArray<SDK::AActor*> ignored;
    ignored.Add(vehicle.truck);
    if (vehicle.driver) ignored.Add(vehicle.driver);
    if (vehicle.passenger) ignored.Add(vehicle.passenger);
    if (vehicle.driverButtonA) ignored.Add(vehicle.driverButtonA);
    if (vehicle.driverButtonB) ignored.Add(vehicle.driverButtonB);
    if (vehicle.doorButton) ignored.Add(vehicle.doorButton);

    *hit = SDK::FHitResult{};
    // Query with the Pawn collision profile because the authoritative chassis is
    // ECC_Pawn. Therefore this sees the same generic scene geometry that would
    // physically stop the chassis, without targeting Landscape or any Actor class.
    return SDK::UKismetSystemLibrary::LineTraceSingleByProfile(
        vehicle.truck, start, end, FNameFromUtf8Drive("Pawn"),
        false, ignored, SDK::EDrawDebugTrace::None, hit,
        true, SDK::FLinearColor{}, SDK::FLinearColor{}, 0.0f) && hit->bBlockingHit;
}

float EvaluateDirectLowObstacleHeight(
    ManagedVehicle& vehicle,
    const SDK::FVector& center,
    const SDK::FVector& forward,
    const SDK::FVector& right,
    const SDK::FVector& up,
    float desiredForwardUe,
    float dt) noexcept {
    vehicle.veryLowStepProbeCooldown = std::max(
        0.0f, vehicle.veryLowStepProbeCooldown - dt);

    if (vehicle.throttleAxis <= kInputDeadZone ||
        vehicle.brakeAxis > kInputDeadZone || desiredForwardUe <= 8.0f) {
        return 0.0f;
    }
    // No post-step event cooldown: two separate sub-120 obstacles placed close
    // together must BOTH be crossed without losing speed. Only the short probe
    // cadence limiter remains to bound trace cost.
    if (vehicle.veryLowStepProbeCooldown > 0.0f) {
        return 0.0f;
    }
    vehicle.veryLowStepProbeCooldown = 1.0f / kDirectStepProbeRateHz;

    const float speedKmh = desiredForwardUe / kUeUnitsPerSecondPerKmh;
    // Probe far enough ahead that even a high-speed 100 Hz drive tick can step
    // before PhysX resolves the vertical face and steals longitudinal momentum.
    const float probeAhead = Clamp(90.0f + speedKmh * 2.4f, 110.0f, 900.0f);

    // This is the exact height datum requested by the user: the current PHYSICS
    // CHASSIS BOTTOM plane, not the actor origin and not 78% of half-height.
    const SDK::FVector chassisBottomCenter{
        center.X - up.X * vehicle.physicsProxyExtent.Z,
        center.Y - up.Y * vehicle.physicsProxyExtent.Z,
        center.Z - up.Z * vehicle.physicsProxyExtent.Z};
    const float frontOffset = vehicle.physicsProxyExtent.X * 0.94f;
    const SDK::FVector frontBottomCenter{
        chassisBottomCenter.X + forward.X * frontOffset,
        chassisBottomCenter.Y + forward.Y * frontOffset,
        chassisBottomCenter.Z + forward.Z * frontOffset};

    // Cover almost the whole chassis width. If any lane encounters a sub-120 uu
    // vertical obstacle, all sampled top points in the crossing corridor must
    // remain strictly below 120 uu before direct crossing is allowed.
    const float laneOffset = vehicle.physicsProxyExtent.Y * 0.72f;
    const float lanes[3] = {-laneOffset, 0.0f, laneOffset};
    bool foundLowFace = false;
    float nearestFaceDistance = probeAhead + 1.0f;
    SDK::FHitResult nearestLowHit{};

    for (float lane : lanes) {
        const SDK::FVector laneBase{
            frontBottomCenter.X + right.X * lane,
            frontBottomCenter.Y + right.Y * lane,
            frontBottomCenter.Z + right.Z * lane};
        const SDK::FVector lowStart{
            laneBase.X + up.X * 5.0f,
            laneBase.Y + up.Y * 5.0f,
            laneBase.Z + up.Z * 5.0f};
        const SDK::FVector lowEnd{
            lowStart.X + forward.X * probeAhead,
            lowStart.Y + forward.Y * probeAhead,
            lowStart.Z + forward.Z * probeAhead};
        SDK::FHitResult lowHit{};
        if (!VeryLowObstacleTrace(vehicle, lowStart, lowEnd, &lowHit) ||
            lowHit.bStartPenetrating) {
            continue;
        }

        const SDK::FVector faceDelta{
            lowHit.ImpactPoint.X - lowStart.X,
            lowHit.ImpactPoint.Y - lowStart.Y,
            lowHit.ImpactPoint.Z - lowStart.Z};
        const float faceDistance = std::max(0.0f, Dot3D(faceDelta, forward));
        if (faceDistance < nearestFaceDistance) {
            nearestFaceDistance = faceDistance;
            nearestLowHit = lowHit;
            foundLowFace = true;
        }
    }
    if (!foundLowFace) return 0.0f;

    // Bind every subsequent height sample to the SAME blocking obstacle that the
    // low ray found. A tall wall/ceiling a little farther down the road must not
    // make a 30 uu curb in front of it fail the <120 contract. Prefer Actor
    // identity; fall back to the hit PrimitiveComponent for component-owned
    // geometry where Actor is unavailable.
    SDK::AActor* targetObstacleActor = nearestLowHit.Actor.Get();
    SDK::UPrimitiveComponent* targetObstacleComponent = nearestLowHit.Component.Get();
    const auto isTargetObstacleHit = [&](const SDK::FHitResult& hit) noexcept {
        if (targetObstacleActor) return hit.Actor.Get() == targetObstacleActor;
        if (targetObstacleComponent) return hit.Component.Get() == targetObstacleComponent;
        return true; // SDK could not expose identity; retain conservative geometry test.
    };

    // A horizontal clearance ray exactly at 120 uu above chassis bottom must be
    // clear through the face/corridor. Therefore a wall/obstacle reaching 120 or
    // higher can NEVER enter the direct-cross path.
    const float ceilingHeight = kDirectStepMaxHeightUe;
    for (float lane : lanes) {
        const SDK::FVector highStart{
            frontBottomCenter.X + right.X * lane + up.X * ceilingHeight,
            frontBottomCenter.Y + right.Y * lane + up.Y * ceilingHeight,
            frontBottomCenter.Z + right.Z * lane + up.Z * ceilingHeight};
        const SDK::FVector highEnd{
            highStart.X + forward.X * std::min(probeAhead, nearestFaceDistance + 180.0f),
            highStart.Y + forward.Y * std::min(probeAhead, nearestFaceDistance + 180.0f),
            highStart.Z + forward.Z * std::min(probeAhead, nearestFaceDistance + 180.0f)};
        SDK::FHitResult highHit{};
        if (VeryLowObstacleTrace(vehicle, highStart, highEnd, &highHit) &&
            !highHit.bStartPenetrating && isTargetObstacleHit(highHit)) {
            return 0.0f;
        }
    }

    // Measure the HIGHEST sampled top surface behind the blocking face, always
    // relative to chassisBottomCenter. Multiple forward depths and width lanes
    // prevent a short leading lip from hiding a taller part of the same obstacle.
    const float topProbeHeight = kDirectStepMaxHeightUe + 28.0f;
    const float sampleDepths[7] = {2.0f, 6.0f, 14.0f, 30.0f, 60.0f, 100.0f, 150.0f};
    bool foundTop = false;
    float highestTop = 0.0f;
    for (float depth : sampleDepths) {
        const float forwardDistance = nearestFaceDistance + depth;
        if (forwardDistance > probeAhead + 40.0f) break;
        for (float lane : lanes) {
            const SDK::FVector topStart{
                frontBottomCenter.X + forward.X * forwardDistance + right.X * lane + up.X * topProbeHeight,
                frontBottomCenter.Y + forward.Y * forwardDistance + right.Y * lane + up.Y * topProbeHeight,
                frontBottomCenter.Z + forward.Z * forwardDistance + right.Z * lane + up.Z * topProbeHeight};
            const SDK::FVector topEnd{
                topStart.X - up.X * (topProbeHeight + 18.0f),
                topStart.Y - up.Y * (topProbeHeight + 18.0f),
                topStart.Z - up.Z * (topProbeHeight + 18.0f)};
            SDK::FHitResult topHit{};
            if (!VeryLowObstacleTrace(vehicle, topStart, topEnd, &topHit) ||
                topHit.bStartPenetrating || !isTargetObstacleHit(topHit) ||
                Dot3D(topHit.ImpactNormal, up) < 0.45f) {
                continue;
            }
            const SDK::FVector topDelta{
                topHit.ImpactPoint.X - chassisBottomCenter.X,
                topHit.ImpactPoint.Y - chassisBottomCenter.Y,
                topHit.ImpactPoint.Z - chassisBottomCenter.Z};
            const float topHeight = Dot3D(topDelta, up);
            // Ground/terrain at or below the current bottom datum is not the
            // obstacle top. Positive surfaces contribute to the maximum.
            if (topHeight > 1.5f) {
                foundTop = true;
                highestTop = std::max(highestTop, topHeight);
                if (highestTop >= ceilingHeight) return 0.0f;
            }
        }
    }

    if (!foundTop || highestTop <= 1.5f || highestTop >= ceilingHeight) {
        return 0.0f;
    }

    return highestTop;
}

void UpdateSteeringState(ManagedVehicle& vehicle, float dt) noexcept {
    const float speedSteerScale =
        Clamp(1.0f - vehicle.speedKmh / 150.0f, 0.38f, 1.0f);
    const float steeringLimit = kMaxSteeringDegrees * speedSteerScale;
    if (std::fabs(vehicle.steerAxis) > kInputDeadZone) {
        vehicle.steeringDegrees +=
            vehicle.steerAxis * kSteeringRateDegPerSecond * dt;
    } else {
        vehicle.steeringDegrees = MoveTowards(
            vehicle.steeringDegrees, 0.0f,
            kSteeringReturnDegPerSecond * dt);
    }
    vehicle.steeringDegrees = Clamp(
        vehicle.steeringDegrees, -steeringLimit, steeringLimit);
}

float TargetYawRateDegPerSecond(
    const ManagedVehicle& vehicle,
    float forwardSpeedUePerSecond) noexcept {
    if (std::fabs(forwardSpeedUePerSecond) <= 1.0f ||
        std::fabs(vehicle.steeringDegrees) <= 0.01f) {
        return 0.0f;
    }
    // Signed longitudinal speed naturally reverses yaw response in R.
    float yawRateRad =
        (forwardSpeedUePerSecond / kWheelBaseUe) *
        std::tan(DegreesToRadians(vehicle.steeringDegrees));
    yawRateRad /= (1.0f + vehicle.speedKmh * 0.010f);
    return Clamp(yawRateRad * 57.29577951308232f, -55.0f, 55.0f);
}

void PhysicsStepRigidBody(
    ManagedVehicle& vehicle,
    float dt) noexcept {
    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    if (!body || !vehicle.truck || !body->IsSimulatingPhysics(SDK::FName{})) return;

    dt = Clamp(dt, 0.001f, 0.05f);
    const SDK::FRotator bodyRotation = body->K2_GetComponentRotation();
    // Collision/ramp geometry uses the complete chassis basis, but propulsion
    // must NEVER use a pitched/rolled 3D basis. If it does, gravity/vertical
    // velocity and a changing body attitude are continuously re-projected into
    // the longitudinal controller. That creates artificial energy when the
    // truck is sliding diagonally or rotating while moving. Drive forces and
    // speed are therefore solved strictly in the world-horizontal (yaw-only)
    // plane; PhysX remains the sole owner of Z velocity, pitch and roll.
    const SDK::FVector forward = SDK::UKismetMathLibrary::GetForwardVector(bodyRotation);
    const SDK::FVector right = SDK::UKismetMathLibrary::GetRightVector(bodyRotation);
    const SDK::FVector up = SDK::UKismetMathLibrary::GetUpVector(bodyRotation);
    const SDK::FRotator driveRotation{0.0f, bodyRotation.Yaw, 0.0f};
    const SDK::FVector driveForward = SDK::UKismetMathLibrary::GetForwardVector(driveRotation);
    const SDK::FVector driveRight = SDK::UKismetMathLibrary::GetRightVector(driveRotation);

    SDK::FVector velocity = body->GetPhysicsLinearVelocity(SDK::FName{});
    const float planarSpeedBeforeUe = VectorLength2D(velocity);
    const float forwardSpeedUe = Dot2D(velocity, driveForward);
    const float lateralSpeedUe = Dot2D(velocity, driveRight);
    // Speedometer/limit logic follows real ground speed, not a body-axis
    // projection that can jump merely because the chassis yaws into a slide.
    vehicle.speedKmh = planarSpeedBeforeUe / kUeUnitsPerSecondPerKmh;

    UpdateSteeringState(vehicle, dt);

    // IMPORTANT: propulsion is a closed-loop RIGID-BODY velocity controller,
    // not Actor movement and not a terrain sampler.  The previous implementation
    // relied on AddForce/AddTorque reaching a runtime-created non-root UBox body.
    // That path is engine/body-state sensitive and can silently produce no useful
    // drive impulse.  Here we control only the chassis' longitudinal/lateral
    // velocity components with explicit acceleration limits. PhysX still owns
    // gravity, contact resolution, Landscape/static-mesh/ramp collision, vertical
    // velocity, depenetration and all solved positions/rotations.
    float desiredForwardUe = forwardSpeedUe;
    float engineAddedPlanarBudgetUe = 0.0f;
    const bool gearDrive = vehicle.gear == DriveGear::Drive;
    const bool gearReverse = vehicle.gear == DriveGear::Reverse;
    const bool gearNeutral = vehicle.gear == DriveGear::Neutral;
    const float gearDirection = gearReverse ? -1.0f : 1.0f;
    const float speedAlongSelectedGearKmh = std::max(
        0.0f, forwardSpeedUe * gearDirection) / kUeUnitsPerSecondPerKmh;
    const bool underSelectedLimit = gearReverse
        ? speedAlongSelectedGearKmh < kReverseSpeedLimitKmh
        : (!vehicle.limitEnabled || vehicle.speedKmh < vehicle.speedLimitKmh);
    const bool throttlePermitted = !gearNeutral &&
        vehicle.throttleAxis > kInputDeadZone && underSelectedLimit;

    if (gearNeutral) {
        // N means no horizontal drivetrain motion. Keep vertical PhysX motion
        // untouched so gravity/contact/depenetration remain real.
        desiredForwardUe = 0.0f;
        vehicle.emergencyBraking = false;
        vehicle.emergencyElapsed = 0.0f;
        StopEngineIfNeeded(vehicle);
    } else if (vehicle.emergencyBraking) {
        vehicle.emergencyElapsed += dt;
        const float emergencyDecelUePerSecond = std::max(
            1.0f, vehicle.emergencyStartSpeedKmh *
            kUeUnitsPerSecondPerKmh / kEmergencyBrakeSeconds);
        desiredForwardUe = MoveTowards(
            forwardSpeedUe, 0.0f, emergencyDecelUePerSecond * dt);
        if (std::fabs(desiredForwardUe) <= 0.5f ||
            vehicle.emergencyElapsed >= kEmergencyBrakeSeconds) {
            desiredForwardUe = 0.0f;
            vehicle.emergencyBraking = false;
            vehicle.speedKmh = 0.0f;
            StopEngineIfNeeded(vehicle);
        }
    } else {
        if (throttlePermitted) {
            StartEngineIfNeeded(vehicle);
            const float accelerationBudgetUe =
                vehicle.accelerationKmhPerSecond * kUeUnitsPerSecondPerKmh *
                vehicle.throttleAxis * dt;
            // If the chassis is still travelling opposite the selected gear,
            // first decelerate through zero instead of flipping sign instantly.
            if (forwardSpeedUe * gearDirection < -1.0f) {
                desiredForwardUe = MoveTowards(
                    forwardSpeedUe, 0.0f,
                    vehicle.decelerationKmhPerSecond *
                    kUeUnitsPerSecondPerKmh * vehicle.throttleAxis * dt);
            } else {
                desiredForwardUe += gearDirection * accelerationBudgetUe;
                engineAddedPlanarBudgetUe = accelerationBudgetUe;
            }
        }

        if (vehicle.brakeAxis > kInputDeadZone) {
            desiredForwardUe = MoveTowards(
                desiredForwardUe, 0.0f,
                vehicle.decelerationKmhPerSecond * kUeUnitsPerSecondPerKmh *
                vehicle.brakeAxis * dt);
        } else if (vehicle.throttleAxis <= kInputDeadZone &&
                   std::fabs(desiredForwardUe) > 0.0f) {
            const float speedKmh =
                std::fabs(desiredForwardUe) / kUeUnitsPerSecondPerKmh;
            const float rollingKmhPerSecond =
                0.32f + speedKmh * 0.010f +
                speedKmh * speedKmh * 0.00018f;
            desiredForwardUe = MoveTowards(
                desiredForwardUe, 0.0f,
                rollingKmhPerSecond * kUeUnitsPerSecondPerKmh * dt);
        }
    }

    // D obeys the placement speed limiter. R always has a hard 12 km/h cap.
    if (gearDrive && vehicle.limitEnabled && throttlePermitted &&
        desiredForwardUe > vehicle.speedLimitKmh * kUeUnitsPerSecondPerKmh) {
        desiredForwardUe = vehicle.speedLimitKmh * kUeUnitsPerSecondPerKmh;
    }
    if (gearReverse &&
        desiredForwardUe < -kReverseSpeedLimitKmh * kUeUnitsPerSecondPerKmh) {
        desiredForwardUe = -kReverseSpeedLimitKmh * kUeUnitsPerSecondPerKmh;
    }

    // Change only WORLD-PLANAR velocity. Vertical motion is left byte-for-byte
    // to PhysX, so a pitched/rolled chassis can no longer turn gravity or fall
    // speed into throttle. Side-slip damping also removes energy; it never
    // converts lateral velocity into extra longitudinal velocity.
    // Match the custom side-slip damper to the user-selected PhysX friction.
    // At 0.18 this is byte-for-byte equivalent to the old 8.8/s grip. At 0,
    // neither contact friction nor this synthetic tyre grip removes side-slip.
    const float frictionScale = kPhysicsFriction > 0.0001f
        ? vehicle.physicsFriction / kPhysicsFriction : 1.0f;
    const float lateralGripPerSecond = kLateralGripPerSecond * frictionScale;
    const float lateralKeep = Clamp(1.0f - lateralGripPerSecond * dt, 0.0f, 1.0f);
    const float desiredLateralUe = gearNeutral
        ? 0.0f : lateralSpeedUe * lateralKeep;
    const float deltaForward = desiredForwardUe - forwardSpeedUe;
    const float deltaLateral = desiredLateralUe - lateralSpeedUe;
    velocity.X += driveForward.X * deltaForward + driveRight.X * deltaLateral;
    velocity.Y += driveForward.Y * deltaForward + driveRight.Y * deltaLateral;

    // Hard energy budget: steering/chassis yaw is not an engine. During this
    // fixed step the controller may increase ground-speed magnitude by AT MOST
    // the configured throttle acceleration. Existing downhill/inertial speed is
    // preserved because it is already present in planarSpeedBeforeUe.
    float maxPlanarFromDriveUe = planarSpeedBeforeUe + engineAddedPlanarBudgetUe;
    if (gearNeutral) maxPlanarFromDriveUe = 0.0f;
    if (gearDrive && vehicle.limitEnabled && throttlePermitted) {
        const float limitUe = vehicle.speedLimitKmh * kUeUnitsPerSecondPerKmh;
        maxPlanarFromDriveUe = planarSpeedBeforeUe < limitUe
            ? std::min(maxPlanarFromDriveUe, limitUe)
            : planarSpeedBeforeUe;
    }
    const float planarAfterDriveUe = VectorLength2D(velocity);
    float planarAfterGuardUe = planarAfterDriveUe;
    if (planarAfterDriveUe > maxPlanarFromDriveUe + 0.01f &&
        planarAfterDriveUe > 0.001f) {
        const float planarScale = maxPlanarFromDriveUe / planarAfterDriveUe;
        velocity.X *= planarScale;
        velocity.Y *= planarScale;
        planarAfterGuardUe = maxPlanarFromDriveUe;
    }
    // R is a HARD 12 km/h cap on total horizontal ground speed while moving
    // backwards, so diagonal side-slip cannot bypass the reverse limiter.
    if (gearReverse && Dot2D(velocity, driveForward) < -0.01f &&
        planarAfterGuardUe > kReverseSpeedLimitKmh * kUeUnitsPerSecondPerKmh) {
        const float reverseLimitUe =
            kReverseSpeedLimitKmh * kUeUnitsPerSecondPerKmh;
        const float planarScale = reverseLimitUe / planarAfterGuardUe;
        velocity.X *= planarScale;
        velocity.Y *= planarScale;
        planarAfterGuardUe = reverseLimitUe;
    }

    const bool travellingReverse = desiredForwardUe < -1.0f;
    const SDK::FVector travelForward = travellingReverse
        ? SDK::FVector{-forward.X, -forward.Y, -forward.Z} : forward;
    const float directStepHeight = gearNeutral ? -1.0f :
        EvaluateDirectLowObstacleHeight(
            vehicle, body->K2_GetComponentLocation(), travelForward, right, up,
            std::fabs(desiredForwardUe), dt);
    if (directStepHeight > 0.0f) {
        // Directly clear the sub-120 uu face BEFORE contact resolution can remove
        // planar momentum. The historical lastCommandedForwardUe field now stores
        // the previous commanded PLANAR ground speed: restoring a forward-axis
        // component while lateral velocity still exists would create extra kinetic
        // energy whenever the truck approaches the obstacle diagonally.
        const float restorePlanarUe = std::max(
            VectorLength2D(velocity), vehicle.lastCommandedForwardUe);
        const float lift = directStepHeight + kDirectStepClearanceUe;
        const float forwardNudge = 14.0f;
        const SDK::FVector current = body->K2_GetComponentLocation();
        const SDK::FVector stepped{
            current.X + up.X * lift + travelForward.X * forwardNudge,
            current.Y + up.Y * lift + travelForward.Y * forwardNudge,
            current.Z + up.Z * lift + travelForward.Z * forwardNudge};
        SDK::FHitResult stepHit{};
        body->K2_SetWorldLocationAndRotation(
            stepped, bodyRotation, false, &stepHit, true);

        const float currentPlanarUe = VectorLength2D(velocity);
        if (currentPlanarUe + 0.01f < restorePlanarUe) {
            if (currentPlanarUe > 0.001f) {
                const float restoreScale = restorePlanarUe / currentPlanarUe;
                velocity.X *= restoreScale;
                velocity.Y *= restoreScale;
            } else {
                velocity.X = driveForward.X * restorePlanarUe;
                velocity.Y = driveForward.Y * restorePlanarUe;
            }
        }
        // Crossing the face may cancel downward world-Z so the chassis does not
        // immediately fall back into the curb. Never project along chassis Up:
        // on a rolled/pitched truck that would inject extra X/Y speed.
        if (velocity.Z < 0.0f) velocity.Z = 0.0f;
        vehicle.lastDirectStepHeightUe = directStepHeight;
        ++vehicle.directStepCount;
    } else {
        vehicle.lastDirectStepHeightUe = 0.0f;
    }
    body->SetPhysicsLinearVelocity(velocity, false, SDK::FName{});

    // Publish the actual planar ground speed. Do not publish desiredForwardUe:
    // its value is a longitudinal control component and can change when the
    // chassis rotates relative to an existing slide even if kinetic speed did
    // not change. Keeping the historical field name avoids config/ABI churn.
    vehicle.lastCommandedForwardUe = VectorLength2D(velocity);
    vehicle.speedKmh = vehicle.lastCommandedForwardUe / kUeUnitsPerSecondPerKmh;
    if (vehicle.speedKmh <= kStopEpsilonKmh &&
        vehicle.throttleAxis <= kInputDeadZone) {
        vehicle.speedKmh = 0.0f;
        StopEngineIfNeeded(vehicle);
    }

    // Steering is also closed-loop on the PHYSICS body's angular velocity.
    // We only control yaw around the chassis' own Up vector; roll/pitch remain
    // free to follow ramps and uneven terrain.
    const float targetYawRate = TargetYawRateDegPerSecond(
        vehicle, desiredForwardUe);
    SDK::FVector angularVelocity =
        body->GetPhysicsAngularVelocityInDegrees(SDK::FName{});
    const float currentYawRate = Dot3D(angularVelocity, up);
    const float yawBlend = Clamp(kYawResponsePerSecond * dt, 0.0f, 1.0f);
    const float solvedYawRate = currentYawRate +
        (targetYawRate - currentYawRate) * yawBlend;
    angularVelocity.X += up.X * (solvedYawRate - currentYawRate);
    angularVelocity.Y += up.Y * (solvedYawRate - currentYawRate);
    angularVelocity.Z += up.Z * (solvedYawRate - currentYawRate);
    vehicle.yawRateDegPerSecond = solvedYawRate;

    // Progressive anti-flip by angular-velocity damping only. Ordinary ramps
    // are untouched; no ground normal is sampled and no Actor pose is rewritten.
    const float roll = NormalizeDegrees(bodyRotation.Roll);
    const float pitch = NormalizeDegrees(bodyRotation.Pitch);
    const float rollExcess = roll > kRollSoftLimitDegrees
        ? roll - kRollSoftLimitDegrees
        : (roll < -kRollSoftLimitDegrees ? roll + kRollSoftLimitDegrees : 0.0f);
    const float pitchExcess = pitch > kPitchSoftLimitDegrees
        ? pitch - kPitchSoftLimitDegrees
        : (pitch < -kPitchSoftLimitDegrees ? pitch + kPitchSoftLimitDegrees : 0.0f);
    if (rollExcess != 0.0f) {
        const float rollRate = Dot3D(angularVelocity, forward);
        const float targetRollRate = Clamp(-rollExcess * 2.2f, -42.0f, 42.0f);
        const float blend = Clamp((kUprightRollStrength * 0.08f) * dt, 0.0f, 1.0f);
        const float solved = rollRate + (targetRollRate - rollRate) * blend;
        angularVelocity.X += forward.X * (solved - rollRate);
        angularVelocity.Y += forward.Y * (solved - rollRate);
        angularVelocity.Z += forward.Z * (solved - rollRate);
    }
    if (pitchExcess != 0.0f) {
        const float pitchRate = Dot3D(angularVelocity, right);
        const float targetPitchRate = Clamp(-pitchExcess * 1.4f, -32.0f, 32.0f);
        const float blend = Clamp((kUprightPitchStrength * 0.12f) * dt, 0.0f, 1.0f);
        const float solved = pitchRate + (targetPitchRate - pitchRate) * blend;
        angularVelocity.X += right.X * (solved - pitchRate);
        angularVelocity.Y += right.Y * (solved - pitchRate);
        angularVelocity.Z += right.Z * (solved - pitchRate);
    }
    body->SetPhysicsAngularVelocityInDegrees(angularVelocity, false, SDK::FName{});

    // Extreme-angle recovery is intentionally far outside normal slopes. It is
    // the only pose correction in the drive model and exists solely to satisfy
    // the explicit "do not flip" requirement after a catastrophic collision.
    if (std::fabs(roll) > kRollHardLimitDegrees ||
        std::fabs(pitch) > kPitchHardLimitDegrees) {
        SDK::FRotator safe = bodyRotation;
        safe.Roll = Clamp(roll, -32.0f, 32.0f);
        safe.Pitch = Clamp(pitch, -52.0f, 52.0f);
        SDK::FHitResult emergencyHit{};
        body->K2_SetWorldLocationAndRotation(
            body->K2_GetComponentLocation(), safe, false, &emergencyHit, true);
    }

    if (vehicle.throttleAxis > kInputDeadZone ||
        vehicle.brakeAxis > kInputDeadZone ||
        std::fabs(vehicle.steerAxis) > kInputDeadZone ||
        body->IsAnyRigidBodyAwake()) {
        body->WakeAllRigidBodies();
    }

    // PhysX owns the body pose. The authored replicated truck only mirrors it;
    // there is still no SetActorLocation-based vehicle physics.
    SyncTruckFromPhysicsProxy(vehicle);
}

void ExitPassenger(
    SDK::UWorld* world,
    ManagedVehicle& vehicle) noexcept {
    if (!vehicle.passenger) return;
    SDK::ABPCharacter_Demo_C* passenger = vehicle.passenger;
    const SDK::FRotator truckRotation = vehicle.truck
        ? vehicle.truck->K2_GetActorRotation() : SDK::FRotator{};
    const SDK::FVector exit = vehicle.truck
        ? FindSafeExit(world, vehicle, SeatRole::Passenger)
        : passenger->K2_GetActorLocation();

    SetRemotePassengerTransportMode(vehicle, false);
    passenger->K2_DetachFromActor(
        SDK::EDetachmentRule::KeepWorld,
        SDK::EDetachmentRule::KeepWorld,
        SDK::EDetachmentRule::KeepWorld);
    passenger->SetActorEnableCollision(vehicle.passengerCollisionWasEnabled);
    {
        ScopedVehicleInternalCall allowDismountClientTransform;
        (void)passenger->K2_TeleportTo(exit, truckRotation);
    }
    passenger->ForceNetUpdate();
    if (vehicle.truck) vehicle.truck->ForceNetUpdate();

    vehicle.passenger = nullptr;
    vehicle.passengerController = nullptr;
    vehicle.passengerSteamId.clear();
    vehicle.passengerName.clear();
    vehicle.passengerRemoteTransportActive = false;
    vehicle.passengerCrouchWasDown = false;
    vehicle.passengerSeatRaised = false;
    vehicle.passengerJumpPressedLatch = false;
}


void UpdateMeasuredSpeed(ManagedVehicle& vehicle, double nowSeconds) noexcept {
    if (!vehicle.truck) return;
    const SDK::FVector location = vehicle.truck->K2_GetActorLocation();
    if (!vehicle.measuredLocationInitialized || vehicle.lastTickAt <= 0.0) {
        vehicle.lastMeasuredLocation = location;
        vehicle.measuredLocationInitialized = true;
        return;
    }
    // The authoritative speed shown to users follows the requested exact rule:
    // movement distance / dt / 50.
    const double elapsed = std::max(0.001, nowSeconds - vehicle.lastTickAt);
    vehicle.measuredSpeedKmh =
        Distance(location, vehicle.lastMeasuredLocation) /
        static_cast<float>(elapsed) / kUeUnitsPerSecondPerKmh;
    vehicle.lastMeasuredLocation = location;
}

void UpdateVehicleHud(
    SDK::UWorld* world,
    ManagedVehicle& vehicle,
    double nowSeconds) noexcept {
    if (!world || !vehicle.driverController || !vehicle.driver) return;
    if (vehicle.lastSubtitleAt > 0.0 &&
        nowSeconds - vehicle.lastSubtitleAt < kSubtitleInterval) {
        return;
    }
    vehicle.lastSubtitleAt = nowSeconds;

    std::ostringstream text;
    text << "驾驶车辆玩家名称: " << vehicle.driverName
         << "        挡位: " << GearText(vehicle.gear);
    if (vehicle.gear == DriveGear::Reverse) {
        text << "        限速: " << std::fixed << std::setprecision(0)
             << kReverseSpeedLimitKmh << "km/h";
    } else if (vehicle.limitEnabled) {
        text << "        限速: " << std::fixed << std::setprecision(0)
             << vehicle.speedLimitKmh << "km/h";
    }
    text << "        车速: " << std::fixed << std::setprecision(1)
         << vehicle.measuredSpeedKmh << "km/h";
    const std::string message = text.str();

    for (const auto& player : native::Players(world)) {
        if (!player.pawn || !player.controller) continue;
        const bool aboard = IsPlayerAboardStockTruck(vehicle, player.pawn);
        if (aboard) SendDriveSubtitle(player.controller, message);
    }
}

void HandleCrouchExit(
    SDK::UWorld* world,
    ManagedVehicle& vehicle) noexcept {
    bool verticalStable = true;
    if (vehicle.physicsBody && vehicle.physicsBody->IsSimulatingPhysics(SDK::FName{})) {
        const SDK::FVector velocity =
            vehicle.physicsBody->GetPhysicsLinearVelocity(SDK::FName{});
        verticalStable = std::fabs(velocity.Z) <= 18.0f;
    }

    if (vehicle.driver && vehicle.driver->CharacterMovement) {
        const bool crouchNow = vehicle.driver->CharacterMovement->bWantsToCrouch ||
            vehicle.driver->bIsCrouched;
        if (crouchNow && !vehicle.crouchWasDown &&
            vehicle.speedKmh <= kStopEpsilonKmh && verticalStable) {
            vehicle.crouchWasDown = true;
            ExitDriver(world, vehicle);
        } else {
            vehicle.crouchWasDown = crouchNow;
        }
    }

    if (vehicle.passenger && vehicle.passenger->CharacterMovement) {
        const bool crouchNow = vehicle.passenger->CharacterMovement->bWantsToCrouch ||
            vehicle.passenger->bIsCrouched;
        if (crouchNow && !vehicle.passengerCrouchWasDown &&
            vehicle.speedKmh <= kStopEpsilonKmh && verticalStable) {
            vehicle.passengerCrouchWasDown = true;
            ExitPassenger(world, vehicle);
        } else {
            vehicle.passengerCrouchWasDown = crouchNow;
        }
    }
}

void TickVehicle(
    SDK::UWorld* world,
    ManagedVehicle& vehicle,
    double nowSeconds) noexcept {
    if (!world || !vehicle.truck) return;

    MaintainVehicleReplicationInvariant(vehicle, nowSeconds);

    if (vehicle.lastTickAt <= 0.0 || nowSeconds < vehicle.lastTickAt) {
        vehicle.lastTickAt = nowSeconds;
        vehicle.lastMeasuredLocation = vehicle.truck->K2_GetActorLocation();
        vehicle.measuredLocationInitialized = true;
        PushVehicleNetworkSync(vehicle, nowSeconds, true);
        return;
    }
    double frame = nowSeconds - vehicle.lastTickAt;
    frame = std::min(frame, 0.05); // physics forces are applied once per game tick
    UpdateMeasuredSpeed(vehicle, nowSeconds);
    vehicle.lastTickAt = nowSeconds;

    EnforceRearDoorOwnership(vehicle);
    if (vehicle.driver) {
        MaintainRemoteDriverInputTransportMode(vehicle);
        CaptureDriverInput(vehicle, nowSeconds);
        RefreshPhysicalSpeed(vehicle);
    }
    if (vehicle.passenger) {
        MaintainRemotePassengerTransportMode(vehicle);
    }
    if (vehicle.driver || vehicle.passenger) {
        HandleCrouchExit(world, vehicle);
    }

    SDK::UPrimitiveComponent* body = TruckPhysicsBody(vehicle);
    bool bodySimulating = body && body->IsSimulatingPhysics(SDK::FName{});

    // Entering a vehicle always activates the real rigid body. From this moment
    // gravity/contact continue even at zero forward speed, so an airborne truck
    // falls onto ANY blocking actor below instead of hovering.
    if (vehicle.driver && !bodySimulating) {
        bodySimulating = EnsureRigidBodySimulation(vehicle);
    }

    if (bodySimulating) {
        vehicle.rigidBodyActive = true;
        PhysicsStepRigidBody(vehicle, static_cast<float>(std::max(0.001, frame)));
        RefreshPhysicalSpeed(vehicle);

        // After the driver has left, keep real physics alive while the truck is
        // falling/sliding. Park only after PhysX has actually gone to sleep or
        // velocities are tiny; never freeze a body in mid-air.
        if (!vehicle.driver) {
            const SDK::FVector velocity = body->GetPhysicsLinearVelocity(SDK::FName{});
            const float planar = std::sqrt(velocity.X * velocity.X + velocity.Y * velocity.Y);
            const bool settled = !body->IsAnyRigidBodyAwake() ||
                (planar <= kSleepPlanarSpeedUePerSecond &&
                 std::fabs(velocity.Z) <= kSleepVerticalSpeedUePerSecond &&
                 vehicle.speedKmh <= kStopEpsilonKmh);
            if (settled) ParkVehiclePhysics(vehicle);
        }
    } else {
        vehicle.rigidBodyActive = false;
        vehicle.yawRateDegPerSecond = 0.0f;
    }

    if ((vehicle.driver || vehicle.passenger) &&
        (vehicle.lastSeatLockAt <= 0.0 ||
         nowSeconds - vehicle.lastSeatLockAt >= kDriverSeatLockInterval)) {
        if (vehicle.driver) SetDriverSeatTransform(vehicle);
        if (vehicle.passenger) SetPassengerSeatTransform(vehicle);
        vehicle.lastSeatLockAt = nowSeconds;
    }
    UpdateVehicleHud(world, vehicle, nowSeconds);

    // This is intentionally unconditional. Active trucks publish their solved
    // RepMovement at up to 60 Hz; parked trucks still publish on the 10 Hz
    // maintenance lane so late-joining clients and rebuilt actor channels cannot
    // permanently miss the managed vehicle.
    PushVehicleNetworkSync(vehicle, nowSeconds);
}

void CleanupDeadVehicles(SDK::UWorld* world) noexcept {
    auto it = gDrive.vehicles.begin();
    while (it != gDrive.vehicles.end()) {
        if (!it->truck || !native::IsLiveActor(it->truck, world)) {
            if (it->driver && native::IsLiveActor(it->driver, world)) {
                SetRemoteDriverInputTransportMode(*it, false);
                it->driver->K2_DetachFromActor(
                    SDK::EDetachmentRule::KeepWorld,
                    SDK::EDetachmentRule::KeepWorld,
                    SDK::EDetachmentRule::KeepWorld);
                it->driver->SetActorEnableCollision(it->driverCollisionWasEnabled);
                it->driver->ForceNetUpdate();
            }
            if (it->passenger && native::IsLiveActor(it->passenger, world)) {
                SetRemotePassengerTransportMode(*it, false);
                it->passenger->K2_DetachFromActor(
                    SDK::EDetachmentRule::KeepWorld,
                    SDK::EDetachmentRule::KeepWorld,
                    SDK::EDetachmentRule::KeepWorld);
                it->passenger->SetActorEnableCollision(it->passengerCollisionWasEnabled);
                it->passenger->ForceNetUpdate();
            }
            it = gDrive.vehicles.erase(it);
            continue;
        }
        if (it->driver && !native::IsLiveActor(it->driver, world)) {
            it->driver = nullptr;
            it->driverController = nullptr;
            it->driverSteamId.clear();
            it->driverName.clear();
            it->remoteInputTransportActive = false;
            it->driverSeatRaised = false;
            it->driverJumpPressedLatch = false;
        }
        if (it->passenger && !native::IsLiveActor(it->passenger, world)) {
            it->passenger = nullptr;
            it->passengerController = nullptr;
            it->passengerSteamId.clear();
            it->passengerName.clear();
            it->passengerRemoteTransportActive = false;
            it->passengerSeatRaised = false;
            it->passengerJumpPressedLatch = false;
        }
        ++it;
    }
    gDriveHookEnabled.store(!gDrive.vehicles.empty(), std::memory_order_release);
}

std::string VehiclesJson() {
    std::ostringstream out;
    out << '[';
    bool first = true;
    for (const auto& vehicle : gDrive.vehicles) {
        if (!first) out << ',';
        first = false;
        out << "{\"id\":" << vehicle.id
            << ",\"speed_kmh\":" << vehicle.measuredSpeedKmh
            << ",\"physics_speed_kmh\":" << vehicle.speedKmh
            << ",\"direct_step_last_height_uu\":" << vehicle.lastDirectStepHeightUe
            << ",\"direct_step_count\":" << vehicle.directStepCount
            << ",\"steering_deg\":" << vehicle.steeringDegrees
            << ",\"throttle_axis\":" << vehicle.throttleAxis
            << ",\"brake_axis\":" << vehicle.brakeAxis
            << ",\"steer_axis\":" << vehicle.steerAxis
            << ",\"physics_mode\":\""
            << (vehicle.rigidBodyActive ? "physx_rigid_proxy" :
                (vehicle.physicsProxy ? "physx_rigid_proxy_parked" : "physics_unavailable"))
            << "\""
            << ",\"network_mode\":\""
            << (vehicle.clientSmoothSyncActive
                    ? "smoothsync_interpolated_single_authority"
                    : "rep_movement_fallback_single_authority")
            << "\""
            << ",\"smoothsync_active\":"
            << (vehicle.clientSmoothSyncActive ? "true" : "false")
            << ",\"smoothsync_suppressed\":"
            << (vehicle.clientSmoothSyncActive ? "false" : "true")
            << ",\"smoothsync_send_hz\":"
            << (vehicle.clientSmoothSyncActive ? 60 : 0)
            << ",\"net_update_hz\":60"
            << ",\"replication_guard_hz\":10"
            << ",\"replication_repair_count\":" << vehicle.replicationInvariantRepairCount
            << ",\"remote_input_transport_active\":"
            << (vehicle.remoteInputTransportActive ? "true" : "false")
            << ",\"remote_cmc_correction_suppressed\":"
            << ((vehicle.remoteInputTransportActive && vehicle.driver &&
                 vehicle.driver->CharacterMovement &&
                 vehicle.driver->CharacterMovement->bIgnoreClientMovementErrorChecksAndCorrection)
                    ? "true" : "false")
            << ",\"remote_raw_accel_2d\":" << vehicle.lastRemoteRawAccel2D
            << ",\"remote_input_magnitude\":" << vehicle.lastRemoteNormalizedAccel
            << ",\"remote_move_packets\":" << vehicle.remoteMovePacketCount
            << ",\"client_transform_rpcs_suppressed\":" << vehicle.suppressedClientTransformRpcCount
            << ",\"remote_move_timestamp_valid\":"
            << (vehicle.lastRemoteMoveTimestampValid ? "true" : "false")
            << ",\"engine_running\":" << (vehicle.engineRunning ? "true" : "false")
            << ",\"gear\":\"" << GearText(vehicle.gear) << "\""
            << ",\"reverse_speed_limit_kmh\":" << kReverseSpeedLimitKmh
            << ",\"driver_name\":\"" << JsonEscape(vehicle.driverName) << "\""
            << ",\"driver_steam_id\":\"" << JsonEscape(vehicle.driverSteamId) << "\""
            << ",\"passenger_name\":\"" << JsonEscape(vehicle.passengerName) << "\""
            << ",\"passenger_steam_id\":\"" << JsonEscape(vehicle.passengerSteamId) << "\""
            << ",\"passenger_can_operate_door\":"
            << (vehicle.passengerCanOperateDoor ? "true" : "false")
            << ",\"driver_seat_raised\":" << (vehicle.driverSeatRaised ? "true" : "false")
            << ",\"passenger_seat_raised\":" << (vehicle.passengerSeatRaised ? "true" : "false")
            << ",\"limit_enabled\":" << (vehicle.limitEnabled ? "true" : "false")
            << ",\"speed_limit_kmh\":" << vehicle.speedLimitKmh
            << ",\"acceleration_kmh_s\":" << vehicle.accelerationKmhPerSecond
            << ",\"deceleration_kmh_s\":" << vehicle.decelerationKmhPerSecond
            << ",\"friction\":" << vehicle.physicsFriction;
        if (vehicle.truck) {
            const auto loc = vehicle.truck->K2_GetActorLocation();
            const auto rot = vehicle.truck->K2_GetActorRotation();
            out << ",\"location\":{\"x\":" << loc.X << ",\"y\":" << loc.Y
                << ",\"z\":" << loc.Z << "}"
                << ",\"rotation\":{\"pitch\":" << rot.Pitch << ",\"yaw\":"
                << rot.Yaw << ",\"roll\":" << rot.Roll << "}";
        }
        if (vehicle.physicsBody && vehicle.physicsBody->IsSimulatingPhysics(SDK::FName{})) {
            const auto velocity = vehicle.physicsBody->GetPhysicsLinearVelocity(SDK::FName{});
            out << ",\"physics_awake\":"
                << (vehicle.physicsBody->IsAnyRigidBodyAwake() ? "true" : "false")
                << ",\"physics_velocity\":{\"x\":" << velocity.X
                << ",\"y\":" << velocity.Y << ",\"z\":" << velocity.Z << "}";
        }
        out << '}';
    }
    out << ']';
    return out.str();
}

bool IsManagedRouteTimeline(SDK::UObject* object) noexcept {
    if (!object || !object->IsA(SDK::UTimelineComponent::StaticClass())) return false;
    auto* component = static_cast<SDK::UActorComponent*>(object);
    SDK::AActor* owner = component->GetOwner();
    if (!VehicleByTruck(owner)) return false;
    const std::string name = object->GetName();
    return name.find("MoveTruck") != std::string::npos;
}


ManagedVehicle* VehicleByOccupantController(
    SDK::UObject* object,
    SeatRole* role = nullptr) noexcept {
    if (!object) return nullptr;
    for (auto& vehicle : gDrive.vehicles) {
        if (vehicle.driverController == object) {
            if (role) *role = SeatRole::Driver;
            return &vehicle;
        }
        if (vehicle.passengerController == object) {
            if (role) *role = SeatRole::Passenger;
            return &vehicle;
        }
    }
    return nullptr;
}

ManagedVehicle* VehicleBySmoothSync(SDK::UObject* object) noexcept {
    if (!object || !object->IsA(SDK::USmoothSync::StaticClass())) return nullptr;
    auto* component = static_cast<SDK::UActorComponent*>(object);
    return VehicleByTruck(component->GetOwner());
}

float ClientCorrectionTimestamp(const std::string_view name, void* params) noexcept {
    if (!params) return 0.0f;
    if (name == "ClientAdjustPosition") {
        return reinterpret_cast<const SDK::Params::Character_ClientAdjustPosition*>(params)->timestamp;
    }
    if (name == "ClientVeryShortAdjustPosition") {
        return reinterpret_cast<const SDK::Params::Character_ClientVeryShortAdjustPosition*>(params)->timestamp;
    }
    if (name == "ClientAdjustRootMotionPosition") {
        return reinterpret_cast<const SDK::Params::Character_ClientAdjustRootMotionPosition*>(params)->timestamp;
    }
    if (name == "ClientAdjustRootMotionSourcePosition") {
        return reinterpret_cast<const SDK::Params::Character_ClientAdjustRootMotionSourcePosition*>(params)->timestamp;
    }
    return 0.0f;
}

} // namespace

DriveVehicleSystem& DriveVehicleSystem::Instance() noexcept {
    static DriveVehicleSystem instance;
    return instance;
}

bool DriveVehicleSystem::Handles(const std::string& command) const noexcept {
    return command.rfind("vehicle.drive.", 0) == 0;
}

bool DriveVehicleSystem::HookEnabled() const noexcept {
    return gDriveHookEnabled.load(std::memory_order_acquire);
}

bool DriveVehicleSystem::NeedsHighFrequencyTick() const noexcept {
    if (!HookEnabled()) return false;
    // Parked, unoccupied trucks cost only the normal 10 Hz maintenance lane.
    // Raise the shared pump to 100 Hz only while a truck has live dynamics or
    // a driver whose vanilla ServerMove input must feed the live PhysX body.
    for (const auto& vehicle : gDrive.vehicles) {
        if (vehicle.driver || vehicle.passenger || vehicle.engineRunning || vehicle.emergencyBraking ||
            vehicle.rigidBodyActive || vehicle.speedKmh > kStopEpsilonKmh ||
            std::fabs(vehicle.yawRateDegPerSecond) > 0.05f) {
            return true;
        }
    }
    return false;
}

std::size_t DriveVehicleSystem::VehicleCount() const noexcept {
    return gDrive.vehicles.size();
}

void DriveVehicleSystem::ResetForWorld(SDK::UWorld* world) noexcept {
    if (gDrive.world == world) return;
    gDrive.vehicles.clear();
    gDrive.world = world;
    gDrive.placementValid = false;
    gDriveHookEnabled.store(false, std::memory_order_release);
}

GameTaskResult DriveVehicleSystem::Execute(
    const std::string& command,
    const std::string& requestJson,
    SDK::UWorld* world) noexcept {
    if (!world) return FailDrive("active_game_world_not_ready");
    ResetForWorld(world);
    if (!SDK::UKismetSystemLibrary::IsServer(world)) {
        return FailDrive("drive_vehicle_host_authority_required");
    }

    if (command == "vehicle.drive.locate") {
        const int selectedIndex = JsonInt(requestJson, "player_index", -1);
        const auto selected = native::Player(world, selectedIndex);
        if (!selected.controller || !selected.pawn) {
            return FailDrive("selected_location_player_not_found");
        }
        // User contract: location means the selected player's ACTUAL actor
        // location, not a crosshair trace and not an automatic +250 Z offset.
        gDrive.placementLocation = selected.pawn->K2_GetActorLocation();
        gDrive.placementRotation = selected.pawn->K2_GetActorRotation();
        gDrive.placementRotation.Pitch = 0.0f;
        gDrive.placementRotation.Roll = 0.0f;
        gDrive.placementValid = true;
        std::ostringstream data;
        data << "\"located\":true,\"location\":{\"x\":"
             << gDrive.placementLocation.X << ",\"y\":"
             << gDrive.placementLocation.Y << ",\"z\":"
             << gDrive.placementLocation.Z << "},\"rotation\":{\"pitch\":"
             << gDrive.placementRotation.Pitch << ",\"yaw\":"
             << gDrive.placementRotation.Yaw << ",\"roll\":"
             << gDrive.placementRotation.Roll << "}";
        return OkDrive(data.str());
    }

    if (command == "vehicle.drive.place") {
        if (!gDrive.placementValid) return FailDrive("drive_vehicle_not_located");
        const bool hostOnly = JsonBool(requestJson, "host_only", false);
        const bool selectedOnly = JsonBool(requestJson, "selected_only", false);
        if (hostOnly && selectedOnly) return FailDrive("drive_permission_conflict");
        const int selectedIndex = JsonInt(requestJson, "selected_player_index", -1);

        ManagedVehicle vehicle{};
        vehicle.id = gDrive.nextId++;
        vehicle.permission = hostOnly ? DrivePermission::HostOnly :
            (selectedOnly ? DrivePermission::SelectedOnly : DrivePermission::Everyone);
        vehicle.limitEnabled = JsonBool(requestJson, "limit_enabled", false);
        vehicle.speedLimitKmh = Clamp(JsonFloat(requestJson, "speed_limit_kmh", 60.0f), 5.0f, 300.0f);
        vehicle.accelerationKmhPerSecond = Clamp(JsonFloat(requestJson, "acceleration_kmh_s", 14.0f), 1.0f, 100.0f);
        vehicle.decelerationKmhPerSecond = Clamp(JsonFloat(requestJson, "deceleration_kmh_s", 20.0f), 1.0f, 150.0f);
        vehicle.physicsFriction = Clamp(
            JsonFloat(requestJson, "friction", kPhysicsFriction),
            0.0f, kPhysicsFrictionMaximum);
        vehicle.passengerCanOperateDoor = JsonBool(
            requestJson, "passenger_can_operate_door", true);
        if (selectedOnly) {
            const auto selected = native::Player(world, selectedIndex);
            if (!selected.pawn || !selected.controller) {
                return FailDrive("selected_driver_not_found");
            }
            vehicle.allowedPlayerState = selected.state;
            vehicle.allowedSteamId = native::SteamId(selected);
            if (vehicle.allowedSteamId.empty()) {
                vehicle.allowedSteamId = JsonString(requestJson, "selected_steam_id");
            }
            // PlayerState/pawn identity is authoritative for the current lobby;
            // Steam ID is only a stable secondary key when available.
            if (!vehicle.allowedPlayerState && vehicle.allowedSteamId.empty()) {
                return FailDrive("selected_driver_not_found");
            }
        }

        vehicle.truck = SpawnManagedReplicatedActor(
            world, kTruckClassPath, gDrive.placementLocation,
            gDrive.placementRotation, SDK::FVector{1.0f, 1.0f, 1.0f},
            nullptr, false, 60.0f, 4.0f);
        if (!vehicle.truck || !IsClassName(vehicle.truck, kTruckClassName)) {
            if (vehicle.truck) vehicle.truck->K2_DestroyActor();
            return FailDrive("almond_truck_spawn_failed");
        }
        ConfigureVehicleNetworkSync(vehicle);
        // Construction/spawn collision policy must not silently adjust the user
        // selected placement. Force the exact authoritative pose once after spawn.
        {
            SDK::FHitResult exactHit{};
            vehicle.truck->K2_SetActorLocationAndRotation(
                gDrive.placementLocation, gDrive.placementRotation,
                false, &exactHit, true);
        }
        // ConfigureVehicleNetworkSync deliberately uses UE RepMovement as the
        // single continuous movement authority and disables the authored
        // SmoothSync interpolation stream on vanilla clients.
        vehicle.truck->SetActorTickEnabled(false);
        bool initialClosed = true;
        (void)native::GetBoolProperty(vehicle.truck, "Closed", &initialClosed);
        vehicle.rearDoorClosed = initialClosed;
        SDK::UObject* interiorBoxObject = nullptr;
        if (native::GetObjectProperty(vehicle.truck, "Box", &interiorBoxObject) &&
            interiorBoxObject &&
            interiorBoxObject->IsA(SDK::UPrimitiveComponent::StaticClass())) {
            vehicle.interiorBox = static_cast<SDK::UPrimitiveComponent*>(interiorBoxObject);
        }
        ConfigureVehicleCollision(vehicle);
        ParkVehiclePhysics(vehicle);
        vehicle.driverButtonA = SpawnAttachedButton(
            world, vehicle.truck, RelativeFromReference(
                kReferenceDriveButtonAWorldLocation,
                kReferenceDriveButtonAWorldRotation));
        vehicle.driverButtonB = SpawnAttachedButton(
            world, vehicle.truck, RelativeFromReference(
                kReferenceDriveButtonBWorldLocation,
                kReferenceDriveButtonBWorldRotation));
        vehicle.doorButton = SpawnAttachedButton(
            world, vehicle.truck, RelativeFromReference(
                kReferenceDoorButtonWorldLocation,
                kReferenceDoorButtonWorldRotation));
        vehicle.gearButton = SpawnAttachedButton(
            world, vehicle.truck, GearRelativeFromReference(
                kReferenceGearButtonWorldLocation,
                kReferenceGearButtonWorldRotation));
        if (!vehicle.driverButtonA || !vehicle.driverButtonB ||
            !vehicle.doorButton || !vehicle.gearButton) {
            DestroyVehicleActors(vehicle);
            return FailDrive("drive_button_spawn_failed");
        }
        vehicle.lastMeasuredLocation = vehicle.truck->K2_GetActorLocation();
        vehicle.measuredLocationInitialized = true;
        PushVehicleNetworkSync(vehicle, NowSeconds(), true);
        gDrive.vehicles.push_back(std::move(vehicle));
        gDriveHookEnabled.store(true, std::memory_order_release);
        return OkDrive("\"placed\":true,\"vehicle_id\":" +
            std::to_string(gDrive.vehicles.back().id) +
            ",\"vehicles\":" + VehiclesJson());
    }

    if (command == "vehicle.drive.get_state") {
        CleanupDeadVehicles(world);
        std::ostringstream data;
        data << "\"vehicle_count\":" << gDrive.vehicles.size()
             << ",\"located\":" << (gDrive.placementValid ? "true" : "false")
             << ",\"vehicles\":" << VehiclesJson();
        return OkDrive(data.str());
    }

    if (command == "vehicle.drive.remove" || command == "vehicle.drive.destroy") {
        const std::uint32_t id = static_cast<std::uint32_t>(
            std::max(0, JsonInt(requestJson, "vehicle_id", 0)));
        for (auto it = gDrive.vehicles.begin(); it != gDrive.vehicles.end(); ++it) {
            if (it->id != id) continue;
            if (it->driver) ExitDriver(world, *it);
            if (it->passenger) ExitPassenger(world, *it);
            DestroyVehicleActors(*it);
            gDrive.vehicles.erase(it);
            gDriveHookEnabled.store(!gDrive.vehicles.empty(), std::memory_order_release);
            return OkDrive("\"destroyed\":true,\"vehicle_id\":" +
                std::to_string(id) + ",\"vehicles\":" + VehiclesJson());
        }
        return FailDrive("drive_vehicle_not_found");
    }

    if (command == "vehicle.drive.destroy_all") {
        const std::size_t destroyedCount = gDrive.vehicles.size();
        for (auto& vehicle : gDrive.vehicles) {
            if (vehicle.driver) ExitDriver(world, vehicle);
            if (vehicle.passenger) ExitPassenger(world, vehicle);
            DestroyVehicleActors(vehicle);
        }
        gDrive.vehicles.clear();
        gDriveHookEnabled.store(false, std::memory_order_release);
        return OkDrive("\"destroyed_all\":true,\"destroyed_count\":" +
            std::to_string(destroyedCount) + ",\"vehicles\":[]");
    }

    return FailDrive("unsupported_drive_vehicle_command: " + command);
}

void DriveVehicleSystem::Tick(SDK::UWorld* world, double nowSeconds) noexcept {
    if (!world) return;
    ResetForWorld(world);
    if (gDrive.vehicles.empty()) return;
    CleanupDeadVehicles(world);
    for (auto& vehicle : gDrive.vehicles) {
        TickVehicle(world, vehicle, nowSeconds);
    }
}

bool DriveVehicleSystem::ShouldInspect(
    SDK::UObject* object,
    SDK::UFunction*,
    const char* functionName) noexcept {
    if (!HookEnabled() || !object || !functionName) return false;
    const std::string_view name(functionName);
    if (name == "OnActorUsed") {
        return VehicleByButton(object, nullptr) != nullptr;
    }

    // Driver-only local axis hooks feed propulsion. Passenger movement is never
    // consumed by the vehicle.
    if (name == "InpAxisEvt_MoveForward_K2Node_InputAxisEvent_181" ||
        name == "InpAxisEvt_MoveRight_K2Node_InputAxisEvent_192") {
        return VehicleByDriver(object) != nullptr;
    }

    // Seat occupants share Character/CharacterMovement network protection and
    // jump/crouch hooks.  BPCharacter_Demo binds Jump pressed/released to the
    // generated _6/_7 InputAction UFunctions; hook those FIRST so the listen
    // server never reaches the stock CheckJumpMovementInput graph while seated.
    // Remote vanilla clients are observed from their real ServerMove* RPCs.
    if (name == "ServerMove" || name == "ServerMoveDual" ||
        name == "ServerMoveDualHybridRootMotion" || name == "ServerMoveDualNoBase" ||
        name == "ServerMoveNoBase" || name == "ServerMoveOld" ||
        name == "ServerMovePacked" || name == "Crouch" ||
        name == "InpActEvt_Jump_K2Node_InputActionEvent_6" ||
        name == "InpActEvt_Jump_K2Node_InputActionEvent_7" ||
        name == "CheckJumpMovementInput" ||
        name == "CheckStopJumpMovementInput" ||
        name == "Jump" || name == "StopJumping" ||
        name == "ClientAdjustPosition" ||
        name == "ClientVeryShortAdjustPosition" ||
        name == "ClientAdjustRootMotionPosition" ||
        name == "ClientAdjustRootMotionSourcePosition") {
        return VehicleByOccupant(object, nullptr) != nullptr;
    }

    if (name == "CanJumpInternal") {
        // While seated, stock Character jump is never valid. Route every
        // CanJumpInternal query for an occupant; the handler returns false. A Z
        // toggle is emitted only when bPressedJump proves this is an actual
        // decoded Jump press, so unrelated ability queries cannot toggle seats.
        return VehicleByOccupant(object, nullptr) != nullptr;
    }

    if (name == "ClientSetLocation" || name == "ClientSetRotation") {
        return VehicleByOccupantController(object, nullptr) != nullptr;
    }

    if (name == "enableSmoothSync" ||
        name == "ServerSendsTransformToEveryone" ||
        name == "ClientSendsTransformToServer" ||
        name == "SmoothSyncTeleportServerToClients" ||
        name == "SmoothSyncTeleportClientToServer" ||
        name == "SmoothSyncEnableServerToClients" ||
        name == "SmoothSyncEnableClientToServer" ||
        name == "forceStateSendNextFrame" || name == "teleport") {
        return VehicleBySmoothSync(object) != nullptr;
    }
    if (VehicleByTruck(object)) {
        return name == "ReceiveTick" || name == "StartCar" ||
            name == "OpenDoors" || name == "CloseDoors" ||
            name == "OnRep_Closed" || name == "Move" || name == "GetPath" ||
            name == "MC_Brake" || name == "MoveTruck__UpdateFunc" ||
            name == "MoveTruck__FinishedFunc";
    }
    if ((name == "PlayFromStart" || name == "Play" || name == "Reverse") &&
        IsManagedRouteTimeline(object)) {
        return true;
    }
    return false;
}

bool DriveVehicleSystem::OnProcessEvent(
    SDK::UObject* object,
    SDK::UFunction*,
    void* params,
    const char* functionName) noexcept {
    if (!HookEnabled() || !object || !functionName) return false;
    const std::string_view name(functionName);

    // HARD CAMERA/ORIGIN GUARD FOR VANILLA REMOTE DRIVERS.
    // While driving, the server intentionally keeps its Character at a truck-
    // relative seat and uses ServerMove only as an input transport. No other UE
    // or game path is allowed to send an owning-client position/rotation rewrite.
    // If CharacterMovement still attempts a correction, acknowledge that move
    // without applying NewLoc/NewBase. This prevents base-relative correction
    // packets from ever turning the local camera into a 0,0,0 <-> truck pendulum.
    if (name == "ClientAdjustPosition" ||
        name == "ClientVeryShortAdjustPosition" ||
        name == "ClientAdjustRootMotionPosition" ||
        name == "ClientAdjustRootMotionSourcePosition") {
        SeatRole role{};
        if (ManagedVehicle* vehicle = VehicleByOccupant(object, &role)) {
            SDK::ABPCharacter_Demo_C* occupant = SeatPawn(*vehicle, role);
            if (occupant && IsRemoteVanillaOccupant(*vehicle, role)) {
                const float timestamp = ClientCorrectionTimestamp(name, params);
                ++vehicle->suppressedClientTransformRpcCount;
                if (role == SeatRole::Driver && vehicle->driver) {
                    vehicle->driver->ClientAckGoodMove(timestamp);
                } else if (role == SeatRole::Passenger && vehicle->passenger) {
                    vehicle->passenger->ClientAckGoodMove(timestamp);
                }
                return true;
            }
        }
    }
    if (name == "ClientSetLocation" || name == "ClientSetRotation") {
        SeatRole role{};
        if (ManagedVehicle* vehicle = VehicleByOccupantController(object, &role)) {
            if (IsRemoteVanillaOccupant(*vehicle, role) &&
                gInternalVehicleCallDepth == 0) {
                ++vehicle->suppressedClientTransformRpcCount;
                return true;
            }
        }
    }

    // Managed trucks use exactly ONE pose transport. When the authored SmoothSync
    // component is active, allow only its normal server->clients STATE stream;
    // block client-authoritative, enable-multicast and teleport paths. Those
    // latter paths either create a second authority or clear/interfere with the
    // interpolation buffer. If SmoothSync was unavailable and RepMovement is the
    // fallback, every SmoothSync transform path stays blocked.
    if (ManagedVehicle* smoothVehicle = VehicleBySmoothSync(object)) {
        const bool smoothPoseActive =
            smoothVehicle->clientSmoothSyncActive && smoothVehicle->clientSmoothSync;

        if (name == "enableSmoothSync") {
            if (gInternalVehicleCallDepth > 0) return false;
            const auto* smoothParams = params
                ? reinterpret_cast<const SDK::Params::SmoothSync_enableSmoothSync*>(params)
                : nullptr;
            if (!smoothPoseActive) {
                // Fallback RepMovement owns the pose: never let stock Blueprint
                // logic turn the second sender back on.
                if (!smoothParams || smoothParams->Enable) return true;
                return false;
            }
            // SmoothSync owns the pose: swallow stock attempts to disable it.
            if (!smoothParams || !smoothParams->Enable) return true;
            return false;
        }

        if (name == "ServerSendsTransformToEveryone") {
            // This is the intended UNRELIABLE state packet used by the client's
            // interpolation buffer. It is the only SmoothSync network transform
            // function allowed for a managed truck.
            return !smoothPoseActive;
        }

        if (name == "forceStateSendNextFrame") {
            // Local sender scheduling only. Allow our initialization request and
            // any native sender request while SmoothSync is the selected lane.
            return !smoothPoseActive && gInternalVehicleCallDepth == 0;
        }

        if (name == "ClientSendsTransformToServer" ||
            name == "SmoothSyncTeleportServerToClients" ||
            name == "SmoothSyncTeleportClientToServer" ||
            name == "SmoothSyncEnableServerToClients" ||
            name == "SmoothSyncEnableClientToServer" || name == "teleport") {
            return true;
        }
    }

    DriveButtonKind buttonKind{};
    if (name == "OnActorUsed") {
        ManagedVehicle* vehicle = VehicleByButton(object, &buttonKind);
        if (!vehicle) return false;
        // BP_button.OnActorUsed has exactly one UObject parameter named Character.
        // This is the server-side interaction callback already used by vanilla
        // clients, so no SEMOD RPC is introduced.
        SDK::ACharacter* character = params
            ? *reinterpret_cast<SDK::ACharacter**>(params) : nullptr;
        if (!character ||
            !character->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
            return true; // our button never runs the elevator parent graph.
        }
        native::PlayerHandle player = PlayerByPawn(
            gDrive.world, static_cast<SDK::APawn*>(character));
        if (buttonKind == DriveButtonKind::Gear) {
            // The shifter is BP_button_C and is intercepted at BP_button.OnActorUsed(Character).
            // Only the current driver owns the shifter. Passenger/third-party use is
            // swallowed so the stock BP_button graph cannot perform unrelated logic.
            auto* interactingPawn = static_cast<SDK::ABPCharacter_Demo_C*>(character);
            if (vehicle->driver && interactingPawn == vehicle->driver) {
                CycleGear(*vehicle);
                if (vehicle->truck) vehicle->truck->ForceNetUpdate();
                if (vehicle->gearButton) vehicle->gearButton->ForceNetUpdate();
            }
            return true;
        }
        if (buttonKind == DriveButtonKind::Door) {
            // Rear-door ownership is seat-exclusive.  A random player standing
            // beside the truck must never operate a SEMOD-managed door button.
            // Driver is always allowed. Passenger is allowed only when placement
            // did NOT enable "禁止副驾驶操作车门".
            auto* interactingPawn = static_cast<SDK::ABPCharacter_Demo_C*>(character);
            const bool isDriver = vehicle->driver && interactingPawn == vehicle->driver;
            const bool isPassenger =
                vehicle->passenger && interactingPawn == vehicle->passenger;
            const bool mayOperateDoor = isDriver ||
                (isPassenger && vehicle->passengerCanOperateDoor);
            if (mayOperateDoor) ToggleRearDoor(*vehicle);
            return true;
        } else if (buttonKind == DriveButtonKind::Driver) {
            if (!vehicle->driver && PermissionAllows(*vehicle, player, gDrive.world)) {
                (void)EnterDriver(*vehicle, player, gDrive.world);
            }
        } else if (buttonKind == DriveButtonKind::Passenger) {
            if (!vehicle->passenger) {
                (void)EnterPassenger(*vehicle, player, gDrive.world);
            }
        }
        return true;
    }

    // LISTEN-SERVER JUMP: BPCharacter_Demo's actual input binding is
    //   _6 = Jump / IE_Pressed
    //   _7 = Jump / IE_Released
    // Swallow the generated input UFunction itself while seated. This prevents
    // its Blueprint graph from reaching CheckJumpMovementInput -> Character.Jump
    // at all. Check*/Jump/StopJumping remain as defense-in-depth for direct calls.
    const bool localSeatJumpPressed =
        name == "InpActEvt_Jump_K2Node_InputActionEvent_6" ||
        name == "CheckJumpMovementInput" || name == "Jump";
    const bool localSeatJumpReleased =
        name == "InpActEvt_Jump_K2Node_InputActionEvent_7" ||
        name == "CheckStopJumpMovementInput" || name == "StopJumping";
    if (localSeatJumpPressed || localSeatJumpReleased) {
        SeatRole role{};
        if (ManagedVehicle* vehicle = VehicleByOccupant(object, &role)) {
            SDK::ABPCharacter_Demo_C* occupant = SeatPawn(*vehicle, role);
            if (localSeatJumpPressed) {
                HandleSeatJumpPressed(*vehicle, role);
                if (occupant) {
                    occupant->bPressedJump = false;
                    occupant->JumpForceTimeRemaining = 0.0f;
                    if (occupant->CharacterMovement) {
                        occupant->CharacterMovement->Velocity.Z = 0.0f;
                    }
                }
            } else {
                HandleSeatJumpReleased(*vehicle, role);
                if (occupant) {
                    occupant->bPressedJump = false;
                    occupant->JumpForceTimeRemaining = 0.0f;
                }
            }
            return true; // consume the stock jump path while seated
        }
        return false;
    }

    // PACKED REMOTE JUMP: ServerMovePacked is opaque in this SDK, but UE's
    // decoded jump path reaches this reflected BlueprintNativeEvent before a
    // Character jump may succeed. Treat that exact nested call as the remote
    // Jump press and FORCE the return value false, replacing the stock jump with
    // our seat Z toggle. No keyboard polling and no post-hoc jump guesswork.
    if (name == "CanJumpInternal") {
        SeatRole role{};
        if (ManagedVehicle* vehicle = VehicleByOccupant(object, &role)) {
            SDK::ABPCharacter_Demo_C* occupant = SeatPawn(*vehicle, role);
            const bool actualJumpPress = occupant && occupant->bPressedJump;
            if (actualJumpPress) {
                if (gPackedSeatJumpHook.active &&
                    gPackedSeatJumpHook.occupant == occupant) {
                    gPackedSeatJumpHook.sawCanJumpInternal = true;
                }
                HandleSeatJumpPressed(*vehicle, role);
            }
            if (params) {
                auto* canJump = reinterpret_cast<SDK::Params::Character_CanJumpInternal*>(params);
                canJump->ReturnValue = false;
            }
            if (occupant && occupant->CharacterMovement) {
                occupant->CharacterMovement->Velocity.Z = 0.0f;
            }
            return true; // stock Character jump is impossible while seated
        }
        return false;
    }

    if (name == "InpAxisEvt_MoveForward_K2Node_InputAxisEvent_181") {
        if (ManagedVehicle* vehicle = VehicleByDriver(object)) {
            const auto* axis = params ? reinterpret_cast<
                const SDK::Params::BPCharacter_Demo_C_InpAxisEvt_MoveForward_K2Node_InputAxisEvent_181*>(params)
                : nullptr;
            vehicle->localForwardAxis = axis ? Clamp(axis->AxisValue, -1.0f, 1.0f) : 0.0f;
            vehicle->lastLocalForwardAxisAt = GetTickCount64() / 1000.0;
        }
        return false;
    }

    if (name == "InpAxisEvt_MoveRight_K2Node_InputAxisEvent_192") {
        if (ManagedVehicle* vehicle = VehicleByDriver(object)) {
            const auto* axis = params ? reinterpret_cast<
                const SDK::Params::BPCharacter_Demo_C_InpAxisEvt_MoveRight_K2Node_InputAxisEvent_192*>(params)
                : nullptr;
            vehicle->localRightAxis = axis ? Clamp(axis->AxisValue, -1.0f, 1.0f) : 0.0f;
            vehicle->lastLocalRightAxisAt = GetTickCount64() / 1000.0;
        }
        return false;
    }

    if (name == "ServerMove" || name == "ServerMoveDual" ||
        name == "ServerMoveDualHybridRootMotion" || name == "ServerMoveDualNoBase" ||
        name == "ServerMoveNoBase" || name == "ServerMoveOld" ||
        name == "ServerMovePacked") {
        // Jump is hooked from the ACTUAL client movement RPC. For every exposed
        // non-packed variant, consume FLAG_JumpPressed in chronological order
        // and CLEAR IT IN THE RPC PARAMS before UE executes the original move.
        // This is a true interception: stock Character jump logic never receives
        // the client's jump flag, while all other movement protocol data remains.
        SeatRole seatRole{};
        if (ManagedVehicle* occupiedVehicle = VehicleByOccupant(object, &seatRole)) {
            SDK::ABPCharacter_Demo_C* occupiedPawn = SeatPawn(*occupiedVehicle, seatRole);
            if (params && name == "ServerMove") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMove*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->CompressedMoveFlags);
            } else if (params && name == "ServerMoveDual") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDual*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->PendingFlags);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->NewFlags);
            } else if (params && name == "ServerMoveDualHybridRootMotion") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDualHybridRootMotion*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->PendingFlags);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->NewFlags);
            } else if (params && name == "ServerMoveDualNoBase") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDualNoBase*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->PendingFlags);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->NewFlags);
            } else if (params && name == "ServerMoveNoBase") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveNoBase*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->CompressedMoveFlags);
            } else if (params && name == "ServerMoveOld") {
                auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveOld*>(params);
                ConsumeCompressedSeatJumpFlag(*occupiedVehicle, seatRole, move->OldMoveFlags);
            } else if (name == "ServerMovePacked" && occupiedPawn &&
                       IsRemoteVanillaOccupant(*occupiedVehicle, seatRole)) {
                // Packed bits are private/opaque in this SDK. Open a synchronous
                // scope for the decoded nested CanJumpInternal UFunction. That
                // function is where the stock jump is rejected (ReturnValue=false).
                BeginPackedSeatJumpSuppression(
                    *occupiedVehicle, seatRole, occupiedPawn);
            }
            if (occupiedPawn && name != "ServerMovePacked") {
                occupiedPawn->bPressedJump = false;
                occupiedPawn->JumpForceTimeRemaining = 0.0f;
                if (occupiedPawn->CharacterMovement) {
                    occupiedPawn->CharacterMovement->Velocity.Z = 0.0f;
                }
            }
        }

        // Do not cancel the stock Character movement RPC. We intentionally let
        // UE decode even ServerMovePacked, then the fixed-step vehicle lane
        // reads the authoritative CharacterMovement.Acceleration. This catches
        // remote-client WASD without parsing a private packed bitstream.
        if (ManagedVehicle* vehicle = VehicleByDriver(object)) {
            const double now = GetTickCount64() / 1000.0;
            vehicle->lastRemoteMoveRpcAt = now;
            ++vehicle->remoteMovePacketCount;
            SDK::FVector accel{};
            std::uint32_t packedView = 0;
            bool decoded = false;
            bool hasView = false;
            if (params && name == "ServerMove") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMove*>(params);
                accel = move->InAccel;
                packedView = move->View;
                vehicle->lastRemoteMoveTimestamp = move->timestamp;
                vehicle->lastRemoteMovementMode = move->ClientMovementMode;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
                hasView = true;
            } else if (params && name == "ServerMoveDual") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDual*>(params);
                accel = move->InAccel;
                packedView = move->View;
                vehicle->lastRemoteMoveTimestamp = move->timestamp;
                vehicle->lastRemoteMovementMode = move->ClientMovementMode;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
                hasView = true;
            } else if (params && name == "ServerMoveDualHybridRootMotion") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDualHybridRootMotion*>(params);
                accel = move->InAccel;
                packedView = move->View;
                vehicle->lastRemoteMoveTimestamp = move->timestamp;
                vehicle->lastRemoteMovementMode = move->ClientMovementMode;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
                hasView = true;
            } else if (params && name == "ServerMoveDualNoBase") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveDualNoBase*>(params);
                accel = move->InAccel;
                packedView = move->View;
                vehicle->lastRemoteMoveTimestamp = move->timestamp;
                vehicle->lastRemoteMovementMode = move->ClientMovementMode;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
                hasView = true;
            } else if (params && name == "ServerMoveNoBase") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveNoBase*>(params);
                accel = move->InAccel;
                packedView = move->View;
                vehicle->lastRemoteMoveTimestamp = move->timestamp;
                vehicle->lastRemoteMovementMode = move->ClientMovementMode;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
                hasView = true;
            } else if (params && name == "ServerMoveOld") {
                const auto* move = reinterpret_cast<SDK::Params::Character_ServerMoveOld*>(params);
                accel = move->OldAccel;
                vehicle->lastRemoteMoveTimestamp = move->OldTimeStamp;
                vehicle->lastRemoteMovementMode = vehicle->driver
                    ? vehicle->driver->ReplicatedMovementMode : 0;
                vehicle->lastRemoteMoveTimestampValid = true;
                vehicle->lastRemoteTimestampAt = now;
                decoded = true;
            }
            if (decoded) {
                vehicle->lastRpcAccelerationWorld = accel;
                vehicle->lastRpcInputAt = now;
                vehicle->lastRpcViewYawValid = hasView;
                if (hasView) vehicle->lastRpcViewYaw = ViewYawFromPacked(packedView);
            }
        }
        return false;
    }

    if ((name == "PlayFromStart" || name == "Play" || name == "Reverse") &&
        IsManagedRouteTimeline(object)) {
        // Route timeline must never take ownership of a SEMOD-managed truck.
        return true;
    }

    ManagedVehicle* vehicle = VehicleByTruck(object);
    if (!vehicle) return false;
    if (gInternalVehicleCallDepth > 0 && name == "OnRep_Closed") {
        // The only trusted authored callback is the local authority-side door
        // RepNotify. No StartCar/MC_Brake/OpenDoors/CloseDoors route-facing
        // graph is ever entered for a managed vehicle.
        return false;
    }

    if (name == "ReceiveTick" || name == "StartCar" ||
        name == "OpenDoors" || name == "CloseDoors" || name == "OnRep_Closed" ||
        name == "MC_Brake" || name == "Move" || name == "GetPath" ||
        name == "MoveTruck__UpdateFunc" || name == "MoveTruck__FinishedFunc") {
        return true;
    }
    return false;
}

void DriveVehicleSystem::OnPostProcessEvent(
    SDK::UObject* object,
    SDK::UFunction*,
    const char* functionName) noexcept {
    if (!HookEnabled() || !object || !functionName) return;

    const std::string_view name(functionName);
    const bool isServerMove = name == "ServerMove" || name == "ServerMoveDual" ||
        name == "ServerMoveDualHybridRootMotion" || name == "ServerMoveDualNoBase" ||
        name == "ServerMoveNoBase" || name == "ServerMoveOld" ||
        name == "ServerMovePacked";
    if (!isServerMove) return;

    SeatRole role{};
    ManagedVehicle* vehicle = VehicleByOccupant(object, &role);
    if (!vehicle) {
        EndPackedSeatJumpSuppression(object);
        return;
    }
    SDK::ABPCharacter_Demo_C* occupant = SeatPawn(*vehicle, role);
    if (!occupant || !occupant->CharacterMovement) {
        EndPackedSeatJumpSuppression(object);
        return;
    }

    const double now = NowSeconds();
    if (role == SeatRole::Driver && name == "ServerMovePacked") {
        // Packed movement is opaque in this SDK dump. After UE decodes it, the
        // authoritative movement component exposes the driver acceleration.
        vehicle->lastRpcAccelerationWorld =
            occupant->CharacterMovement->GetCurrentAcceleration();
        vehicle->lastRpcViewYawValid = false;
        vehicle->lastRpcInputAt = now;
        vehicle->lastRemoteMovementMode = occupant->ReplicatedMovementMode;
    }

    // ServerMovePacked release/hold completion. The PRESS itself is intercepted
    // synchronously at nested CanJumpInternal; after the packed container has
    // processed all constituent moves, bPressedJump tells us whether the FINAL
    // move is still held. A press+release combined into one packed RPC keeps the
    // latch through that packet (because the press was seen) and clears it on
    // the immediately following no-jump packet; it can never toggle twice while
    // the same physical key hold is in progress.
    // CanJumpInternal is a Native BlueprintEvent and its generated wrapper
    // calls UObject::ProcessEvent, so a real packed Jump press is observed in
    // our nested hook before the stock jump can succeed.  Track whether THIS
    // packed RPC saw that decision point instead of relying only on bPressedJump:
    // UE may clear bPressedJump internally when JumpMaxHoldTime is zero even
    // while the key is still held.  Keeping the latch while CanJumpInternal was
    // seen prevents one held key from toggling +/-111 every network packet.
    const bool sawPackedJumpPress =
        gPackedSeatJumpHook.active &&
        gPackedSeatJumpHook.occupant == occupant &&
        gPackedSeatJumpHook.sawCanJumpInternal;
    const bool jumpStillHeld = occupant->bPressedJump;
    if (sawPackedJumpPress || jumpStillHeld) {
        // Fallback to final decoded bPressedJump as well; the latch makes this
        // idempotent if CanJumpInternal already performed the toggle.
        HandleSeatJumpPressed(*vehicle, role);
    } else {
        HandleSeatJumpReleased(*vehicle, role);
    }
    occupant->bPressedJump = false;
    occupant->JumpForceTimeRemaining = 0.0f;
    occupant->CharacterMovement->Velocity.Z = 0.0f;

    // Close the synchronous packed-RPC marker after all constituent moves have
    // been decoded. No Character jump settings were modified by this marker.
    EndPackedSeatJumpSuppression(object);

    if (!IsRemoteVanillaOccupant(*vehicle, role)) return;

    // Stock ServerMove is still allowed for ACK protocol/input transport. Repair
    // only the SERVER copy to its calibrated local seat; propulsion reads axes
    // exclusively when role==Driver, so a passenger can never steer/accelerate.
    SetSeatTransform(*vehicle, role);
}



} // namespace semod
