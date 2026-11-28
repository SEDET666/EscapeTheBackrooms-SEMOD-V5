#include "NativeInvoker.h"

#include "Console.h"
#include "WorldResolver.h"

#include "AdvancedSessions_classes.hpp"
#include "AdvancedSessions_structs.hpp"
#include "AdvancedSteamSessions_classes.hpp"
#include "CoreUObject_classes.hpp"
#include "CoreUObject_structs.hpp"
#include "Engine_classes.hpp"
#include "Engine_structs.hpp"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace semod::native {
namespace {

struct CachedAsset final {
    SDK::UObject* object = nullptr;
    int index = -1;
    SDK::FName name{};
};

// UE can collect Blueprint packages on travel. Check the slot before reading
// a cached pointer; process-lifetime raw pointers can become unrelated objects.
bool IsCachedAssetLive(const CachedAsset& asset, bool requireClass) noexcept {
    __try {
        auto* objects = SDK::UObject::GObjects.GetTypedPtr();
        if (!objects || asset.index < 0 || asset.index >= objects->Num() ||
            objects->GetByIndex(asset.index) != asset.object || !asset.object) return false;
        const SDK::UObject* object = asset.object;
        return object->Name.ComparisonIndex == asset.name.ComparisonIndex &&
            object->Name.Number == asset.name.Number &&
            !(object->Flags & SDK::EObjectFlags::BeginDestroyed) &&
            !(object->Flags & SDK::EObjectFlags::FinishDestroyed) &&
            (!requireClass || object->HasTypeFlag(SDK::EClassCastFlags::Class));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

class SpawnTiming final {
public:
    explicit SpawnTiming(const std::string& path) : path_(path) {}
    ~SpawnTiming() {
        const double elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start_).count();
        if (elapsed >= 16.0) LogWarning(
            "[Performance] spawn '%s': load=%.3f ms, construction=%.3f ms, total=%.3f ms.",
            path_.c_str(), loadMs, elapsed - loadMs, elapsed);
    }
    void Loaded() {
        loadMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start_).count();
    }
private:
    const std::string& path_;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    double loadMs = 0.0;
};

std::mutex gAssetCacheMutex;
std::unordered_map<std::string, CachedAsset> gClassCache;
std::unordered_map<std::string, CachedAsset> gObjectCache;

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring out(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), out.data(), required) != required) {
        return {};
    }
    return out;
}

SDK::UFunction* Function(SDK::UObject* object, const char* name) noexcept {
    if (!object || !object->Class || !name || !*name) return nullptr;

    // Generated Blueprint wrappers normally ask the concrete class first, but
    // interface functions such as InteractableInterface.OnActorUsed may be
    // implemented several levels above the generated class. Walk the complete
    // class chain before trying the known interface owner. This keeps the
    // generic native invoker useful for Blueprint overrides without assuming
    // that Class->GetName() is the function's declaring owner.
    for (SDK::UStruct* type = object->Class; type; type = type->Super) {
        if (auto* function = object->Class->GetFunction(type->GetName(), name)) {
            return function;
        }
    }
    if (auto* function = object->Class->GetFunction("InteractableInterface", name)) {
        return function;
    }
    return nullptr;
}


SDK::FProperty* Property(SDK::UObject* object, const char* name) noexcept {
    if (!object || !object->Class || !name || !*name) return nullptr;
    for (SDK::UStruct* type = object->Class; type; type = type->Super) {
        for (SDK::FField* field = type->ChildProperties; field; field = field->Next) {
            if (field->Name.ToString() == name) {
                return static_cast<SDK::FProperty*>(field);
            }
        }
    }
    return nullptr;
}

bool IsClassNamed(const SDK::AActor* actor, const std::string& className) noexcept {
    if (!actor || !actor->Class || className.empty()) return false;
    for (SDK::UStruct* type = actor->Class; type; type = type->Super) {
        const std::string name = type->GetName();
        if (name == className || name.find(className) != std::string::npos) return true;
    }
    return false;
}

} // namespace

