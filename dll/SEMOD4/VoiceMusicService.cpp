#include "VoiceMusicService.h"

#include "Console.h"
#include "NativeInvoker.h"
#include "Protocol.h"
#include "VoiceUtils.h"

#include "AdvancedSessions_classes.hpp"
#include "AdvancedSessions_structs.hpp"
#include "BPCharacter_Demo_classes.hpp"
#include "MP_PlayerController_classes.hpp"

#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <climits>
#include <cwctype>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <timeapi.h>
#include <utility>
#include <vector>

#pragma comment(lib, "Mfplat.lib")
#pragma comment(lib, "Mfreadwrite.lib")
#pragma comment(lib, "Mfuuid.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Winmm.lib")
#pragma comment(lib, "libopus.lib")

namespace semod {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint64_t kMaximumNormalizedPcmBytes = 1024ull * 1024ull * 1024ull;
// The game's working EasyVoice path sends one UE4 packet per 20 ms Opus frame.
// Do not aggregate ~100 frames into a multi-second reliable RPC: the generated
// Client_RecieveVoiceData event is reliable and the game-side voice decoder is
// paced for the same small packets produced by VoiceBroadcastManager.
constexpr std::size_t kVoicePayloadBudgetPerTick = 64u * 1024u;
constexpr std::size_t kVoiceFramesPerTick = 1;
constexpr std::size_t kRuntimeVoiceQueueMaxFrames = 64;
constexpr std::uint64_t kEncoderWarmupSilentFrames = 5;
// Client_RecieveVoiceData is NetReliable. Never drain multiple 20 ms frames in
// one game tick when the host hitches: with N remote players that becomes
// frames * N synchronous ProcessEvent/RPC serializations in a single tick.
// The encoder remains fixed at 20 ms; the game-thread dispatcher consumes at
// most one timeline slot per engine tick and drops stale idle silence instead
// of burst-replaying it.
constexpr std::size_t kMaxVoiceRpcCallsPerTick = 64;
constexpr double kVoiceFrameSeconds =
    static_cast<double>(VoiceUtils::FRAME_DURATION_MS) / 1000.0;

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    const int chars = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0);
    if (chars <= 0) return {};
    std::wstring result(static_cast<std::size_t>(chars), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
            result.data(), chars) != chars) {
        return {};
    }
    return result;
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string result(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
            result.data(), bytes, nullptr, nullptr) != bytes) {
        return {};
    }
    return result;
}

std::string LowerExtension(const std::filesystem::path& path) {
    std::wstring ext = path.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return WideToUtf8(ext);
}

bool WriteU16LE(std::ostream& out, std::uint16_t value) {
    const std::array<char, 2> bytes{
        static_cast<char>(value & 0xFFu),
        static_cast<char>((value >> 8u) & 0xFFu)};
    out.write(bytes.data(), bytes.size());
    return out.good();
}

bool WriteU32LE(std::ostream& out, std::uint32_t value) {
    const std::array<char, 4> bytes{
        static_cast<char>(value & 0xFFu),
        static_cast<char>((value >> 8u) & 0xFFu),
        static_cast<char>((value >> 16u) & 0xFFu),
        static_cast<char>((value >> 24u) & 0xFFu)};
    out.write(bytes.data(), bytes.size());
    return out.good();
}

bool WriteWavHeader(std::ostream& out, std::uint32_t pcmBytes) {
    out.seekp(0, std::ios::beg);
    out.write("RIFF", 4);
    if (!WriteU32LE(out, 36u + pcmBytes)) return false;
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    if (!WriteU32LE(out, 16u) || !WriteU16LE(out, 1u) ||
        !WriteU16LE(out, 1u) ||
        !WriteU32LE(out, VoiceUtils::SAMPLE_RATE) ||
        !WriteU32LE(out, VoiceUtils::SAMPLE_RATE * 2u) ||
        !WriteU16LE(out, 2u) || !WriteU16LE(out, 16u)) {
        return false;
    }
    out.write("data", 4);
    if (!WriteU32LE(out, pcmBytes)) return false;
    return out.good();
}

std::filesystem::path MakeNormalizedTempPath(const std::filesystem::path& source) {
    wchar_t tempBuffer[MAX_PATH + 2]{};
    DWORD length = GetTempPathW(MAX_PATH, tempBuffer);
    std::filesystem::path root = (length > 0 && length < MAX_PATH)
        ? std::filesystem::path(tempBuffer)
        : std::filesystem::temp_directory_path();
    root /= L"SEMOD_Free";
    root /= L"music";
    std::error_code ec;
    std::filesystem::create_directories(root, ec);

    const auto ticks = static_cast<unsigned long long>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    std::wstring stem = source.stem().wstring();
    if (stem.empty()) stem = L"audio";
    if (stem.size() > 48u) stem.resize(48u);
    std::wostringstream name;
    name << stem << L"_" << GetCurrentProcessId() << L"_"
         << std::hex << ticks << L"_24000_mono.wav";
    return root / name.str();
}

std::string HResultText(HRESULT hr) {
    std::ostringstream out;
    out << "0x" << std::hex << std::uppercase
        << static_cast<unsigned long>(hr);
    return out.str();
}

