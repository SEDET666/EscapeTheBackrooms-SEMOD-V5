#pragma once

#include <cstdint>
#include <string>

namespace semod {

class NativeBridge final {
public:
    std::string Handle(
        const std::string& requestJson,
        std::uint32_t clientProcessId) noexcept;
    bool IsReady() const noexcept;
};

} // namespace semod
