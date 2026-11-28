#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace semod {

struct IpcFrameFields {
    std::string requestId, command, params;
};
bool ParseIpcFrame(const std::string& json, IpcFrameFields* fields);

std::string ExtractJsonString(const std::string& json, const std::string& key);
std::string ExtractJsonRawValue(const std::string& json, const std::string& key);
bool TryExtractJsonInt32(
    const std::string& json,
    const std::string& key,
    std::int32_t* value) noexcept;
bool TryExtractJsonInt32Array(
    const std::string& json,
    const std::string& key,
    std::vector<std::int32_t>* values,
    std::size_t maxItems = 256) noexcept;
bool TryExtractJsonFloat(
    const std::string& json,
    const std::string& key,
    float* value) noexcept;
bool TryExtractJsonBool(
    const std::string& json,
    const std::string& key,
    bool* value) noexcept;
std::string JsonEscape(const std::string& value);
std::string MakeResponse(
    const std::string& requestId,
    bool ok,
    const std::string& dataJson,
    const std::string& error = {});

} // namespace semod