bool NormalizeWithMediaFoundation(
    const std::filesystem::path& source,
    const std::filesystem::path& output,
    const std::atomic<std::uint64_t>& requestedSerial,
    std::uint64_t serial,
    std::string* error) {
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitializeCom = SUCCEEDED(coHr);
    if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE) {
        if (error) *error = "music_com_initialize_failed:" + HResultText(coHr);
        return false;
    }

    const HRESULT startupHr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(startupHr)) {
        if (uninitializeCom) CoUninitialize();
        if (error) *error = "music_mf_startup_failed:" + HResultText(startupHr);
        return false;
    }

    bool ok = false;
    do {
        ComPtr<IMFAttributes> attrs;
        HRESULT hr = MFCreateAttributes(&attrs, 1);
        if (FAILED(hr)) {
            if (error) *error = "music_mf_attributes_failed:" + HResultText(hr);
            break;
        }
        // Keep Source Reader converters enabled without relying on optional SDK-only
        // audio-processing attributes. This is portable across the supported VS/SDK set.
        attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, FALSE);

        ComPtr<IMFSourceReader> reader;
        hr = MFCreateSourceReaderFromURL(source.c_str(), attrs.Get(), &reader);
        if (FAILED(hr)) {
            if (error) *error = "music_source_reader_open_failed:" + HResultText(hr);
            break;
        }

        reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

        ComPtr<IMFMediaType> outputType;
        hr = MFCreateMediaType(&outputType);
        if (FAILED(hr)) {
            if (error) *error = "music_media_type_create_failed:" + HResultText(hr);
            break;
        }
        outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        outputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        outputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
        outputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, VoiceUtils::SAMPLE_RATE);
        outputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        outputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2);
        outputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, VoiceUtils::SAMPLE_RATE * 2);
        hr = reader->SetCurrentMediaType(
            MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, outputType.Get());
        if (FAILED(hr)) {
            if (error) *error = "music_audio_normalize_format_failed:" + HResultText(hr);
            break;
        }

        std::ofstream wav(output, std::ios::binary | std::ios::trunc);
        if (!wav) {
            if (error) *error = "music_temp_wav_create_failed";
            break;
        }
        if (!WriteWavHeader(wav, 0u)) {
            if (error) *error = "music_temp_wav_header_failed";
            break;
        }
        wav.seekp(44, std::ios::beg);

        std::uint64_t totalBytes = 0;
        for (;;) {
            if (requestedSerial.load(std::memory_order_acquire) != serial) {
                if (error) *error = "music_prepare_superseded";
                break;
            }

            DWORD streamIndex = 0;
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            hr = reader->ReadSample(
                MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                0, &streamIndex, &flags, &timestamp, &sample);
            if (FAILED(hr)) {
                if (error) *error = "music_audio_decode_failed:" + HResultText(hr);
                break;
            }
            if ((flags & MF_SOURCE_READERF_ERROR) != 0u) {
                if (error) *error = "music_audio_decode_reader_error";
                break;
            }

            if (sample) {
                ComPtr<IMFMediaBuffer> buffer;
                hr = sample->ConvertToContiguousBuffer(&buffer);
                if (FAILED(hr)) {
                    if (error) *error = "music_audio_buffer_failed:" + HResultText(hr);
                    break;
                }
                BYTE* data = nullptr;
                DWORD maxLength = 0;
                DWORD currentLength = 0;
                hr = buffer->Lock(&data, &maxLength, &currentLength);
                if (FAILED(hr)) {
                    if (error) *error = "music_audio_buffer_lock_failed:" + HResultText(hr);
                    break;
                }
                if (currentLength > 0u) {
                    if (totalBytes + currentLength > kMaximumNormalizedPcmBytes ||
                        totalBytes + currentLength > std::numeric_limits<std::uint32_t>::max()) {
                        buffer->Unlock();
                        if (error) *error = "music_audio_too_large";
                        break;
                    }
                    wav.write(reinterpret_cast<const char*>(data), currentLength);
                    totalBytes += currentLength;
                }
                buffer->Unlock();
                if (!wav.good()) {
                    if (error) *error = "music_temp_wav_write_failed";
                    break;
                }
            }

            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0u) {
                if ((totalBytes & 1u) != 0u) {
                    const char zero = 0;
                    wav.write(&zero, 1);
                    ++totalBytes;
                }
                if (totalBytes == 0u) {
                    if (error) *error = "music_audio_empty";
                    break;
                }
                if (!WriteWavHeader(wav, static_cast<std::uint32_t>(totalBytes))) {
                    if (error) *error = "music_temp_wav_finalize_failed";
                    break;
                }
                wav.flush();
                ok = wav.good();
                if (!ok && error) *error = "music_temp_wav_flush_failed";
                break;
            }
        }
    } while (false);

    MFShutdown();
    if (uninitializeCom) CoUninitialize();
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(output, ec);
    }
    return ok;
}

class ScopedSdkByteArray final : public SDK::TArray<SDK::uint8> {
public:
    explicit ScopedSdkByteArray(const std::vector<std::uint8_t>& source) {
        if (source.empty() || source.size() > static_cast<std::size_t>(INT_MAX)) return;
        this->ResizeTo(static_cast<int>(source.size()));
        if (!this->Data) return;
        this->NumElements = static_cast<int>(source.size());
        std::memcpy(this->Data, source.data(), source.size());
    }

    ~ScopedSdkByteArray() { this->Free(); }

    ScopedSdkByteArray(const ScopedSdkByteArray&) = delete;
    ScopedSdkByteArray& operator=(const ScopedSdkByteArray&) = delete;
};

struct PcmSegment final {
    std::uint64_t id = 0;
    std::array<std::int16_t, VoiceUtils::SAMPLES_PER_FRAME> pcm{};
};

struct RuntimeVoiceFrame final {
    std::uint64_t timelineId = 0;
    std::uint64_t playbackGeneration = 0;
    std::size_t segmentIndex = 0;
    bool audio = false;
    std::vector<std::uint8_t> packet;
};

struct PreparedTrack final {
    std::string originalPath;
    std::string preparedPath;
    bool converted = false;
    double durationSeconds = 0.0;
    std::vector<PcmSegment> segments;
};

std::shared_ptr<PreparedTrack> LoadPreparedWavPcm(
    const std::string& originalPath,
    const std::filesystem::path& preparedPath,
    bool converted,
    const std::atomic<std::uint64_t>& requestedSerial,
    std::uint64_t serial,
    std::string* error) {
    std::ifstream input(preparedPath, std::ios::binary);
    if (!input) {
        if (error) *error = "music_prepared_wav_open_failed";
        return {};
    }

    VoiceUtils::WavPcmInfo info{};
    if (!VoiceUtils::ParseWavPcmFile(input, &info, error)) return {};
    if (!info.IsPcm16Mono() || info.sampleRate != VoiceUtils::SAMPLE_RATE) {
        if (error) *error = "music_prepared_wav_not_24000_mono_pcm16";
        return {};
    }
    if ((info.dataBytes & 1u) != 0u) {
        if (error) *error = "music_pcm_data_unaligned";
        return {};
    }
    if (info.dataBytes > kMaximumNormalizedPcmBytes) {
        if (error) *error = "music_audio_too_large";
        return {};
    }

    input.clear();
    input.seekg(static_cast<std::streamoff>(info.dataOffset), std::ios::beg);
    if (!input.good()) {
        if (error) *error = "music_wav_data_seek_failed";
        return {};
    }

    auto track = std::make_shared<PreparedTrack>();
    track->originalPath = originalPath;
    track->preparedPath = WideToUtf8(preparedPath.wstring());
    track->converted = converted;

    std::uint64_t remaining = info.dataBytes;
    std::uint64_t realSamples = 0;
    std::uint64_t nextSegmentId = 1;
    std::array<std::int16_t, VoiceUtils::SAMPLES_PER_FRAME> pcm{};
    bool firstPcmFrame = true;

    while (remaining > 0u) {
        if (requestedSerial.load(std::memory_order_acquire) != serial) {
            if (error) *error = "music_prepare_superseded";
            return {};
        }

        const std::uint64_t wantedBytes =
            static_cast<std::uint64_t>(VoiceUtils::SAMPLES_PER_FRAME) * sizeof(std::int16_t);
        const std::size_t bytesToRead = static_cast<std::size_t>(
            std::min<std::uint64_t>(remaining, wantedBytes));
        std::array<std::uint8_t,
            VoiceUtils::SAMPLES_PER_FRAME * sizeof(std::int16_t)> raw{};
        input.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(bytesToRead));
        const std::streamsize got = input.gcount();
        if (got <= 0) {
            if (error) *error = "music_wav_pcm_truncated";
            return {};
        }
        remaining -= static_cast<std::uint64_t>(got);
        const std::size_t gotSamples = static_cast<std::size_t>(got) / sizeof(std::int16_t);
        realSamples += gotSamples;

        if (gotSamples == VoiceUtils::SAMPLES_PER_FRAME) {
            std::memcpy(pcm.data(), raw.data(), raw.size());
        } else {
            std::array<std::int16_t, VoiceUtils::SAMPLES_PER_FRAME> partial{};
            if (gotSamples > 0u) {
                std::memcpy(partial.data(), raw.data(), gotSamples * sizeof(std::int16_t));
            }
            VoiceUtils::CopyFinalFrameWithFade(partial.data(), gotSamples, &pcm);
            if (remaining > 0u) {
                if (error) *error = "music_wav_pcm_truncated";
                return {};
            }
        }

        if (firstPcmFrame) {
            VoiceUtils::ApplyFadeIn(&pcm);
            firstPcmFrame = false;
        }

        PcmSegment segment{};
        segment.id = nextSegmentId++;
        segment.pcm = pcm;
        track->segments.push_back(std::move(segment));
    }

    if (track->segments.empty()) {
        if (error) *error = "music_audio_empty";
        return {};
    }
    track->durationSeconds = static_cast<double>(realSamples) /
        static_cast<double>(VoiceUtils::SAMPLE_RATE);
    return track;
}

