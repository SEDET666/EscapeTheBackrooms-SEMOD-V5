#pragma once

#include <string>
#include <vector>

namespace SDK {
class AActor;
class APawn;
class APlayerController;
class APlayerState;
class UClass;
class UObject;
class UWorld;
struct FVector;
struct FRotator;
struct FTransform;
struct FHitResult;
}

namespace semod::native {

struct PlayerHandle final {
    int index = -1;
    SDK::APlayerState* state = nullptr;
    SDK::APawn* pawn = nullptr;
    SDK::APlayerController* controller = nullptr;
    bool local = false;
};

SDK::UWorld* World() noexcept;
std::vector<PlayerHandle> Players(SDK::UWorld* world) noexcept;
PlayerHandle Player(SDK::UWorld* world, int index) noexcept;
PlayerHandle LocalPlayer(SDK::UWorld* world) noexcept;

SDK::UClass* LoadClass(const std::string& objectPath) noexcept;
SDK::UObject* LoadObject(const std::string& objectPath) noexcept;
std::vector<SDK::AActor*> WorldActors(SDK::UWorld* world) noexcept;
SDK::AActor* FindFirstActorByClassName(SDK::UWorld* world, const std::string& className) noexcept;
std::vector<SDK::AActor*> FindActorsByClassName(SDK::UWorld* world, const std::string& className) noexcept;

SDK::AActor* SpawnActor(
    SDK::UWorld* world,
    const std::string& classPath,
    const SDK::FVector& location,
    const SDK::FRotator& rotation,
    const SDK::FVector& scale,
    SDK::AActor* owner = nullptr) noexcept;

bool InvokeRaw(SDK::UObject* object, const char* functionName, void* params) noexcept;
bool InvokeNoArgs(SDK::UObject* object, const char* functionName) noexcept;
bool InvokeBool(SDK::UObject* object, const char* functionName, bool value) noexcept;
bool InvokeFloat(SDK::UObject* object, const char* functionName, float value) noexcept;
bool InvokeInt(SDK::UObject* object, const char* functionName, int value) noexcept;
bool InvokeString(SDK::UObject* object, const char* functionName, const std::string& value) noexcept;
bool InvokeVector(SDK::UObject* object, const char* functionName, const SDK::FVector& value) noexcept;
bool InvokeRotator(SDK::UObject* object, const char* functionName, const SDK::FRotator& value) noexcept;
bool InvokeObject(SDK::UObject* object, const char* functionName, SDK::UObject* value) noexcept;

bool GetBoolProperty(SDK::UObject* object, const char* propertyName, bool* value) noexcept;
bool SetBoolProperty(SDK::UObject* object, const char* propertyName, bool value) noexcept;
bool GetFloatProperty(SDK::UObject* object, const char* propertyName, float* value) noexcept;
bool SetFloatProperty(SDK::UObject* object, const char* propertyName, float value) noexcept;
bool GetIntProperty(SDK::UObject* object, const char* propertyName, int* value) noexcept;
bool SetIntProperty(SDK::UObject* object, const char* propertyName, int value) noexcept;
bool GetObjectProperty(SDK::UObject* object, const char* propertyName, SDK::UObject** value) noexcept;
bool SetObjectProperty(SDK::UObject* object, const char* propertyName, SDK::UObject* value) noexcept;

bool CrosshairTrace(
    const PlayerHandle& player,
    float maxDistance,
    SDK::FHitResult* outHit) noexcept;

SDK::AActor* CrosshairHitActor(
    const PlayerHandle& player,
    float maxDistance = 100000.0f) noexcept;

std::string ObjectName(const SDK::UObject* object) noexcept;
std::string ClassPath(const SDK::UObject* object) noexcept;
std::string PlayerName(const PlayerHandle& player) noexcept;
std::string SteamId(const PlayerHandle& player) noexcept;
std::string SteamName(const PlayerHandle& player) noexcept;

bool IsLiveActor(SDK::AActor* actor, SDK::UWorld* world) noexcept;

} // namespace semod::native
