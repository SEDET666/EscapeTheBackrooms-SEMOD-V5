#include "PipeServer.h"

#include "NativeBridge.h"
#include "Console.h"
#include "Protocol.h"

#include <cstdint>
#include <exception>
#include <string>

namespace semod {
namespace {

constexpr wchar_t kPipeName[] = LR"(\\.\pipe\SEMOD_Free)";
constexpr std::uint32_t kMaxMessage = 8u * 1024u * 1024u;
constexpr bool kVerboseRequestLogging = false;

} // namespace

void PipeServer::Run() noexcept {
    LogInfo("IPC named-pipe server started.");

    DWORD lastCreateError = ERROR_SUCCESS;
    NativeBridge bridge;

    while (running_.load(std::memory_order_relaxed) &&
           WaitForSingleObject(stopEvent_, 0) != WAIT_OBJECT_0) {
        HANDLE pipe = CreateNamedPipeW(
            kPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            64 * 1024,
            64 * 1024,
            1000,
            nullptr);

        if (pipe == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error != lastCreateError) {
                LogError("CreateNamedPipeW failed (Win32=%lu). Retrying...", static_cast<unsigned long>(error));
                lastCreateError = error;
            }
            Sleep(500);
            continue;
        }

        lastCreateError = ERROR_SUCCESS;
        const BOOL connected = ConnectNamedPipe(pipe, nullptr)
            ? TRUE
            : (GetLastError() == ERROR_PIPE_CONNECTED);

        if (connected) {
            ULONG clientProcessId = 0;
            if (!GetNamedPipeClientProcessId(pipe, &clientProcessId) ||
                clientProcessId == 0) {
                LogWarning("Rejected IPC client without a valid local PID.");
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
                continue;
            }
            LogInfo(
                "Tauri UI connected to IPC pipe (PID=%lu).",
                static_cast<unsigned long>(clientProcessId));
            const bool servedCleanly = ServeClient(
                pipe, bridge, static_cast<std::uint32_t>(clientProcessId));
            DisconnectNamedPipe(pipe);
            LogInfo(
                "Tauri UI disconnected from IPC pipe (clean=%s).",
                servedCleanly ? "true" : "false");
        } else {
            const DWORD error = GetLastError();
            if (error != ERROR_NO_DATA && error != ERROR_PIPE_NOT_CONNECTED) {
                LogWarning("ConnectNamedPipe failed (Win32=%lu).", static_cast<unsigned long>(error));
            }
        }

        CloseHandle(pipe);
    }

    LogInfo("IPC named-pipe server loop exited.");
}

bool PipeServer::ServeClient(
    HANDLE pipe, NativeBridge& bridge,
    std::uint32_t clientProcessId) noexcept {
    try {
        // Keep one client connection alive for multiple sequential requests.
        // The Tauri UI serializes access to this handle, so status/player-list
        // refreshes no longer race through the gap between pipe instances.
        std::uint64_t servedRequests = 0;
        std::string lastCommand;
        std::string lastRequestId;
        while (running_.load(std::memory_order_relaxed) &&
               WaitForSingleObject(stopEvent_, 0) != WAIT_OBJECT_0) {
            std::uint32_t size = 0;
            if (!ReadExact(pipe, &size, sizeof(size))) {
                const DWORD error = GetLastError();
                if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA ||
                    error == ERROR_PIPE_NOT_CONNECTED) {
                    LogInfo(
                        "IPC client closed transport after %llu request(s); last_command='%s' request_id='%s' Win32=%lu.",
                        static_cast<unsigned long long>(servedRequests),
                        lastCommand.empty() ? "<none>" : lastCommand.c_str(),
                        lastRequestId.empty() ? "<none>" : lastRequestId.c_str(),
                        static_cast<unsigned long>(error));
                    return true;
                }
                LogWarning(
                    "Failed to read IPC message header (Win32=%lu).",
                    static_cast<unsigned long>(error));
                return false;
            }

            if (size == 0 || size > kMaxMessage) {
                LogWarning(
                    "Rejected IPC message with invalid size: %lu bytes (maximum=%lu).",
                    static_cast<unsigned long>(size),
                    static_cast<unsigned long>(kMaxMessage));
                return false;
            }

            std::string request(size, '\0');
            if (!ReadExact(pipe, request.data(), size)) {
                LogWarning(
                    "Failed to read complete IPC request body (%lu bytes, Win32=%lu).",
                    static_cast<unsigned long>(size),
                    static_cast<unsigned long>(GetLastError()));
                return false;
            }

            const std::string requestId = ExtractJsonString(request, "request_id");
            const std::string command = ExtractJsonString(request, "command");
            lastCommand = command;
            lastRequestId = requestId;
            if (kVerboseRequestLogging) {
                LogInfo(
                    "IPC request: command='%s', request_id='%s', bytes=%lu.",
                    command.empty() ? "<missing>" : command.c_str(),
                    requestId.empty() ? "<missing>" : requestId.c_str(),
                    static_cast<unsigned long>(size));
            }

            const std::string response = bridge.Handle(request, clientProcessId);
            const auto outSize = static_cast<std::uint32_t>(response.size());

            if (!WriteExact(pipe, &outSize, sizeof(outSize)) ||
                !WriteExact(pipe, response.data(), outSize)) {
                LogWarning(
                    "Failed to write IPC response for command='%s' request_id='%s' bytes=%lu (Win32=%lu).",
                    command.empty() ? "<missing>" : command.c_str(),
                    requestId.empty() ? "<missing>" : requestId.c_str(),
                    static_cast<unsigned long>(outSize),
                    static_cast<unsigned long>(GetLastError()));
                return false;
            }
            ++servedRequests;

            // WriteFile already completes the framed response. Flushing a
            // duplex named pipe after every command waits for the client to
            // drain all data and delays the next request; reserve flushing for
            // connection teardown.
            const bool responseOk =
                response.find("\"ok\":true") != std::string::npos;
            if (kVerboseRequestLogging) {
                LogInfo(
                    "IPC response: command='%s', ok=%s, bytes=%lu.",
                    command.empty() ? "<missing>" : command.c_str(),
                    responseOk ? "true" : "false",
                    static_cast<unsigned long>(outSize));
            }
        }
        return true;
    } catch (const std::exception& exception) {
        LogError(
            "Unhandled C++ exception while serving IPC client: %s",
            exception.what());
    } catch (...) {
        LogError("Unhandled unknown exception while serving IPC client.");
    }
    return false;
}

bool PipeServer::ReadExact(HANDLE pipe, void* data, DWORD size) noexcept {
    auto* cursor = static_cast<unsigned char*>(data);
    DWORD completed = 0;

    while (completed < size) {
        DWORD transferred = 0;
        if (!ReadFile(pipe, cursor + completed, size - completed, &transferred, nullptr) || transferred == 0) {
            return false;
        }
        completed += transferred;
    }
    return true;
}

bool PipeServer::WriteExact(HANDLE pipe, const void* data, DWORD size) noexcept {
    const auto* cursor = static_cast<const unsigned char*>(data);
    DWORD completed = 0;

    while (completed < size) {
        DWORD transferred = 0;
        if (!WriteFile(pipe, cursor + completed, size - completed, &transferred, nullptr) || transferred == 0) {
            return false;
        }
        completed += transferred;
    }
    return true;
}

} // namespace semod