bool IsDirectlyUsableWav(const std::filesystem::path& path, VoiceUtils::WavPcmInfo* infoOut) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    VoiceUtils::WavPcmInfo info{};
    std::string ignored;
    if (!VoiceUtils::ParseWavPcmFile(input, &info, &ignored)) return false;
    if (infoOut) *infoOut = info;
    return info.IsPcm16Mono() && info.sampleRate == VoiceUtils::SAMPLE_RATE;
}


bool IsReadableSdkObject(const SDK::UObject* object) noexcept {
    if (!object) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(object, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if ((mbi.Protect & PAGE_GUARD) != 0 || (mbi.Protect & PAGE_NOACCESS) != 0) return false;

    const auto begin = reinterpret_cast<std::uintptr_t>(object);
    const auto regionBegin = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
    const auto regionEnd = regionBegin + static_cast<std::uintptr_t>(mbi.RegionSize);
    if (begin < regionBegin || begin > regionEnd) return false;
    return sizeof(SDK::UObject) <= regionEnd - begin;
}

bool TargetVoiceIdentity(
    const native::PlayerHandle& target,
    SDK::ABPCharacter_Demo_C** targetPawn,
    SDK::FBPUniqueNetId* targetId,
    std::string* error) {
    if (!targetPawn || !targetId) return false;
    *targetPawn = nullptr;
    *targetId = {};

    // Follow the supplied working VoiceBroadcastManager's identity source
    // (PlayerState -> PawnPrivate / UniqueId), but add transition/lifetime
    // guards because this service runs continuously at 50 Hz. Do not round-trip
    // the id through AdvancedSessions.
    if (!IsReadableSdkObject(target.state) ||
        (target.controller && !IsReadableSdkObject(target.controller))) {
        if (error) *error = "music_target_object_unreadable";
        return false;
    }
    SDK::APlayerState* state = target.state;
    // PlayerArray and controller->PlayerState can briefly disagree while a
    // player joins, respawns or travels. Do not chase a different PlayerState
    // pointer during a 50 Hz voice fan-out; skip this recipient until the next
    // engine tick instead.
    if (target.controller && target.controller->PlayerState &&
        target.controller->PlayerState != state) {
        if (error) *error = "music_target_state_transition";
        return false;
    }
    if (!state) {
        if (error) *error = "music_target_state_unavailable";
        return false;
    }

    SDK::APawn* pawn = state->PawnPrivate;
    if (!IsReadableSdkObject(pawn) ||
        !pawn->IsA(SDK::ABPCharacter_Demo_C::StaticClass())) {
        if (error) *error = "music_target_pawn_unavailable";
        return false;
    }

    // FBPUniqueNetId is a one-field wrapper around FUniqueNetIdRepl in this
    // generated SDK, so aggregate initialization exactly mirrors:
    //     { APC->PlayerState->UniqueId }
    // from the working broadcast implementation.
    *targetId = SDK::FBPUniqueNetId{state->UniqueId};
    *targetPawn = static_cast<SDK::ABPCharacter_Demo_C*>(pawn);
    return true;
}

bool HasVoiceBroadcastAuthority(SDK::UWorld* world) noexcept {
    if (!world) return false;
    const native::PlayerHandle local = native::LocalPlayer(world);
    return local.controller &&
        local.controller->Role == SDK::ENetRole::ROLE_Authority;
}


} // namespace

struct VoiceMusicService::Impl final {
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    bool workerStop = false;
    bool workerStarted = false;
    std::string pendingSource;
    std::uint64_t pendingSerial = 0;
    std::atomic<std::uint64_t> requestedSerial{0};

    std::condition_variable encoderCv;
    std::thread encoderWorker;
    bool encoderWorkerStarted = false;
    bool encoderStop = false;
    bool enabled = false;
    bool encoderReady = false;
    std::uint64_t encoderWarmupFrames = 0;
    std::uint64_t silentFramesEncoded = 0;
    std::uint64_t audioFramesEncoded = 0;
    std::uint64_t silentFramesSent = 0;
    std::uint64_t audioFramesSent = 0;
    std::uint64_t droppedRuntimeFrames = 0;
    std::uint64_t skippedInvalidRecipients = 0;
    std::uint64_t skippedLocalRecipients = 0; // explicit exclude_self suppressions only
    std::size_t lastRemoteCandidateCount = 0; // retained JSON name; includes eligible local controller
    std::size_t lastVoiceRpcCalls = 0;
    std::size_t peakVoiceRpcCalls = 0;
    std::uint64_t timelineCounter = 0;
    std::uint64_t playbackGeneration = 0;
    std::size_t encoderSegment = 0;
    bool encoderFinished = false;
    std::vector<std::uint8_t> latestSilentPacket;
    std::deque<RuntimeVoiceFrame> runtimeFrames;

    bool preparing = false;
    bool ready = false;
    bool playing = false;
    bool converted = false;
    std::string originalPath;
    std::string preparedPath;
    std::string error;
    std::shared_ptr<const PreparedTrack> track;
    std::filesystem::path ownedTempPath;
    std::uint64_t revision = 0;

    enum class TargetMode { None, Selected, All };
    TargetMode targetMode = TargetMode::None;
    std::vector<int> selectedPlayerIndices;
    bool excludeSelf = false;
    std::size_t currentSegment = 0;
    std::uint64_t sentSegments = 0;
    std::vector<int> recipients;
    std::size_t recipientCursor = 0;
    double nextSegmentAt = 0.0;
    double segmentStartedAt = 0.0;
    bool segmentStarted = false;

    void EnsureEncoderWorker() {
        if (encoderWorkerStarted) return;
        std::thread candidate([this] { EncoderMain(); });
        encoderWorker = std::move(candidate);
        encoderWorkerStarted = true;
    }

