#include "Protocol.h"
#include "StrictJson.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <utility>

namespace semod {
namespace {

std::size_t FindValueStart(
    const std::string& json,
    const std::string& key) noexcept {
    const std::string token = "\"" + key + "\"";
    std::size_t pos = json.find(token);
    if (pos == std::string::npos) return std::string::npos;
    pos = json.find(':', pos + token.size());
    if (pos == std::string::npos) return std::string::npos;
    ++pos;
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' ||
            json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    return pos;
}

bool IsJsonTokenBoundary(char c) noexcept {
    return c == '\0' || c == ',' || c == '}' || c == ']' ||
        c == ':' || c == '[' || c == '{' ||
        c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool MatchAsciiInsensitive(
    const std::string& text, std::size_t pos, const char* token) noexcept {
    if (!token) return false;
    std::size_t index = 0;
    while (token[index] != '\0') {
        if (pos + index >= text.size()) return false;
        const unsigned char lhs = static_cast<unsigned char>(text[pos + index]);
        const unsigned char rhs = static_cast<unsigned char>(token[index]);
        if (std::tolower(lhs) != std::tolower(rhs)) return false;
        ++index;
    }
    return true;
}

std::string SanitizeJsonNonFiniteNumbers(const std::string& json) {
    // std::ostream is permitted to render non-finite floating point values as
    // implementation-specific tokens such as nan/inf or legacy MSVC 1.#INF.
    // None of those are valid JSON numbers. Keep strings byte-for-byte intact
    // and normalize only standalone numeric tokens outside strings so one bad
    // UE/runtime float cannot poison the complete IPC response frame.
    static constexpr const char* kTokens[] = {
        "-1.#QNAN", "1.#QNAN", "-1.#SNAN", "1.#SNAN",
        "-1.#IND", "1.#IND", "-1.#INF", "1.#INF",
        "-nan(ind)", "nan(ind)", "-nan", "nan",
        "-infinity", "infinity", "-inf", "inf",
    };

    std::string out;
    out.reserve(json.size());
    bool inString = false;
    bool escaped = false;
    for (std::size_t pos = 0; pos < json.size();) {
        const char c = json[pos];
        if (inString) {
            out += c;
            ++pos;
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
            }
            continue;
        }
        if (c == '"') {
            inString = true;
            out += c;
            ++pos;
            continue;
        }

        const char before = pos == 0 ? '\0' : json[pos - 1];
        if (IsJsonTokenBoundary(before)) {
            bool replaced = false;
            for (const char* token : kTokens) {
                std::size_t length = 0;
                while (token[length] != '\0') ++length;
                if (!MatchAsciiInsensitive(json, pos, token)) continue;
                const char after = pos + length < json.size()
                    ? json[pos + length] : '\0';
                if (!IsJsonTokenBoundary(after)) continue;
                out += '0';
                pos += length;
                replaced = true;
                break;
            }
            if (replaced) continue;
        }

        out += c;
        ++pos;
    }
    return out;
}

} // namespace

bool ParseIpcFrame(const std::string& json, IpcFrameFields* fields) {
    if (!fields || json.size() > (8u << 20)) return false;
    *fields = {};
    std::vector<JsonRootMember> root;
    if (!StrictJson(json).Object(&root) || root.size() != 3) return false;
    unsigned present=0;
    for (const auto& field : root) {
        if (field.key=="params") {
            if(field.type!='{')return false;
            fields->params=json.substr(field.start,field.end-field.start);present|=4;continue;
        }
        if(field.type!='"')return false;
        if(field.key=="request_id"){fields->requestId=field.text;present|=1;}
        else if(field.key=="command"){fields->command=field.text;present|=2;}
        else return false;
    }
    if (present != 7 || fields->requestId.empty() ||
        fields->requestId.size()>64 || fields->command.empty() || fields->command.size()>256) return false;
    return std::all_of(fields->requestId.begin(),fields->requestId.end(),[](unsigned char c){return c>=0x21&&c<=0x7e&&c!='|';}) &&
        std::all_of(fields->command.begin(),fields->command.end(),[](unsigned char c){return c>=0x21&&c<=0x7e&&c!='|';});
}

std::string ExtractJsonString(
    const std::string& json,
    const std::string& key) {
    std::size_t pos = FindValueStart(json, key);
    if (pos == std::string::npos || pos >= json.size() || json[pos] != '"') {
        return {};
    }

    std::string out;
    bool escaped = false;
    for (++pos; pos < json.size(); ++pos) {
        const char c = json[pos];
        if (escaped) {
            switch (c) {
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            default: out += c; break;
            }
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '"') {
            break;
        } else {
            out += c;
        }
    }
    return out;
}


std::string ExtractJsonRawValue(
    const std::string& json,
    const std::string& key) {
    const std::size_t start = FindValueStart(json, key);
    if (start == std::string::npos || start >= json.size()) return {};

    const char first = json[start];
    if (first == '{' || first == '[') {
        const char open = first;
        const char close = first == '{' ? '}' : ']';
        int depth = 0;
        bool inString = false;
        bool escaped = false;
        for (std::size_t pos = start; pos < json.size(); ++pos) {
            const char c = json[pos];
            if (inString) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') {
                inString = true;
                continue;
            }
            if (c == open) ++depth;
            else if (c == close && --depth == 0) {
                return json.substr(start, pos - start + 1);
            }
        }
        return {};
    }