SDK::UWorld* World() noexcept {
    return semod::world::CurrentGameWorld();
}

std::vector<PlayerHandle> Players(SDK::UWorld* world) noexcept {
    std::vector<PlayerHandle> result;
    if (!world) return result;

    SDK::APlayerController* localController = nullptr;
    SDK::APawn* localPawn = nullptr;
    if (world->OwningGameInstance &&
        world->OwningGameInstance->LocalPlayers.Num() > 0 &&
        world->OwningGameInstance->LocalPlayers.IsValidIndex(0)) {
        SDK::ULocalPlayer* local = world->OwningGameInstance->LocalPlayers[0];
        if (local) {
            localController = local->PlayerController;
            localPawn = localController ? localController->AcknowledgedPawn : nullptr;
        }
    }

    SDK::AGameStateBase* gameState = world->GameState;
    if (gameState) {
        const int count = gameState->PlayerArray.Num();
        for (int i = 0; i < count; ++i) {
            SDK::APlayerState* state = gameState->PlayerArray.IsValidIndex(i)
                ? gameState->PlayerArray[i]
                : nullptr;
            if (!state || state->IsDefaultObject() || state->bActorIsBeingDestroyed) {
                continue;
            }
            SDK::APawn* pawn = state->PawnPrivate;
            SDK::APlayerController* controller = nullptr;
            // Resolve the controller from the Pawn's Controller field whenever
            // possible; this is a direct SDK field read and needs no wrapper.
            if (pawn && pawn->Controller &&
                pawn->Controller->IsA(SDK::APlayerController::StaticClass())) {
                controller = static_cast<SDK::APlayerController*>(pawn->Controller);
            }
            if (!controller && state->Owner &&
                state->Owner->IsA(SDK::APlayerController::StaticClass())) {
                controller = static_cast<SDK::APlayerController*>(state->Owner);
            }
            const bool isLocal =
                (localController && controller == localController) ||
                (localPawn && pawn == localPawn);
            result.push_back({
                static_cast<int>(result.size()), state, pawn, controller, isLocal});
        }
    }

    if (result.empty() && (localController || localPawn)) {
        result.push_back({0,
            localController ? localController->PlayerState : nullptr,
            localPawn,
            localController,
            true});
    }

    // Keep the local player at index 0, matching SEMOD's historical API and
    // the Python UI/OpenClaw contract.
    auto localIt = std::find_if(
        result.begin(), result.end(), [](const PlayerHandle& p) { return p.local; });
    if (localIt != result.end() && localIt != result.begin()) {
        std::iter_swap(result.begin(), localIt);
    }
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i].index = static_cast<int>(i);
    }
    return result;
}

PlayerHandle Player(SDK::UWorld* world, int index) noexcept {
    const auto players = Players(world);
    if (index < 0 || index >= static_cast<int>(players.size())) return {};
    return players[static_cast<std::size_t>(index)];
}

PlayerHandle LocalPlayer(SDK::UWorld* world) noexcept {
    const auto players = Players(world);
    for (const auto& player : players) {
        if (player.local) return player;
    }
    return players.empty() ? PlayerHandle{} : players.front();
}


std::vector<SDK::AActor*> WorldActors(SDK::UWorld* world) noexcept {
    std::vector<SDK::AActor*> result;
    if (!world) return result;
    const int levelCount = std::clamp(world->Levels.Num(), 0, 4096);
    for (int levelIndex = 0; levelIndex < levelCount; ++levelIndex) {
        if (!world->Levels.IsValidIndex(levelIndex)) continue;
        SDK::ULevel* level = world->Levels[levelIndex];
        if (!level || level->OwningWorld != world) continue;
        const int actorCount = std::clamp(level->Actors.Num(), 0, 1000000);
        for (int actorIndex = 0; actorIndex < actorCount; ++actorIndex) {
            if (!level->Actors.IsValidIndex(actorIndex)) continue;
            SDK::AActor* actor = level->Actors[actorIndex];
            if (IsLiveActor(actor, world)) result.push_back(actor);
        }
    }
    return result;
}