    void EncoderMain() noexcept {
        OpusEncoder* encoder = nullptr;
        bool timerPeriodActive = false;
        auto nextFrameAt = std::chrono::steady_clock::now();

        for (;;) {
          try {
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (!enabled && !encoderStop) {
                    encoderReady = false;
                    encoderWarmupFrames = 0;
                    lock.unlock();
                    if (encoder) {
                        VoiceUtils::DestroyEncoder(encoder);
                        encoder = nullptr;
                    }
                    if (timerPeriodActive) {
                        timeEndPeriod(1);
                        timerPeriodActive = false;
                    }
                    lock.lock();
                    encoderCv.wait(lock, [&] { return encoderStop || enabled; });
                }
                if (encoderStop) break;
            }

            if (!encoder) {
                if (!timerPeriodActive) {
                    timeBeginPeriod(1);
                    timerPeriodActive = true;
                }
                encoder = VoiceUtils::CreateEncoder();
                if (!encoder) {
                    std::lock_guard<std::mutex> lock(mutex);
                    enabled = false;
                    encoderReady = false;
                    encoderWarmupFrames = 0;
                    error = "music_opus_create_failed";
                    ++revision;
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    encoderReady = false;
                    encoderWarmupFrames = 0;
                    ++revision;
                }
                nextFrameAt = std::chrono::steady_clock::now();
            }

            std::array<std::int16_t, VoiceUtils::SAMPLES_PER_FRAME> pcm{};
            std::shared_ptr<const PreparedTrack> activeTrack;
            std::uint64_t generation = 0;
            std::size_t segmentIndex = 0;
            bool encodeMusic = false;
            bool enabledSnapshot = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                enabledSnapshot = enabled;
                if (enabledSnapshot && playing && track &&
                    encoderSegment < track->segments.size()) {
                    activeTrack = track;
                    generation = playbackGeneration;
                    segmentIndex = encoderSegment;
                    pcm = activeTrack->segments[segmentIndex].pcm;
                    encodeMusic = true;
                }
            }

            // A disable can race the 20 ms sleep. Do not encode another frame
            // after observing it; the top of the next loop destroys the codec.
            if (!enabledSnapshot) continue;

            std::array<std::uint8_t, VoiceUtils::MAX_OPUS_FRAME_SIZE_BYTES + 4u> packet{};
            const int packetBytes = VoiceUtils::EncodeToRawBuffer(
                encoder, pcm.data(), VoiceUtils::SAMPLES_PER_FRAME,
                packet.data(), static_cast<int>(packet.size()));

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!enabled) {
                    // The master switch was cleared while opus_encode was in
                    // progress. Discard this frame; codec teardown happens at
                    // the top of the next loop.
                } else if (packetBytes <= 0) {
                    enabled = false;
                    encoderReady = false;
                    encoderWarmupFrames = 0;
                    playing = false;
                    targetMode = TargetMode::None;
                    ++playbackGeneration;
                    encoderSegment = 0;
                    runtimeFrames.clear();
                    encoderFinished = false;
                    error = "music_opus_encode_failed";
                    ++revision;
                } else if (encodeMusic && playing && track == activeTrack &&
                           playbackGeneration == generation &&
                           encoderSegment == segmentIndex) {
                    RuntimeVoiceFrame frame{};
                    frame.timelineId = ++timelineCounter;
                    frame.playbackGeneration = generation;
                    frame.segmentIndex = segmentIndex;
                    frame.audio = true;
                    frame.packet.assign(packet.begin(), packet.begin() + packetBytes);
                    if (runtimeFrames.size() >= kRuntimeVoiceQueueMaxFrames) {
                        runtimeFrames.pop_front();
                        ++droppedRuntimeFrames;
                    }
                    runtimeFrames.push_back(std::move(frame));
                    ++encoderSegment;
                    ++audioFramesEncoded;
                    if (encoderSegment >= activeTrack->segments.size()) {
                        encoderFinished = true;
                    }
                } else if (!encodeMusic) {
                    // Every idle 20 ms frame is not only encoded, but queued for
                    // real Client_RecieveVoiceData fan-out to every valid player.
                    RuntimeVoiceFrame frame{};
                    frame.timelineId = ++timelineCounter;
                    frame.audio = false;
                    frame.packet.assign(packet.begin(), packet.begin() + packetBytes);
                    latestSilentPacket = frame.packet;
                    if (runtimeFrames.size() >= kRuntimeVoiceQueueMaxFrames) {
                        runtimeFrames.pop_front();
                        ++droppedRuntimeFrames;
                    }
                    runtimeFrames.push_back(std::move(frame));
                    ++silentFramesEncoded;
                    if (encoderWarmupFrames < kEncoderWarmupSilentFrames) {
                        ++encoderWarmupFrames;
                        if (encoderWarmupFrames >= kEncoderWarmupSilentFrames) {
                            encoderReady = true;
                            error.clear();
                            ++revision;
                        }
                    }
                } else {
                    // Playback changed while opus_encode() was in flight.  The
                    // packet contains music PCM, so discard it instead of ever
                    // using it as a silent fallback.  Next slot returns to zero.
                }
            }

            nextFrameAt += std::chrono::milliseconds(VoiceUtils::FRAME_DURATION_MS);
            const auto now = std::chrono::steady_clock::now();
            if (now - nextFrameAt > std::chrono::milliseconds(120)) {
                nextFrameAt = now;
            }
            std::this_thread::sleep_until(nextFrameAt);
          } catch (...) {
            // No C++ exception may escape a thread entry into std::terminate.
            // Release native codec/timer resources and keep the worker alive
            // waiting for an explicit re-enable, rather than retrying in a spin.
            VoiceUtils::DestroyEncoder(encoder);
            encoder = nullptr;
            if (timerPeriodActive) { timeEndPeriod(1); timerPeriodActive = false; }
            {
                std::lock_guard<std::mutex> lock(mutex);
                enabled = false;
                encoderReady = false;
                encoderWarmupFrames = 0;
                playing = false;
                targetMode = TargetMode::None;
                ++playbackGeneration;
                encoderSegment = 0;
                encoderFinished = false;
                runtimeFrames.clear();
                latestSilentPacket.clear();
                try { error = "music_encoder_worker_exception"; } catch (...) {}
                ++revision;
            }
            LogWarning("Music encoder worker failed; codec released, service disabled until re-enabled.");
          }
        }

        VoiceUtils::DestroyEncoder(encoder);
        if (timerPeriodActive) timeEndPeriod(1);
    }

    void EnsureWorker() {
        if (workerStarted) return;
        std::thread candidate([this] { WorkerMain(); });
        worker = std::move(candidate);
        workerStarted = true;
    }

    void WorkerMain() {
        for (;;) {
            std::string sourceText;
            std::uint64_t serial = 0;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&] { return workerStop || pendingSerial != 0; });
                if (workerStop) return;
                sourceText = std::move(pendingSource);
                serial = pendingSerial;
                pendingSource.clear();
                pendingSerial = 0;
            }

            std::string workerError;
            try {
            const std::wstring sourceWide = Utf8ToWide(sourceText);
            std::filesystem::path sourcePath(sourceWide);
            std::error_code sourceEc;
            const bool sourceIsFile = !sourceWide.empty() &&
                std::filesystem::is_regular_file(sourcePath, sourceEc);
            if (!sourceIsFile || sourceEc) {
                workerError = "music_source_file_not_found";
            }
            const std::string extension = LowerExtension(sourcePath);
            if (workerError.empty() && extension != ".wav" && extension != ".mp3") {
                workerError = "music_source_extension_not_supported";
            }

            bool didConvert = false;
            std::filesystem::path prepared = sourcePath;
            std::filesystem::path newTemp;
            const bool directWav = workerError.empty() && extension == ".wav" &&
                IsDirectlyUsableWav(sourcePath, nullptr);

            if (workerError.empty() && !directWav) {
                // WAV input is advertised as supported at 24000~24400 Hz mono,
                // but Opus is intentionally fixed at exactly 24000 Hz. Any
                // rate other than 24000, MP3, stereo, float PCM, etc. is
                // normalized to exact PCM16 mono 24000 in SEMOD's temp dir.
                newTemp = MakeNormalizedTempPath(sourcePath);
                if (!NormalizeWithMediaFoundation(
                        sourcePath, newTemp, requestedSerial, serial, &workerError)) {
                    if (workerError.empty()) workerError = "music_audio_normalize_failed";
                } else {
                    prepared = newTemp;
                    didConvert = true;
                }
            }

            std::shared_ptr<PreparedTrack> preparedTrack;
            if (workerError.empty() &&
                requestedSerial.load(std::memory_order_acquire) == serial) {
                preparedTrack = LoadPreparedWavPcm(
                    sourceText, prepared, didConvert, requestedSerial, serial, &workerError);
            }
            if (requestedSerial.load(std::memory_order_acquire) != serial) {
                if (!newTemp.empty()) {
                    std::error_code ec;
                    std::filesystem::remove(newTemp, ec);
                }
                continue;
            }

            std::filesystem::path oldTemp;
            {
                std::lock_guard<std::mutex> lock(mutex);
                preparing = false;
                playing = false;
                targetMode = TargetMode::None;
                selectedPlayerIndices.clear();
                excludeSelf = false;
                currentSegment = 0;
                sentSegments = 0;
                ++playbackGeneration;
                encoderSegment = 0;
                encoderFinished = false;
                runtimeFrames.clear();
                recipients.clear();
                recipientCursor = 0;
                nextSegmentAt = 0.0;
                segmentStartedAt = 0.0;
                segmentStarted = false;
                if (preparedTrack && workerError.empty()) {
                    oldTemp = ownedTempPath;
                    ownedTempPath = didConvert ? prepared : std::filesystem::path{};
                    track = std::move(preparedTrack);
                    ready = true;
                    converted = didConvert;
                    originalPath = sourceText;
                    preparedPath = track->preparedPath;
                    error.clear();
                    LogInfo(
                        "Music PCM prepared: converted=%s duration=%.3fs frames=%llu path=%s.",
                        didConvert ? "true" : "false", track->durationSeconds,
                        static_cast<unsigned long long>(track->segments.size()),
                        preparedPath.c_str());
                } else {
                    if (!newTemp.empty()) {
                        std::error_code ec;
                        std::filesystem::remove(newTemp, ec);
                    }
                    track.reset();
                    ready = false;
                    converted = false;
                    originalPath = sourceText;
                    preparedPath.clear();
                    error = workerError.empty() ? "music_prepare_failed" : workerError;
                    LogWarning("Music prepare failed: %s.", error.c_str());
                }
                ++revision;
                encoderCv.notify_all();
            }
            if (!oldTemp.empty() && oldTemp != prepared) {
                std::error_code ec;
                std::filesystem::remove(oldTemp, ec);
            }
            } catch (const std::exception& ex) {
                std::lock_guard<std::mutex> lock(mutex);
                if (requestedSerial.load(std::memory_order_acquire) == serial) {
                    preparing = false;
                    ready = false;
                    playing = false;
                    targetMode = TargetMode::None;
                    track.reset();
                    recipients.clear();
                    recipientCursor = 0;
                    nextSegmentAt = 0.0;
                    segmentStartedAt = 0.0;
                    segmentStarted = false;
                    error = std::string("music_prepare_exception:") + ex.what();
                    ++revision;
                    LogWarning("Music prepare exception: %s.", ex.what());
                }
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex);
                if (requestedSerial.load(std::memory_order_acquire) == serial) {
                    preparing = false;
                    ready = false;
                    playing = false;
                    targetMode = TargetMode::None;
                    track.reset();
                    recipients.clear();
                    recipientCursor = 0;
                    nextSegmentAt = 0.0;
                    segmentStartedAt = 0.0;
                    segmentStarted = false;
                    error = "music_prepare_exception";
                    ++revision;
                    LogWarning("Music prepare failed with an unknown exception.");
                }
            }
        }
    }
};