    if (first == '"') {
        bool escaped = false;
        for (std::size_t pos = start + 1; pos < json.size(); ++pos) {
            const char c = json[pos];
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') return json.substr(start, pos - start + 1);
        }
        return {};
    }

    std::size_t end = start;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           json[end] != ']' && json[end] != '\r' && json[end] != '\n') {
        ++end;
    }
    while (end > start && (json[end - 1] == ' ' || json[end - 1] == '\t')) --end;
    return json.substr(start, end - start);
}

bool TryExtractJsonInt32(
    const std::string& json,
    const std::string& key,
    std::int32_t* value) noexcept {
    if (!value) return false;
    const std::size_t start = FindValueStart(json, key);
    if (start == std::string::npos || start >= json.size()) return false;

    errno = 0;
    char* end = nullptr;
    const long long parsed = std::strtoll(json.c_str() + start, &end, 10);
    if (end == json.c_str() + start || errno == ERANGE ||
        parsed < std::numeric_limits<std::int32_t>::min() ||
        parsed > std::numeric_limits<std::int32_t>::max()) {
        return false;
    }
    *value = static_cast<std::int32_t>(parsed);
    return true;
}

bool TryExtractJsonInt32Array(
    const std::string& json,
    const std::string& key,
    std::vector<std::int32_t>* values,
    std::size_t maxItems) noexcept {
    if (!values || maxItems == 0u) return false;
    try {
        const std::string raw = ExtractJsonRawValue(json, key);
        if (raw.size() < 2u || raw.front() != '[' || raw.back() != ']') return false;
        std::vector<std::int32_t> parsed;
        parsed.reserve(std::min<std::size_t>(maxItems, 32u));
        std::size_t pos = 1u;
        while (pos + 1u <= raw.size()) {
            while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
            if (pos >= raw.size() || raw[pos] == ']') break;
            if (parsed.size() >= maxItems) return false;

            errno = 0;
            char* end = nullptr;
            const long long number = std::strtoll(raw.c_str() + pos, &end, 10);
            if (end == raw.c_str() + pos || errno == ERANGE ||
                number < std::numeric_limits<std::int32_t>::min() ||
                number > std::numeric_limits<std::int32_t>::max()) {
                return false;
            }
            parsed.push_back(static_cast<std::int32_t>(number));
            pos = static_cast<std::size_t>(end - raw.c_str());
            while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
            if (pos >= raw.size()) return false;
            if (raw[pos] == ']') break;
            if (raw[pos] != ',') return false;
            ++pos;
        }
        while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
        if (pos >= raw.size() || raw[pos] != ']') return false;
        ++pos;
        while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
        if (pos != raw.size()) return false;
        *values = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool TryExtractJsonFloat(
    const std::string& json,
    const std::string& key,
    float* value) noexcept {
    if (!value) return false;
    const std::size_t start = FindValueStart(json, key);
    if (start == std::string::npos || start >= json.size()) return false;

    errno = 0;
    char* end = nullptr;
    const float parsed = std::strtof(json.c_str() + start, &end);
    if (end == json.c_str() + start || errno == ERANGE ||
        !std::isfinite(parsed)) {
        return false;
    }
    *value = parsed;
    return true;
}

bool TryExtractJsonBool(
    const std::string& json,
    const std::string& key,
    bool* value) noexcept {
    if (!value) return false;
    const std::size_t start = FindValueStart(json, key);
    if (start == std::string::npos) return false;
    if (json.compare(start, 4, "true") == 0) {
        *value = true;
        return true;
    }
    if (json.compare(start, 5, "false") == 0) {
        *value = false;
        return true;
    }
    return false;
}

std::string JsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 16);
    for (const char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) >= 0x20) out += c;
            break;
        }
    }
    return out;
}

std::string MakeResponse(
    const std::string& requestId,
    bool ok,
    const std::string& dataJson,
    const std::string& error) {
    std::ostringstream stream;
    stream << "{\"request_id\":\"" << JsonEscape(requestId)
           << "\",\"ok\":" << (ok ? "true" : "false");
    if (ok) {
        const std::string safeData = dataJson.empty()
            ? std::string("{}")
            : SanitizeJsonNonFiniteNumbers(dataJson);
        stream << ",\"data\":" << safeData;
    } else {
        stream << ",\"error\":\"" << JsonEscape(error) << '"';
    }
    stream << '}';
    return stream.str();
}

} // namespace semod
