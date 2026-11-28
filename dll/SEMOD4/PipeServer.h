#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>

namespace semod {

class NativeBridge;

class PipeServer final {
public:
    explicit PipeServer(HANDLE stopEvent) : stopEvent_(stopEvent) {}
    void Run() noexcept;

private:
    bool ServeClient(
        HANDLE pipe, NativeBridge& bridge,
        std::uint32_t clientProcessId) noexcept;
    bool ReadExact(HANDLE pipe, void* data, DWORD size) noexcept;
    bool WriteExact(HANDLE pipe, const void* data, DWORD size) noexcept;

    HANDLE stopEvent_{};
    std::atomic_bool running_{true};
};

} // namespace semod