VoiceMusicService& VoiceMusicService::Instance() noexcept {
    static VoiceMusicService instance;
    return instance;
}

VoiceMusicService::VoiceMusicService() : impl_(std::make_unique<Impl>()) {}
VoiceMusicService::~VoiceMusicService() { Shutdown(); }

bool VoiceMusicService::PrepareAsync(
    const std::string& sourcePath, std::string* error) noexcept {
    if (sourcePath.empty()) {
        if (error) *error = "music_source_path_missing";
        return false;
    }
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->workerStop) {
            if (error) *error = "music_service_stopping";
            return false;
        }
        impl_->EnsureWorker();
        const std::uint64_t serial =
            impl_->requestedSerial.fetch_add(1, std::memory_order_acq_rel) + 1u;
        impl_->pendingSource = sourcePath;
        impl_->pendingSerial = serial;
        impl_->preparing = true;
        impl_->ready = false;
        impl_->playing = false;
        impl_->targetMode = Impl::TargetMode::None;
        impl_->selectedPlayerIndices.clear();
        impl_->excludeSelf = false;
        impl_->currentSegment = 0;
        impl_->sentSegments = 0;
        ++impl_->playbackGeneration;
        impl_->encoderSegment = 0;
        impl_->encoderFinished = false;
        impl_->runtimeFrames.clear();
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;
        impl_->originalPath = sourcePath;
        impl_->preparedPath.clear();
        impl_->error.clear();
        ++impl_->revision;
        impl_->cv.notify_one();
        return true;
    } catch (...) {
        if (error) *error = "music_prepare_exception";
        return false;
    }
}

bool VoiceMusicService::SetEnabled(bool enabled, std::string* error) noexcept {
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->workerStop || impl_->encoderStop) {
            if (error) *error = "music_service_stopping";
            return false;
        }
        if (impl_->enabled == enabled) return true;

        if (enabled) {
            impl_->EnsureEncoderWorker();
            impl_->enabled = true;
            impl_->encoderReady = false;
            impl_->encoderWarmupFrames = 0;
            impl_->error.clear();
            impl_->encoderCv.notify_all();
            LogInfo("Music persistent Opus encoder enabled; warming with silent 20ms frames.");
        } else {
            impl_->enabled = false;
            impl_->encoderReady = false;
            impl_->encoderWarmupFrames = 0;
            impl_->playing = false;
            impl_->targetMode = Impl::TargetMode::None;
            impl_->selectedPlayerIndices.clear();
            impl_->excludeSelf = false;
            ++impl_->playbackGeneration;
            impl_->encoderSegment = 0;
            impl_->encoderFinished = false;
            impl_->latestSilentPacket.clear();
            impl_->runtimeFrames.clear();
            impl_->recipients.clear();
            impl_->recipientCursor = 0;
            impl_->currentSegment = 0;
            impl_->sentSegments = 0;
            impl_->encoderCv.notify_all();
            LogInfo("Music persistent Opus encoder disabled and playback cleared.");
        }
        ++impl_->revision;
        return true;
    } catch (...) {
        if (error) {
            try { *error = "music_set_enabled_exception"; } catch (...) {}
        }
        return false;
    }
}

bool VoiceMusicService::PlaySelected(
    const std::vector<int>& playerIndices,
    bool excludeSelf,
    std::string* error) noexcept {
    try {
        std::vector<int> normalized;
        normalized.reserve(playerIndices.size());
        for (int index : playerIndices) {
            if (index < 0) continue;
            if (std::find(normalized.begin(), normalized.end(), index) == normalized.end()) {
                normalized.push_back(index);
            }
            if (normalized.size() >= 256u) break;
        }
        if (normalized.empty()) {
            if (error) *error = "music_player_indices_missing";
            return false;
        }

        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->enabled) {
            if (error) *error = "music_not_enabled";
            return false;
        }
        if (!impl_->encoderReady) {
            if (error) *error = "music_encoder_warming_up";
            return false;
        }
        if (!impl_->ready || !impl_->track) {
            if (error) *error = impl_->preparing ? "music_still_preparing" : "music_not_ready";
            return false;
        }
        const std::size_t startSegment =
            impl_->currentSegment < impl_->track->segments.size()
                ? impl_->currentSegment
                : 0u;
        impl_->targetMode = Impl::TargetMode::Selected;
        impl_->selectedPlayerIndices = std::move(normalized);
        impl_->excludeSelf = excludeSelf;
        impl_->playing = true;
        impl_->currentSegment = startSegment;
        impl_->sentSegments = 0;
        ++impl_->playbackGeneration;
        impl_->encoderSegment = startSegment;
        impl_->encoderFinished = false;
        impl_->runtimeFrames.clear();
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;
        impl_->error.clear();
        impl_->encoderCv.notify_all();
        ++impl_->revision;
        return true;
    } catch (...) {
        if (error) { try { *error = "music_play_selected_exception"; } catch (...) {} }
        return false;
    }
}

