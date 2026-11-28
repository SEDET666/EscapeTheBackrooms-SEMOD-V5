#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace SDK {
class UObject;
class UFunction;
class UWorld;
class FProperty;
class FField;
}

namespace semod {

using ProcessEventFunction = void(__fastcall*)(
    const SDK::UObject*, SDK::UFunction*, void*);


// UE4.27 Blueprint VM call-frame ABI used by ProcessLocalScriptFunction.
// These offsets are pinned to the target EscapeTheBackrooms build and are
// compile-time guarded so an SDK/layout drift cannot silently corrupt memory.
struct FOutParmRec final {
    SDK::FProperty* Property;
    std::uint8_t* PropAddr;
    FOutParmRec* NextOutParm;
};
static_assert(sizeof(FOutParmRec) == 0x18);

struct alignas(8) FFrame final {
    char Pad_FOutputDevice[0x10];        // 0x00
    SDK::UFunction* Node;                // 0x10
    SDK::UObject* Object;                // 0x18
    std::uint8_t* Code;                  // 0x20
    std::uint8_t* Locals;                // 0x28
    SDK::FProperty* MostRecentProperty;  // 0x30
    std::uint8_t* MostRecentPropertyAddress; // 0x38
    char Pad_FlowStack[0x30];            // 0x40-0x6F
    FFrame* PreviousFrame;               // 0x70
    FOutParmRec* OutParms;               // 0x78
    SDK::FField* PropertyChainForCompiledIn; // 0x80
    SDK::UFunction* CurrentNativeFunction;   // 0x88
};
static_assert(offsetof(FFrame, Node) == 0x10);
static_assert(offsetof(FFrame, Locals) == 0x28);
static_assert(offsetof(FFrame, MostRecentProperty) == 0x30);
static_assert(offsetof(FFrame, PreviousFrame) == 0x70);
static_assert(offsetof(FFrame, OutParms) == 0x78);
static_assert(offsetof(FFrame, PropertyChainForCompiledIn) == 0x80);
static_assert(offsetof(FFrame, CurrentNativeFunction) == 0x88);

using ProcessLocalScriptFunction_t = void(__fastcall*)(
    SDK::UObject* Context, FFrame* Stack, void* Result);

// UFunction::Invoke dispatches non-native Blueprint functions through the
// shared UFunction::ExecFunction target (UObject::ProcessInternal).  Hooking
// that target lets the Debug page see/block Blueprint function calls that are
// invoked from inside another Blueprint VM frame and therefore never traverse
// UObject::ProcessEvent.
using ProcessInternalFunction_t = void(__fastcall*)(
    SDK::UObject* Context, FFrame* Stack, void* Result);

// Native UFunction::ExecFunction uses the same three-argument ABI as the
// generated SDK's FNativeFuncPtr.  Unlike ProcessEvent, this entry point is
// also used for reflected calls made from inside native/Blueprint code, so it
// is the common observation point for calls that never re-enter ProcessEvent.
using NativeExecFunction_t = void (*)(void* Context, void* TheStack, void* Result);

// Preclassified hot-path flags resolved once per UFunction by FunctionHook.
// Modules/GameThreadDispatcher use these bits to avoid strcmp/GetName/world
// scans for unrelated ProcessEvent traffic.
enum FunctionEventFlag : std::uint32_t {
    FunctionEventNone = 0u,
    FunctionEventReceiveTick = 1u << 0,
    FunctionEventRuntimeCandidate = 1u << 1,
    FunctionEventWorldLifecycle = 1u << 2,
    FunctionEventCameraFrame = 1u << 3,
    // Claimed by the off-thread runtime wake scheduler. Only one ProcessEvent
    // receives this bit per wake interval, so persistent lifecycle work can run
    // on maps without local Blueprint Tick without restoring the all-event tax.
    FunctionEventRuntimeWake = 1u << 4,
    // Drive system only: classified once, but ignored globally unless a managed
    // truck/driver is active. This keeps remote Character.ServerMove RPCs off
    // the dispatcher hot path during normal gameplay.
    FunctionEventDrive = 1u << 5,
    // Server -> owning-client movement correction / teleport RPCs and local
    // replicated-movement notify functions. Used by the optional packet-block
    // feature to return before UE applies authoritative position updates.
    FunctionEventServerMovementUpdate = 1u << 6,
    // Subset of the server-movement flag for replication notifies. These are
    // broadcast to many replicated actors, so the blocker must additionally
    // require a locally controlled Pawn before swallowing them.
    FunctionEventServerMovementRepNotify = 1u << 7,
    // Subset for Engine.Character.ClientMoveResponsePacked. Packed responses
    // carry both normal ACKs and authoritative corrections, so this path must
    // decode the tiny response header instead of swallowing every packet.
    FunctionEventServerMovementPackedResponse = 1u << 8,
    // Smooth Sync server -> client transform state / teleport RPCs. These are
    // a separate transport from CharacterMovement and ReplicatedMovement;
    // blocking them is required when a server SetActorLocation is forwarded by
    // the SmoothSync component rather than UE's stock movement correction.
    FunctionEventServerMovementSmoothSync = 1u << 9,
    // Anti-lag functions are classified once by FName and then handled without
    // string work on either ProcessEvent or ProcessLocalScriptFunction.
    FunctionEventAntiLagCandidate = 1u << 10,
    FunctionEventAntiLagCensorProfanity = 1u << 11,
    // Logical StringTable clear: when self anti-lag is enabled, the profanity
    // table's GetKeysFromStringTable call returns an empty array without
    // mutating opaque FStringTable shared-pointer internals.
    FunctionEventAntiLagStringTableKeys = 1u << 12,
    // Inventory-abuse crash/freeze protection. SaveInventory and DropAll are
    // classified once per FName so the disabled feature adds no string work.
    FunctionEventLobbyFreezeCandidate = 1u << 13,
    FunctionEventLobbyFreezeSaveInventory = 1u << 14,
    FunctionEventLobbyFreezeDropAll = 1u << 15,
    FunctionEventBeginPlay = 1u << 16,
};

// Equivalent to SEMOD_EX's FunctionEvent.  Keep this POD-only because it is
// transferred through Windows SEH boundaries.
struct FunctionEvent final {
    const SDK::UObject* context = nullptr;
    SDK::UFunction* function = nullptr;
    void* params = nullptr;
    ProcessEventFunction original = nullptr;
    // Borrowed from FunctionHook's thread-local UFunction name cache. These
    // pointers remain valid across nested ProcessEvent calls and remove the
    // duplicate GetFullName/GetName allocations previously performed by the
    // dispatcher and NativeRuntime.
    const char* functionFullName = nullptr;
    const char* functionName = nullptr;
    std::uint32_t functionFlags = FunctionEventNone;
    SDK::UWorld* postWorld = nullptr;
    bool cancel = false;
    bool runPostHook = false;
    bool originalSucceeded = false;
    DWORD hookExceptionCode = 0;
    DWORD moduleExceptionCode = 0;
    DWORD originalExceptionCode = 0;
    DWORD postExceptionCode = 0;
};

using FunctionHookEvent = FunctionEvent;
using FunctionHookStage = void (*)(FunctionEvent* event);

// Direct native migration of SEMOD_EX FunctionHook.cpp.
//
// Runtime flow:
//   Hooks::Initialize -> FunctionHook::Initialize -> MH_CreateHook
//   Hooks::Initialize -> FunctionHook::Enable -> MH_EnableHook
//   hkProcessEvent -> SafeRunModuleHook
//   hkProcessEvent -> SafeCallProcessEvent
//   hkProcessEvent -> SafeRunPostProcessEventHook
//
// Every ProcessEvent follows SEMOD_EX's explicit SafeRunModuleHook ->
// SafeCallProcessEvent chain. Function flags only decide whether Modules has
// work to do; they never bypass original-call protection. Functions containing
// __try use POD locals only, avoiding MSVC C2712.
class FunctionHook final {
public:
    static bool Initialize(
        void* processEventTarget,
        std::string* error = nullptr) noexcept;
    static bool Enable(std::string* error = nullptr) noexcept;
    static void Shutdown() noexcept;
    static bool IsEnabled() noexcept;
    static void* Target() noexcept;
    static ProcessEventFunction Original() noexcept;