std::vector<SDK::AActor*> FindActorsByClassName(
    SDK::UWorld* world,
    const std::string& className) noexcept {
    std::vector<SDK::AActor*> result;
    for (SDK::AActor* actor : WorldActors(world)) {
        if (IsClassNamed(actor, className)) result.push_back(actor);
    }
    return result;
}

SDK::AActor* FindFirstActorByClassName(
    SDK::UWorld* world,
    const std::string& className) noexcept {
    for (SDK::AActor* actor : WorldActors(world)) {
        if (IsClassNamed(actor, className)) return actor;
    }
    return nullptr;
}

SDK::UClass* LoadClass(const std::string& objectPath) noexcept {
    if (objectPath.empty()) return nullptr;
    {
        std::lock_guard<std::mutex> lock(gAssetCacheMutex);
        const auto it = gClassCache.find(objectPath);
        if (it != gClassCache.end()) {
            if (IsCachedAssetLive(it->second, true)) return static_cast<SDK::UClass*>(it->second.object);
            gClassCache.erase(it);
        }
    }

    std::string normalized = objectPath;
    if (normalized.rfind("BlueprintGeneratedClass ", 0) == 0) {
        normalized.erase(0, std::strlen("BlueprintGeneratedClass "));
    } else if (normalized.rfind("Class ", 0) == 0) {
        normalized.erase(0, std::strlen("Class "));
    }
    if (!normalized.empty() && normalized.front() == '\'' && normalized.back() == '\'') {
        normalized = normalized.substr(1, normalized.size() - 2);
    }
    if (normalized.empty()) return nullptr;

    // Complete paths are resolved by UE's object hash in LoadClassAsset. The
    // dumper's FindClass performs a linear GObjects scan and cannot match a
    // bare /Game/... path against its "BlueprintGeneratedClass ..." full name.
    if (normalized.front() != '/') {
        if (auto* loaded = SDK::UObject::FindClassFast(normalized)) {
            std::lock_guard<std::mutex> lock(gAssetCacheMutex);
            gClassCache[objectPath] = {loaded, loaded->Index, loaded->Name};
            return loaded;
        }
        return nullptr;
    }

    const std::wstring wide = Utf8ToWide(normalized);
    if (wide.empty()) return nullptr;
    SDK::FString path(wide.c_str());
    SDK::FSoftClassPath softPath = SDK::UKismetSystemLibrary::MakeSoftClassPath(path);
    SDK::TSoftClassPtr<SDK::UClass> softClass{};
    softClass.ObjectID.AssetPathName = softPath.AssetPathName;
    softClass.ObjectID.SubPathString = softPath.SubPathString;
    SDK::UClass* loaded = SDK::UKismetSystemLibrary::LoadClassAsset_Blocking(softClass);
    if (loaded) {
        std::lock_guard<std::mutex> lock(gAssetCacheMutex);
        gClassCache[objectPath] = {loaded, loaded->Index, loaded->Name};
    }
    return loaded;
}

SDK::UObject* LoadObject(const std::string& objectPath) noexcept {
    if (objectPath.empty()) return nullptr;
    {
        std::lock_guard<std::mutex> lock(gAssetCacheMutex);
        const auto it = gObjectCache.find(objectPath);
        if (it != gObjectCache.end()) {
            if (IsCachedAssetLive(it->second, false)) return it->second.object;
            gObjectCache.erase(it);
        }
    }
    std::string normalized = objectPath;
    const auto prefix = normalized.find(' ');
    if (prefix != std::string::npos && normalized.front() != '/') normalized.erase(0, prefix + 1);
    if (normalized.size() >= 2 && normalized.front() == '\'' && normalized.back() == '\'') {
        normalized = normalized.substr(1, normalized.size() - 2);
    }
    if (normalized.empty()) return nullptr;
    if (normalized.front() != '/') {
        SDK::UObject* object = SDK::UObject::FindObjectFast<SDK::UObject>(normalized);
        if (object) {
            std::lock_guard<std::mutex> lock(gAssetCacheMutex);
            gObjectCache[objectPath] = {object, object->Index, object->Name};
        }
        return object;
    }
    const std::wstring wide = Utf8ToWide(normalized);
    if (wide.empty()) return nullptr;
    SDK::FString path(wide.c_str());
    SDK::FSoftObjectPath softPath = SDK::UKismetSystemLibrary::MakeSoftObjectPath(path);
    SDK::TSoftObjectPtr<SDK::UObject> softObject{};
    softObject.ObjectID.AssetPathName = softPath.AssetPathName;
    softObject.ObjectID.SubPathString = softPath.SubPathString;
    SDK::UObject* loaded = SDK::UKismetSystemLibrary::LoadAsset_Blocking(softObject);
    if (loaded) {
        std::lock_guard<std::mutex> lock(gAssetCacheMutex);
        gObjectCache[objectPath] = {loaded, loaded->Index, loaded->Name};
    }
    return loaded;
}