bool VoiceMusicService::PlayAll(bool excludeSelf, std::string* error) noexcept {
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->enabled) {
            if (error) *error = "music_not_enabled";
            return false;
        }
        if (!impl_->encoderReady) {
            if (error) *error = "music_encoder_warming_up";
            return false;
        }
        if (!impl_->ready || !impl_->track) {
            if (error) *error = impl_->preparing ? "music_still_preparing" : "music_not_ready";
            return false;
        }
        const std::size_t startSegment =
            impl_->currentSegment < impl_->track->segments.size()
                ? impl_->currentSegment
                : 0u;
        impl_->targetMode = Impl::TargetMode::All;
        impl_->selectedPlayerIndices.clear();
        impl_->excludeSelf = excludeSelf;
        impl_->playing = true;
        impl_->currentSegment = startSegment;
        impl_->sentSegments = 0;
        ++impl_->playbackGeneration;
        impl_->encoderSegment = startSegment;
        impl_->encoderFinished = false;
        impl_->runtimeFrames.clear();
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;
        impl_->error.clear();
        impl_->encoderCv.notify_all();
        ++impl_->revision;
        return true;
    } catch (...) {
        if (error) { try { *error = "music_play_all_exception"; } catch (...) {} }
        return false;
    }
}

bool VoiceMusicService::Seek(double positionSeconds, std::string* error) noexcept {
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->ready || !impl_->track || impl_->track->segments.empty()) {
            if (error) *error = impl_->preparing ? "music_still_preparing" : "music_not_ready";
            return false;
        }
        if (!std::isfinite(positionSeconds)) {
            if (error) *error = "music_seek_position_invalid";
            return false;
        }

        const double duration = impl_->track->durationSeconds;
        const double clamped = std::clamp(positionSeconds, 0.0, duration);
        const std::size_t segmentCount = impl_->track->segments.size();
        std::size_t targetSegment = static_cast<std::size_t>(
            clamped / kVoiceFrameSeconds);
        targetSegment = std::min(targetSegment, segmentCount);

        // Invalidate any already-encoded pre-seek audio. The persistent Opus
        // encoder itself intentionally stays alive and keeps its voice timeline;
        // only the PCM cursor changes, matching an always-running microphone.
        ++impl_->playbackGeneration;
        impl_->runtimeFrames.clear();
        impl_->encoderFinished = false;
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->sentSegments = 0;
        impl_->currentSegment = targetSegment;
        impl_->encoderSegment = targetSegment;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;

        if (targetSegment >= segmentCount) {
            // Seeking to the exact end finishes only the music override. The
            // 20 ms all-player silent baseline remains enabled and continuous.
            impl_->playing = false;
            impl_->targetMode = Impl::TargetMode::None;
            impl_->selectedPlayerIndices.clear();
            impl_->excludeSelf = false;
            impl_->encoderFinished = true;
        }

        impl_->error.clear();
        impl_->encoderCv.notify_all();
        ++impl_->revision;
        return true;
    } catch (...) {
        if (error) { try { *error = "music_seek_exception"; } catch (...) {} }
        return false;
    }
}

void VoiceMusicService::StopPlayback() noexcept {
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->playing = false;
        impl_->targetMode = Impl::TargetMode::None;
        impl_->selectedPlayerIndices.clear();
        impl_->excludeSelf = false;
        ++impl_->playbackGeneration;
        impl_->encoderSegment = 0;
        impl_->encoderFinished = false;
        impl_->runtimeFrames.clear();
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;
        impl_->encoderCv.notify_all();
        ++impl_->revision;
    } catch (...) {
        // Stop is best-effort during teardown; never let an exception escape
        // into the noexcept UE runtime tick/command boundary.
    }
}