    // Lightweight wake flag shared with the dispatcher. This is checked on the
    // global ProcessEvent hot path so a queued IPC command can use the next game
    // callback even on maps where the local controller emits no Blueprint Tick.
    static void RequestDispatchWake() noexcept;
    static void ClearDispatchWake() noexcept;
    static bool DispatchWakeRequested() noexcept;

    // Blocks server-authored local movement corrections/teleports before the
    // corresponding UE UFunction body executes. This is a process-wide
    // atomic toggle and adds no UObject scan or string formatting to the hot path.
    static void SetServerMovementBlockEnabled(bool enabled) noexcept;
    static bool ServerMovementBlockEnabled() noexcept;
    static std::uint64_t ServerMovementBlockedCount() noexcept;
    static std::uint64_t ServerMovementReassertCount() noexcept;
    static std::uint64_t ServerMovementReassertFailureCount() noexcept;

    // Blocks malicious oversized inventory-save/drop-all Blueprint calls that
    // can stall/crash the room. The desired state is persisted by NativeRuntime.
    static void SetLobbyFreezeProtectionEnabled(bool enabled) noexcept;
    static bool LobbyFreezeProtectionEnabled() noexcept;
    static std::uint64_t LobbyFreezeBlockedCount() noexcept;

    // Anti-lag shared mode owns the internal Blueprint-VM hook only while the
    // toggle is enabled. ProcessEvent is already globally hooked by SEMOD; its
    // anti-lag branch is entered only for preclassified candidate UFunctions.
    static bool SetAntiLagSharedEnabled(
        bool enabled, std::string* error = nullptr) noexcept;
    static bool AntiLagSharedEnabled() noexcept;
    static bool ProcessLocalScriptHookEnabled() noexcept;