SDK::AActor* SpawnActor(
    SDK::UWorld* world,
    const std::string& classPath,
    const SDK::FVector& location,
    const SDK::FRotator& rotation,
    const SDK::FVector& scale,
    SDK::AActor* owner) noexcept {
    if (!world) return nullptr;
    SpawnTiming timing(classPath);
    SDK::UClass* actorClass = LoadClass(classPath);
    timing.Loaded();
    if (!actorClass) {
        LogWarning("Native spawn could not load Actor class: %s", classPath.c_str());
        return nullptr;
    }
    SDK::FTransform transform = SDK::UKismetMathLibrary::MakeTransform(
        location, rotation, scale);
    SDK::AActor* actor = SDK::UGameplayStatics::BeginDeferredActorSpawnFromClass(
        world,
        actorClass,
        transform,
        SDK::ESpawnActorCollisionHandlingMethod::AlwaysSpawn,
        owner);
    if (!actor) return nullptr;
    return SDK::UGameplayStatics::FinishSpawningActor(actor, transform);
}

bool InvokeRaw(SDK::UObject* object, const char* functionName, void* params) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    object->ProcessEvent(function, params);
    return true;
}

bool InvokeNoArgs(SDK::UObject* object, const char* functionName) noexcept {
    return InvokeRaw(object, functionName, nullptr);
}