void VoiceMusicService::Tick(SDK::UWorld* world, double nowSeconds) noexcept {
    if (!world) return;
    (void)nowSeconds;
    try {
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (!impl_->enabled) return;
        }

        if (!HasVoiceBroadcastAuthority(world)) {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            if (impl_->playing) {
                impl_->playing = false;
                impl_->targetMode = Impl::TargetMode::None;
                impl_->selectedPlayerIndices.clear();
                impl_->excludeSelf = false;
                ++impl_->playbackGeneration;
                impl_->encoderSegment = 0;
                impl_->encoderFinished = false;
            }
            if (impl_->error != "music_host_required") {
                impl_->error = "music_host_required";
                ++impl_->revision;
            }
            return;
        }

        const std::vector<native::PlayerHandle> players = native::Players(world);
        if (players.empty()) return;

        // The music service intentionally keeps the listen-server local
        // controller in the 20 ms voice timeline. Idle/selected playback sends
        // local silence unless the local player is itself an audio target; an
        // all-player request only omits the host when exclude_self=true.
        // Do not globally discard PlayerHandle::local here: the UI contract is
        // "selected self => local audio" and "play all without exclude self =>
        // local audio".

        std::size_t framesThisTick = 0;
        std::size_t payloadThisTick = 0;
        std::size_t rpcCallsThisTick = 0;
        std::size_t invalidRecipientsThisTick = 0;
        std::size_t localRecipientsThisTick = 0;
        while (framesThisTick < kVoiceFramesPerTick) {
            RuntimeVoiceFrame frame;
            std::vector<std::uint8_t> silentPacket;
            Impl::TargetMode mode = Impl::TargetMode::None;
            std::vector<int> selected;
            bool excludeSelf = false;
            bool playing = false;
            std::uint64_t generation = 0;
            std::shared_ptr<const PreparedTrack> activeTrack;
            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                if (!impl_->enabled || impl_->runtimeFrames.empty()) return;

                // Idle silence has no semantic history. If the game thread was
                // blocked, replaying a backlog would create an RPC burst whose
                // size scales with player count. Keep only the newest silent
                // slot. Music frames are not collapsed here.
                if (!impl_->playing && impl_->runtimeFrames.size() > 1u) {
                    while (impl_->runtimeFrames.size() > 1u) {
                        impl_->runtimeFrames.pop_front();
                        ++impl_->droppedRuntimeFrames;
                    }
                }

                frame = impl_->runtimeFrames.front();
                silentPacket = frame.audio ? impl_->latestSilentPacket : frame.packet;
                mode = impl_->targetMode;
                selected = impl_->selectedPlayerIndices;
                excludeSelf = impl_->excludeSelf;
                playing = impl_->playing;
                generation = impl_->playbackGeneration;
                activeTrack = impl_->track;
            }

            const bool activeAudioFrame =
                frame.audio && playing && activeTrack &&
                frame.playbackGeneration == generation &&
                frame.segmentIndex < activeTrack->segments.size();

            if (silentPacket.empty()) {
                if (frame.audio) {
                    std::lock_guard<std::mutex> lock(impl_->mutex);
                    if (!impl_->runtimeFrames.empty() &&
                        impl_->runtimeFrames.front().timelineId == frame.timelineId) {
                        impl_->runtimeFrames.pop_front();
                    }
                    ++impl_->droppedRuntimeFrames;
                    continue;
                }
                silentPacket = frame.packet;
            }
            if (silentPacket.empty()) {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                if (!impl_->runtimeFrames.empty() &&
                    impl_->runtimeFrames.front().timelineId == frame.timelineId) {
                    impl_->runtimeFrames.pop_front();
                }
                ++impl_->droppedRuntimeFrames;
                continue;
            }

            auto isAudioTarget = [&](const native::PlayerHandle& player) -> bool {
                if (!activeAudioFrame) return false;
                if (excludeSelf && player.local) return false;
                if (mode == Impl::TargetMode::All) return true;
                if (mode != Impl::TargetMode::Selected) return false;
                return std::find(selected.begin(), selected.end(), player.index) != selected.end();
            };

            // The baseline silence stream includes the host as well. The only
            // time the local controller is intentionally omitted is an active
            // playback request that explicitly says exclude_self=true.
            auto shouldDispatchToPlayer = [&](const native::PlayerHandle& player) -> bool {
                if (!player.local) return true;
                return !(activeAudioFrame && excludeSelf);
            };

            std::size_t audioTargetCount = 0;
            std::size_t voiceCandidateCount = 0;
            for (const auto& player : players) {
                if (isAudioTarget(player)) ++audioTargetCount;
                if (player.controller && shouldDispatchToPlayer(player)) {
                    ++voiceCandidateCount;
                }
            }
            bool cancelMissingTargets = activeAudioFrame && audioTargetCount == 0u;

            const std::size_t largestPacket = activeAudioFrame
                ? std::max(frame.packet.size(), silentPacket.size())
                : silentPacket.size();
            const std::size_t projectedBytes =
                largestPacket * std::max<std::size_t>(voiceCandidateCount, 1u);
            if (framesThisTick > 0 &&
                payloadThisTick + projectedBytes > kVoicePayloadBudgetPerTick) {
                break;
            }

            std::size_t sentSilent = 0;
            std::size_t sentAudio = 0;
            std::vector<int> actualAudioRecipients;
            actualAudioRecipients.reserve(audioTargetCount);

            for (const auto& player : players) {
                // LocalController is a valid recipient for this feature. Keep
                // it in the exact same guarded/per-recipient TArray path as
                // remote players. Only an explicit exclude_self request may
                // suppress its Client_RecieveVoiceData call.
                if (!shouldDispatchToPlayer(player)) {
                    ++localRecipientsThisTick;
                    continue;
                }
                if (rpcCallsThisTick >= kMaxVoiceRpcCallsPerTick) break;
                if (!player.controller || !player.state) {
                    ++invalidRecipientsThisTick;
                    continue;
                }
                if (!IsReadableSdkObject(player.controller) ||
                    !IsReadableSdkObject(player.state)) {
                    ++invalidRecipientsThisTick;
                    continue;
                }
                if (!native::IsLiveActor(player.controller, world) ||
                    !native::IsLiveActor(player.state, world)) {
                    ++invalidRecipientsThisTick;
                    continue;
                }
                if (!player.controller->IsA(SDK::AMP_PlayerController_C::StaticClass())) {
                    ++invalidRecipientsThisTick;
                    continue;
                }

                SDK::ABPCharacter_Demo_C* targetPawn = nullptr;
                SDK::FBPUniqueNetId targetId{};
                std::string identityError;
                if (!TargetVoiceIdentity(player, &targetPawn, &targetId, &identityError) ||
                    !native::IsLiveActor(targetPawn, world)) {
                    ++invalidRecipientsThisTick;
                    continue;
                }

                const bool sendAudio = activeAudioFrame && isAudioTarget(player);
                const std::vector<std::uint8_t>& packetForRecipient =
                    sendAudio ? frame.packet : silentPacket;
                if (packetForRecipient.empty()) continue;

                // IMPORTANT: create a fresh SDK TArray/backing allocation for
                // every recipient, exactly like the supplied working
                // VoiceBroadcastManager. The generated SDK wrapper performs a
                // shallow TArray assignment into an OutParm/ReferenceParm.
                // Reusing one backing allocation across many ProcessEvent calls
                // is unsafe under Blueprint/RPC marshalling and became visible
                // as player count increased.
                ScopedSdkByteArray voiceForRecipient(packetForRecipient);
                if (!voiceForRecipient.IsValid() ||
                    voiceForRecipient.Num() != static_cast<int>(packetForRecipient.size())) {
                    ++invalidRecipientsThisTick;
                    continue;
                }

                auto* controller = static_cast<SDK::AMP_PlayerController_C*>(player.controller);
                controller->Client_RecieveVoiceData(
                    targetPawn, voiceForRecipient, false, targetId);
                ++rpcCallsThisTick;

                if (sendAudio) {
                    ++sentAudio;
                    actualAudioRecipients.push_back(player.index);
                } else {
                    ++sentSilent;
                }
            }

            if (activeAudioFrame && sentAudio == 0u) {
                cancelMissingTargets = true;
            }

            {
                std::lock_guard<std::mutex> lock(impl_->mutex);
                if (!impl_->runtimeFrames.empty() &&
                    impl_->runtimeFrames.front().timelineId == frame.timelineId) {
                    impl_->runtimeFrames.pop_front();
                }
                impl_->silentFramesSent += sentSilent;
                impl_->audioFramesSent += sentAudio;
                impl_->skippedInvalidRecipients += invalidRecipientsThisTick;
                impl_->skippedLocalRecipients += localRecipientsThisTick;
                impl_->lastRemoteCandidateCount = voiceCandidateCount;
                impl_->lastVoiceRpcCalls = rpcCallsThisTick;
                impl_->peakVoiceRpcCalls = std::max(impl_->peakVoiceRpcCalls, rpcCallsThisTick);
                invalidRecipientsThisTick = 0;
                localRecipientsThisTick = 0;

                if (cancelMissingTargets && impl_->playing &&
                    impl_->playbackGeneration == generation) {
                    impl_->playing = false;
                    impl_->targetMode = Impl::TargetMode::None;
                    impl_->selectedPlayerIndices.clear();
                    impl_->excludeSelf = false;
                    ++impl_->playbackGeneration;
                    impl_->encoderSegment = 0;
                    impl_->encoderFinished = false;
                    impl_->recipients.clear();
                    impl_->recipientCursor = 0;
                    impl_->error = "music_no_recipients";
                    ++impl_->revision;
                } else if (activeAudioFrame && sentAudio > 0u &&
                           impl_->playing && impl_->playbackGeneration == generation &&
                           impl_->track == activeTrack) {
                    impl_->recipients = std::move(actualAudioRecipients);
                    impl_->recipientCursor = sentAudio;
                    ++impl_->sentSegments;
                    impl_->currentSegment = frame.segmentIndex + 1u;
                    const bool finalAudioFrame =
                        frame.segmentIndex + 1u >= activeTrack->segments.size();
                    if (finalAudioFrame) {
                        impl_->playing = false;
                        impl_->targetMode = Impl::TargetMode::None;
                        impl_->selectedPlayerIndices.clear();
                        impl_->excludeSelf = false;
                        impl_->encoderSegment = 0;
                        impl_->encoderFinished = false;
                        impl_->recipients.clear();
                        impl_->recipientCursor = 0;
                        LogInfo(
                            "Music playback completed: audio_frames=%llu; all-player 20ms silent stream continues.",
                            static_cast<unsigned long long>(activeTrack->segments.size()));
                    }
                    ++impl_->revision;
                }
            }

            ++framesThisTick;
            payloadThisTick += projectedBytes;
        }
    } catch (const std::exception& ex) {
        try {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->playing = false;
            impl_->targetMode = Impl::TargetMode::None;
            impl_->selectedPlayerIndices.clear();
            impl_->excludeSelf = false;
            ++impl_->playbackGeneration;
            impl_->encoderSegment = 0;
            impl_->encoderFinished = false;
            impl_->recipients.clear();
            impl_->recipientCursor = 0;
            impl_->error = std::string("music_tick_exception:") + ex.what();
            ++impl_->revision;
            LogWarning("Music runtime exception: %s.", ex.what());
        } catch (...) {}
    } catch (...) {
        try {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->playing = false;
            impl_->targetMode = Impl::TargetMode::None;
            impl_->selectedPlayerIndices.clear();
            impl_->excludeSelf = false;
            ++impl_->playbackGeneration;
            impl_->encoderSegment = 0;
            impl_->encoderFinished = false;
            impl_->recipients.clear();
            impl_->recipientCursor = 0;
            impl_->error = "music_tick_exception";
            ++impl_->revision;
            LogWarning("Music runtime failed with an unknown exception.");
        } catch (...) {}
    }
}

