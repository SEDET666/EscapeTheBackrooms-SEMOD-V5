#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace SDK {
class UWorld;
}

namespace semod {

class VoiceMusicService final {
public:
    static VoiceMusicService& Instance() noexcept;

    VoiceMusicService(const VoiceMusicService&) = delete;
    VoiceMusicService& operator=(const VoiceMusicService&) = delete;

    // Starts/updates the background decode -> normalize -> PCM frame preparation
    // job. Opus encoding is owned exclusively by the persistent encoder thread.
    // The game thread is never blocked on file I/O or Media Foundation.
    bool PrepareAsync(const std::string& sourcePath, std::string* error = nullptr) noexcept;

    // Master switch for the persistent 20 ms voice timeline. While enabled,
    // zero PCM is continuously Opus-encoded AND the resulting silent frame is
    // dispatched to every valid player every 20 ms. An active music task only
    // substitutes the target player's slot; every other player keeps receiving
    // silence. Play/stop never recreates or resets the persistent encoder.
    bool SetEnabled(bool enabled, std::string* error = nullptr) noexcept;

    // Playback requests are cheap state changes. Client RPC dispatch happens
    // only from Tick() on the UE game thread.
    bool PlaySelected(
        const std::vector<int>& playerIndices,
        bool excludeSelf,
        std::string* error = nullptr) noexcept;
    bool PlayAll(bool excludeSelf, std::string* error = nullptr) noexcept;

    // Repositions the prepared track without resetting the persistent Opus
    // encoder. While playing, the very next audio slot switches to the target
    // frame; while stopped, this sets the resume/start cursor for the next play.
    bool Seek(double positionSeconds, std::string* error = nullptr) noexcept;
    void StopPlayback() noexcept;

    void Tick(SDK::UWorld* world, double nowSeconds) noexcept;
    [[nodiscard]] std::string StateJson() const;
    void Shutdown() noexcept;

private:
    VoiceMusicService();
    ~VoiceMusicService();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace semod