    // Debug Blueprint-VM observation.  `seedFunction` may be a selected
    // non-native Blueprint UFunction; when supplied its ExecFunction pointer is
    // used as the strongest ProcessInternal candidate before the fallback scan.
    static bool SetDebugBlueprintVmEnabled(
        bool enabled,
        SDK::UFunction* seedFunction = nullptr,
        std::string* error = nullptr) noexcept;
    static bool DebugBlueprintVmEnabled() noexcept;
    static bool ProcessInternalHookEnabled() noexcept;

    // Native ExecFunction wrappers are installed and removed incrementally on
    // the game thread.  `budget` is an object-table slice, not a time budget;
    // callers should invoke this from the normal game-thread pump.
    static void PumpNativeExecHooks(std::uint32_t budget = 96) noexcept;

    static std::uint64_t AntiLagNormalBlockedCount() noexcept;
    static std::uint64_t AntiLagLocalBlockedCount() noexcept;
    static std::uint64_t AntiLagCensorBypassCount() noexcept;

    static void SetAntiLagSelfEnabled(bool enabled) noexcept;
    static bool AntiLagSelfEnabled() noexcept;
    static void SetAntiLagProfanityTableNames(
        std::int32_t primaryComparisonIndex, std::uint32_t primaryNumber,
        std::int32_t secondaryComparisonIndex, std::uint32_t secondaryNumber) noexcept;

    static void __fastcall hkProcessLocalScriptFunction(
        SDK::UObject* Context, FFrame* Stack, void* Result) noexcept;

    static void __fastcall hkProcessInternal(
        SDK::UObject* Context, FFrame* Stack, void* Result) noexcept;

    static void __fastcall hkProcessEvent(
        const SDK::UObject* context,
        SDK::UFunction* function,
        void* params) noexcept;
};

} // namespace semod