std::string VoiceMusicService::StateJson() const {
    try {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::size_t segmentCount = impl_->track ? impl_->track->segments.size() : 0u;
    const double duration = impl_->track ? impl_->track->durationSeconds : 0.0;
    const double position = std::min(
        duration, static_cast<double>(impl_->currentSegment) * kVoiceFrameSeconds);
    const char* mode = impl_->targetMode == Impl::TargetMode::Selected
        ? "selected"
        : (impl_->targetMode == Impl::TargetMode::All ? "all" : "none");
    std::ostringstream out;
    out << "\"revision\":" << impl_->revision
        << ",\"enabled\":" << (impl_->enabled ? "true" : "false")
        << ",\"encoder_ready\":" << (impl_->encoderReady ? "true" : "false")
        << ",\"encoder_warmup_frames\":" << impl_->encoderWarmupFrames
        << ",\"silent_frames_encoded\":" << impl_->silentFramesEncoded
        << ",\"audio_frames_encoded\":" << impl_->audioFramesEncoded
        << ",\"silent_frames_sent\":" << impl_->silentFramesSent
        << ",\"audio_frames_sent\":" << impl_->audioFramesSent
        << ",\"voice_frames_per_tick_cap\":" << kVoiceFramesPerTick
        << ",\"voice_rpc_per_tick_cap\":" << kMaxVoiceRpcCallsPerTick
        << ",\"last_remote_candidates\":" << impl_->lastRemoteCandidateCount
        << ",\"last_voice_candidates\":" << impl_->lastRemoteCandidateCount
        << ",\"last_voice_rpc_calls\":" << impl_->lastVoiceRpcCalls
        << ",\"peak_voice_rpc_calls\":" << impl_->peakVoiceRpcCalls
        << ",\"skipped_invalid_recipients\":" << impl_->skippedInvalidRecipients
        << ",\"skipped_local_recipients\":" << impl_->skippedLocalRecipients
        << ",\"explicitly_excluded_local_recipients\":" << impl_->skippedLocalRecipients
        << ",\"latest_silent_packet_bytes\":" << impl_->latestSilentPacket.size()
        << ",\"runtime_queue_frames\":" << impl_->runtimeFrames.size()
        << ",\"dropped_runtime_frames\":" << impl_->droppedRuntimeFrames
        << ",\"preparing\":" << (impl_->preparing ? "true" : "false")
        << ",\"ready\":" << (impl_->ready ? "true" : "false")
        << ",\"playing\":" << (impl_->playing ? "true" : "false")
        << ",\"converted\":" << (impl_->converted ? "true" : "false")
        << ",\"original_path\":\"" << JsonEscape(impl_->originalPath) << "\""
        << ",\"prepared_path\":\"" << JsonEscape(impl_->preparedPath) << "\""
        << ",\"error\":\"" << JsonEscape(impl_->error) << "\""
        << ",\"duration_seconds\":" << duration
        << ",\"position_seconds\":" << position
        << ",\"segment_count\":" << segmentCount
        << ",\"current_segment\":" << impl_->currentSegment
        << ",\"sent_segments\":" << impl_->sentSegments
        << ",\"target_mode\":\"" << mode << "\""
        << ",\"exclude_self\":" << (impl_->excludeSelf ? "true" : "false")
        << ",\"selected_player_indices\":[";
    for (std::size_t i = 0; i < impl_->selectedPlayerIndices.size(); ++i) {
        if (i) out << ',';
        out << impl_->selectedPlayerIndices[i];
    }
    out << ']';
    return out.str();
    } catch (...) {
        return "\"revision\":0,\"enabled\":false,\"encoder_ready\":false,\"encoder_warmup_frames\":0,\"silent_frames_encoded\":0,\"audio_frames_encoded\":0,\"silent_frames_sent\":0,\"audio_frames_sent\":0,\"latest_silent_packet_bytes\":0,\"runtime_queue_frames\":0,\"dropped_runtime_frames\":0,\"preparing\":false,\"ready\":false,\"playing\":false,\"converted\":false,\"original_path\":\"\",\"prepared_path\":\"\",\"error\":\"music_state_exception\",\"duration_seconds\":0,\"position_seconds\":0,\"segment_count\":0,\"current_segment\":0,\"sent_segments\":0,\"target_mode\":\"none\",\"exclude_self\":false,\"selected_player_indices\":[]";
    }
}

void VoiceMusicService::Shutdown() noexcept {
    if (!impl_) return;
    std::thread worker;
    std::thread encoderWorker;
    std::filesystem::path temp;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->workerStop && impl_->encoderStop &&
            !impl_->worker.joinable() && !impl_->encoderWorker.joinable()) {
            return;
        }
        impl_->workerStop = true;
        impl_->encoderStop = true;
        impl_->enabled = false;
        impl_->encoderReady = false;
        impl_->encoderWarmupFrames = 0;
        impl_->requestedSerial.fetch_add(1, std::memory_order_acq_rel);
        impl_->pendingSerial = 0;
        impl_->pendingSource.clear();
        impl_->preparing = false;
        impl_->ready = false;
        impl_->playing = false;
        impl_->targetMode = Impl::TargetMode::None;
        impl_->selectedPlayerIndices.clear();
        impl_->excludeSelf = false;
        ++impl_->playbackGeneration;
        impl_->encoderSegment = 0;
        impl_->encoderFinished = false;
        impl_->runtimeFrames.clear();
        impl_->track.reset();
        impl_->recipients.clear();
        impl_->recipientCursor = 0;
        impl_->nextSegmentAt = 0.0;
        impl_->segmentStartedAt = 0.0;
        impl_->segmentStarted = false;
        temp = std::move(impl_->ownedTempPath);
        impl_->cv.notify_all();
        impl_->encoderCv.notify_all();
        worker = std::move(impl_->worker);
        encoderWorker = std::move(impl_->encoderWorker);
    }
    if (worker.joinable()) worker.join();
    if (encoderWorker.joinable()) encoderWorker.join();
    if (!temp.empty()) {
        std::error_code ec;
        std::filesystem::remove(temp, ec);
    }
}

} // namespace semod
