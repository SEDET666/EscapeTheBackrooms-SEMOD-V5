#pragma once
#include "GameThreadDispatcher.h"
#include <string>
namespace SDK { class UClass; }
namespace semod::runtime_catalog {
// All entry points run on the dispatcher game thread. No worker dereferences UE memory.
GameTaskResult Query(const std::string& request) noexcept;
// Returns a progress response until cooked Blueprint classes have finished loading.
// The caller then scans GObjects, including classes not loaded when scanning started.
bool PrepareReflection(const std::string& request, GameTaskResult* progress) noexcept;
// Game-thread lifecycle barrier: release only scan-owned World references before UE GC.
void OnTravelBoundary() noexcept;
bool IsWorldPackageClassPath(const std::string& path);
std::string HandPathForDropped(const std::string& droppedPath);
std::string ClassPath(SDK::UClass* type);
}
