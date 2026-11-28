#pragma once
#include "Protocol.h"
#include "StrictJson.h"
#include <string>

namespace semod {
// One decoder is shared by policy and execution, so the command that receives
// authorization is exactly the one dispatched. A nested envelope is forbidden.
inline bool DecodeProNativeEnvelope(const std::string& request,
    std::string* command, std::string* innerRequest) {
    *command = ExtractJsonString(request, "native_command");
    const std::string params = ExtractJsonString(request, "native_params");
    if (command->empty() || command->size() > 256 ||
        *command == "secommand.execute_native" ||
        params.size() > (4u << 20)) return false;
    const auto first = params.find_first_not_of(" \t\r\n");
    const auto last = params.find_last_not_of(" \t\r\n");
    if (first == std::string::npos || params[first] != '{' || params[last] != '}' ||
        !IsStrictJsonObject(params)) return false;
    *innerRequest = "{\"params\":" + params + "}";
    return true;
}
}
