#pragma once

#include <Windows.h>

#include <string>

namespace semod {

// Explicit SEMOD_EX startup switchboard.
//
// The historical execution chain was main/bootstrap -> CrashDetecter -> Hooks
// -> FunctionHook -> MH_CreateHook/MH_EnableHook.  Keeping this layer makes the
// hook installation observable and prevents it from becoming dependent on the
// first Python IPC request.
class Hooks final {
public:
    static bool Initialize(
        HANDLE stopEvent,
        std::string* error = nullptr) noexcept;
    static void Shutdown() noexcept;
};

} // namespace semod