bool InvokeBool(SDK::UObject* object, const char* functionName, bool value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { bool Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool InvokeFloat(SDK::UObject* object, const char* functionName, float value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { float Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool InvokeInt(SDK::UObject* object, const char* functionName, int value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { int Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool InvokeString(SDK::UObject* object, const char* functionName, const std::string& value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    // Dumper's FString is a view, so its UTF-16 storage must outlive ProcessEvent.
    const std::wstring wide = Utf8ToWide(value);
    struct Params { SDK::FString Value; } params{SDK::FString(wide.c_str())};
    object->ProcessEvent(function, &params);
    return true;
}


bool InvokeVector(SDK::UObject* object, const char* functionName, const SDK::FVector& value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { SDK::FVector Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool InvokeRotator(SDK::UObject* object, const char* functionName, const SDK::FRotator& value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { SDK::FRotator Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool InvokeObject(SDK::UObject* object, const char* functionName, SDK::UObject* value) noexcept {
    SDK::UFunction* function = Function(object, functionName);
    if (!function) return false;
    struct Params { SDK::UObject* Value; } params{value};
    object->ProcessEvent(function, &params);
    return true;
}

bool GetBoolProperty(SDK::UObject* object, const char* propertyName, bool* value) noexcept {
    if (!value) return false;
    SDK::FProperty* base = Property(object, propertyName);
    if (!base || !base->ClassPrivate || base->ClassPrivate->Name.ToString() != "BoolProperty") return false;
    auto* property = static_cast<SDK::FBoolProperty*>(base);
    const auto* address = reinterpret_cast<const std::uint8_t*>(object) + property->Offset + property->ByteOffset;
    *value = (*address & property->ByteMask) != 0;
    return true;
}

bool SetBoolProperty(SDK::UObject* object, const char* propertyName, bool value) noexcept {
    SDK::FProperty* base = Property(object, propertyName);
    if (!base || !base->ClassPrivate || base->ClassPrivate->Name.ToString() != "BoolProperty") return false;
    auto* property = static_cast<SDK::FBoolProperty*>(base);
    auto* address = reinterpret_cast<std::uint8_t*>(object) + property->Offset + property->ByteOffset;
    if (value) *address |= property->ByteMask;
    else *address &= static_cast<std::uint8_t>(~property->ByteMask);
    return true;
}

bool GetFloatProperty(SDK::UObject* object, const char* propertyName, float* value) noexcept {
    if (!value) return false;
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate || property->ClassPrivate->Name.ToString() != "FloatProperty") return false;
    *value = *reinterpret_cast<float*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset);
    return true;
}

bool SetFloatProperty(SDK::UObject* object, const char* propertyName, float value) noexcept {
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate || property->ClassPrivate->Name.ToString() != "FloatProperty") return false;
    *reinterpret_cast<float*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset) = value;
    return true;
}

bool GetIntProperty(SDK::UObject* object, const char* propertyName, int* value) noexcept {
    if (!value) return false;
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate) return false;
    const std::string type = property->ClassPrivate->Name.ToString();
    if (type != "IntProperty" && type != "Int32Property" && type != "EnumProperty" && type != "ByteProperty") return false;
    if (property->ElementSize == 1) *value = *reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset);
    else *value = *reinterpret_cast<std::int32_t*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset);
    return true;
}

bool SetIntProperty(SDK::UObject* object, const char* propertyName, int value) noexcept {
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate) return false;
    const std::string type = property->ClassPrivate->Name.ToString();
    if (type != "IntProperty" && type != "Int32Property" && type != "EnumProperty" && type != "ByteProperty") return false;
    if (property->ElementSize == 1) *reinterpret_cast<std::uint8_t*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset) = static_cast<std::uint8_t>(value);
    else *reinterpret_cast<std::int32_t*>(reinterpret_cast<std::uint8_t*>(object) + property->Offset) = value;
    return true;
}

bool GetObjectProperty(SDK::UObject* object, const char* propertyName, SDK::UObject** value) noexcept {
    if (!value) return false;
    *value = nullptr;
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate) return false;
    const std::string type = property->ClassPrivate->Name.ToString();
    if (type != "ObjectProperty" && type != "ObjectPropertyBase" &&
        type != "WeakObjectProperty" && type != "ClassProperty") return false;
    *value = *reinterpret_cast<SDK::UObject**>(
        reinterpret_cast<std::uint8_t*>(object) + property->Offset);
    return true;
}

bool SetObjectProperty(SDK::UObject* object, const char* propertyName, SDK::UObject* value) noexcept {
    SDK::FProperty* property = Property(object, propertyName);
    if (!property || !property->ClassPrivate) return false;
    const std::string type = property->ClassPrivate->Name.ToString();
    if (type != "ObjectProperty" && type != "ObjectPropertyBase" &&
        type != "WeakObjectProperty" && type != "ClassProperty") return false;
    *reinterpret_cast<SDK::UObject**>(
        reinterpret_cast<std::uint8_t*>(object) + property->Offset) = value;
    return true;
}

bool CrosshairTrace(
    const PlayerHandle& player,
    float maxDistance,
    SDK::FHitResult* outHit) noexcept {
    if (!outHit) return false;
    *outHit = SDK::FHitResult{};
    if (!player.controller) return false;
    SDK::APlayerCameraManager* camera = player.controller->PlayerCameraManager;
    if (!camera) return false;

    // Match BP_SEFREEOCM.射线检测_Interact exactly: deproject the viewport
    // centre, start at the camera location, then trace 10,000 units (or the
    // caller-provided distance) using TraceTypeQuery1 and complex tracing.
    int viewportX = 0;
    int viewportY = 0;
    player.controller->GetViewportSize(&viewportX, &viewportY);
    SDK::FVector deprojectLocation{};
    SDK::FVector direction{};
    const bool deprojected = viewportX > 0 && viewportY > 0 &&
        player.controller->DeprojectScreenPositionToWorld(
            static_cast<float>(viewportX) * 0.5f,
            static_cast<float>(viewportY) * 0.5f,
            &deprojectLocation, &direction);
    if (!deprojected) {
        direction = SDK::UKismetMathLibrary::GetForwardVector(camera->GetCameraRotation());
    }

    const SDK::FVector start = camera->GetCameraLocation();
    const SDK::FVector end{
        start.X + direction.X * maxDistance,
        start.Y + direction.Y * maxDistance,
        start.Z + direction.Z * maxDistance};
    SDK::TArray<SDK::AActor*> ignore;
    if (player.pawn) ignore.Add(player.pawn);
    const SDK::FLinearColor transparent{};
    return SDK::UKismetSystemLibrary::LineTraceSingle(
        player.controller,
        start,
        end,
        SDK::ETraceTypeQuery::TraceTypeQuery1,
        true,
        ignore,
        SDK::EDrawDebugTrace::None,
        outHit,
        true,
        transparent,
        transparent,
        0.0f);
}

SDK::AActor* CrosshairHitActor(
    const PlayerHandle& player,
    float maxDistance) noexcept {
    SDK::FHitResult hit{};
    return CrosshairTrace(player, maxDistance, &hit) ? hit.Actor.Get() : nullptr;
}

std::string ObjectName(const SDK::UObject* object) noexcept {
    return object ? object->GetName() : std::string{};
}

std::string ClassPath(const SDK::UObject* object) noexcept {
    return object && object->Class ? object->Class->GetFullName() : std::string{};
}

std::string PlayerName(const PlayerHandle& player) noexcept {
    if (player.state) {
        const std::string privateName = player.state->PlayerNamePrivate.ToString();
        if (!privateName.empty()) return privateName;
        return player.state->GetPlayerName().ToString();
    }
    return player.pawn ? player.pawn->GetName() : "Player";
}

std::string SteamId(const PlayerHandle& player) noexcept {
    if (!player.state) return {};
    SDK::FBPUniqueNetId uniqueId{};
    SDK::UAdvancedSessionsLibrary::GetUniqueNetIDFromPlayerState(
        player.state, &uniqueId);
    SDK::FString value;
    SDK::UAdvancedSessionsLibrary::UniqueNetIdToString(uniqueId, &value);
    const std::string steamId = value.ToString();
    if (!steamId.empty() && steamId != "INVALID" && steamId != "ERROR") {
        // Advanced Sessions may append subsystem/session data after the
        // canonical SteamID64. SEMOD displays and persists only the first
        // 17 decimal digits, matching the original widget contract.
        std::string canonical;
        canonical.reserve(17);
        for (const char ch : steamId) {
            if (ch < '0' || ch > '9') break;
            canonical.push_back(ch);
            if (canonical.size() == 17) break;
        }
        return canonical.size() == 17 ? canonical : steamId;
    }
    // Preserve a session-stable fallback for offline/LAN players that do not
    // have a valid OnlineSubsystem UniqueNetId.
    return std::to_string(player.state->PlayerId);
}

std::string SteamName(const PlayerHandle& player) noexcept {
    if (!player.state) return PlayerName(player);
    SDK::FBPUniqueNetId uniqueId{};
    SDK::UAdvancedSessionsLibrary::GetUniqueNetIDFromPlayerState(
        player.state, &uniqueId);
    const std::string persona =
        SDK::UAdvancedSteamFriendsLibrary::GetSteamPersonaName(uniqueId).ToString();
    if (!persona.empty() && persona != "Unknown" && persona != "[unknown]") {
        return persona;
    }
    return PlayerName(player);
}

bool IsLiveActor(SDK::AActor* actor, SDK::UWorld* world) noexcept {
    return actor && world && !actor->IsDefaultObject() &&
           !actor->bActorIsBeingDestroyed && semod::world::ActorWorld(actor) == world;
}

} // namespace semod::native
