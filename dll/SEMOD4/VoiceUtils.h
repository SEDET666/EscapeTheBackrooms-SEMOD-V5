#pragma once

#if defined(_WIN32)
#include <Windows.h>
#include <mmsystem.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

#include <opus.h>

namespace semod {

class VoiceUtils final {
public:
    static constexpr int SAMPLE_RATE = 24000;
    static constexpr int CHANNELS = 1;
    static constexpr int FRAME_DURATION_MS = 20;
    static constexpr int SAMPLES_PER_FRAME =
        (SAMPLE_RATE * FRAME_DURATION_MS) / 1000;
    static constexpr int MAX_OPUS_FRAME_SIZE_BYTES = 1024;
    static constexpr int FRAMES_PER_TWO_SECONDS =
        2000 / FRAME_DURATION_MS;

    struct WavPcmInfo final {
        std::uint16_t formatTag = 0;
        std::uint16_t channels = 0;
        std::uint32_t sampleRate = 0;
        std::uint32_t byteRate = 0;
        std::uint16_t blockAlign = 0;
        std::uint16_t bitsPerSample = 0;
        std::uint64_t dataOffset = 0;
        std::uint64_t dataBytes = 0;

        [[nodiscard]] bool IsPcm16Mono() const noexcept {
            return formatTag == 1u && channels == 1u && bitsPerSample == 16u &&
                blockAlign == 2u;
        }

        [[nodiscard]] bool IsSupportedInputRate() const noexcept {
            return sampleRate >= 24000u && sampleRate <= 24400u;
        }
    };

    static OpusDecoder* CreateDecoder() noexcept {
        int error = 0;
        OpusDecoder* dec = opus_decoder_create(SAMPLE_RATE, CHANNELS, &error);
        return error == OPUS_OK ? dec : nullptr;
    }

    static OpusEncoder* CreateEncoder() noexcept {
        int error = 0;
        OpusEncoder* enc = opus_encoder_create(
            SAMPLE_RATE, CHANNELS, OPUS_APPLICATION_VOIP, &error);
        if (error == OPUS_OK && enc) {
            opus_encoder_ctl(enc, OPUS_SET_BITRATE(24000));
            opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        }
        return error == OPUS_OK ? enc : nullptr;
    }

    static void DestroyDecoder(OpusDecoder* dec) noexcept {
        if (dec) opus_decoder_destroy(dec);
    }

    static void DestroyEncoder(OpusEncoder* enc) noexcept {
        if (enc) opus_encoder_destroy(enc);
    }

    static void ResetDecoder(OpusDecoder* dec) noexcept {
        if (dec) opus_decoder_ctl(dec, OPUS_RESET_STATE);
    }

    static std::uint16_t ReadU16LE(const std::uint8_t* p) noexcept {
        return static_cast<std::uint16_t>(p[0]) |
            (static_cast<std::uint16_t>(p[1]) << 8u);
    }

    static std::uint32_t ReadU32LE(const std::uint8_t* p) noexcept {
        return static_cast<std::uint32_t>(p[0]) |
            (static_cast<std::uint32_t>(p[1]) << 8u) |
            (static_cast<std::uint32_t>(p[2]) << 16u) |
            (static_cast<std::uint32_t>(p[3]) << 24u);
    }

    // Parse RIFF chunk-by-chunk and return the actual `data` region.  Do not
    // assume a 44-byte WAV header: LIST/JUNK/bext/fact/etc. may legally appear
    // before PCM and were the source of the old leading-noise bug.
    static bool ParseWavPcmFile(
        std::ifstream& stream,
        WavPcmInfo* outInfo,
        std::string* error = nullptr) {
        if (!outInfo) return false;
        *outInfo = {};

        stream.clear();
        stream.seekg(0, std::ios::beg);
        std::array<std::uint8_t, 12> riff{};
        if (!stream.read(reinterpret_cast<char*>(riff.data()), riff.size())) {
            if (error) *error = "wav_header_too_small";
            return false;
        }
        if (std::memcmp(riff.data(), "RIFF", 4) != 0 ||
            std::memcmp(riff.data() + 8, "WAVE", 4) != 0) {
            if (error) *error = "wav_riff_or_wave_missing";
            return false;
        }

        bool haveFmt = false;
        bool haveData = false;
        WavPcmInfo info{};
        for (;;) {
            std::array<std::uint8_t, 8> chunkHeader{};
            const std::streamoff headerOffset = stream.tellg();
            if (headerOffset < 0 ||
                !stream.read(reinterpret_cast<char*>(chunkHeader.data()), chunkHeader.size())) {
                break;
            }

            const std::uint32_t chunkSize = ReadU32LE(chunkHeader.data() + 4);
            const std::uint64_t payloadOffset =
                static_cast<std::uint64_t>(headerOffset) + 8u;
            const std::uint64_t paddedSize =
                static_cast<std::uint64_t>(chunkSize) + (chunkSize & 1u);

            if (std::memcmp(chunkHeader.data(), "fmt ", 4) == 0) {
                if (chunkSize < 16u || chunkSize > 4096u) {
                    if (error) *error = "wav_fmt_chunk_invalid";
                    return false;
                }
                std::vector<std::uint8_t> fmt(chunkSize);
                if (!stream.read(reinterpret_cast<char*>(fmt.data()), fmt.size())) {
                    if (error) *error = "wav_fmt_chunk_truncated";
                    return false;
                }
                info.formatTag = ReadU16LE(fmt.data());
                info.channels = ReadU16LE(fmt.data() + 2);
                info.sampleRate = ReadU32LE(fmt.data() + 4);
                info.byteRate = ReadU32LE(fmt.data() + 8);
                info.blockAlign = ReadU16LE(fmt.data() + 12);
                info.bitsPerSample = ReadU16LE(fmt.data() + 14);
                haveFmt = true;
                if (chunkSize & 1u) stream.seekg(1, std::ios::cur);
            } else if (std::memcmp(chunkHeader.data(), "data", 4) == 0) {
                // Keep the first real data chunk, but do not assume fmt must
                // precede it. RIFF chunks are ordered by convention, not by
                // the parser contract. Once both chunks are known the caller
                // seeks back to dataOffset and consumes PCM only.
                if (!haveData) {
                    info.dataOffset = payloadOffset;
                    info.dataBytes = chunkSize;
                    haveData = true;
                }
                if (haveFmt) break;
                if (paddedSize > static_cast<std::uint64_t>(
                        std::numeric_limits<std::streamoff>::max())) {
                    if (error) *error = "wav_chunk_too_large";
                    return false;
                }
                stream.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
            } else {
                if (paddedSize > static_cast<std::uint64_t>(
                        std::numeric_limits<std::streamoff>::max())) {
                    if (error) *error = "wav_chunk_too_large";
                    return false;
                }
                stream.seekg(static_cast<std::streamoff>(paddedSize), std::ios::cur);
            }

            if (!stream.good()) {
                if (error) *error = "wav_chunk_seek_failed";
                return false;
            }
        }

        if (!haveFmt) {
            if (error) *error = "wav_fmt_chunk_missing";
            return false;
        }
        if (!haveData || info.dataBytes == 0u) {
            if (error) *error = "wav_data_chunk_missing";
            return false;
        }
        *outInfo = info;
        return true;
    }


    static bool ParseWavPcmMemory(
        const std::uint8_t* data,
        std::size_t size,
        WavPcmInfo* outInfo,
        std::string* error = nullptr) noexcept {
        if (!outInfo) return false;
        *outInfo = {};
        if (!data || size < 12u ||
            std::memcmp(data, "RIFF", 4) != 0 ||
            std::memcmp(data + 8, "WAVE", 4) != 0) {
            if (error) *error = "wav_riff_or_wave_missing";
            return false;
        }

        bool haveFmt = false;
        bool haveData = false;
        WavPcmInfo info{};
        std::size_t pos = 12u;
        while (pos + 8u <= size) {
            const std::uint8_t* header = data + pos;
            const std::uint32_t chunkSize = ReadU32LE(header + 4);
            const std::size_t payload = pos + 8u;
            const std::uint64_t padded64 =
                static_cast<std::uint64_t>(chunkSize) + (chunkSize & 1u);
            if (padded64 > std::numeric_limits<std::size_t>::max() ||
                payload > size || padded64 > size - payload) {
                if (error) *error = "wav_chunk_truncated";
                return false;
            }
            const std::size_t padded = static_cast<std::size_t>(padded64);

            if (std::memcmp(header, "fmt ", 4) == 0) {
                if (chunkSize < 16u || chunkSize > 4096u) {
                    if (error) *error = "wav_fmt_chunk_invalid";
                    return false;
                }
                const std::uint8_t* fmt = data + payload;
                info.formatTag = ReadU16LE(fmt);
                info.channels = ReadU16LE(fmt + 2);
                info.sampleRate = ReadU32LE(fmt + 4);
                info.byteRate = ReadU32LE(fmt + 8);
                info.blockAlign = ReadU16LE(fmt + 12);
                info.bitsPerSample = ReadU16LE(fmt + 14);
                haveFmt = true;
            } else if (std::memcmp(header, "data", 4) == 0 && !haveData) {
                info.dataOffset = static_cast<std::uint64_t>(payload);
                info.dataBytes = chunkSize;
                haveData = true;
            }

            pos = payload + padded;
            if (haveFmt && haveData) break;
        }

        if (!haveFmt) {
            if (error) *error = "wav_fmt_chunk_missing";
            return false;
        }
        if (!haveData || info.dataBytes == 0u) {
            if (error) *error = "wav_data_chunk_missing";
            return false;
        }
        if (info.dataOffset > size || info.dataBytes > size - info.dataOffset) {
            if (error) *error = "wav_data_chunk_truncated";
            return false;
        }
        *outInfo = info;
        return true;
    }

    static int DecodeUE4Packet(
        OpusDecoder* decoder,
        const std::uint8_t* inData,
        int inLen,
        std::int16_t* outPcm,
        int maxOutSamples) noexcept {
        if (!decoder || !inData || inLen < 4 || !outPcm || maxOutSamples <= 0) {
            return 0;
        }

        const int numFrames = static_cast<int>(inData[0]);
        if (numFrames <= 0) return 0;

        const int headerSize = 2 + (numFrames * 2);
        if (inLen < headerSize) return 0;

        const std::uint8_t* offsetsPtr = inData + 2;
        const std::uint8_t* dataStart = inData + headerSize;
        const int dataTotalLen = inLen - headerSize;

        std::uint16_t lastOffset = 0;
        int currentDataOffset = 0;
        int totalDecodedSamples = 0;

        for (int i = 0; i < numFrames; ++i) {
            const std::uint16_t offset = ReadU16LE(offsetsPtr + i * 2);
            if (offset == 0 || offset < lastOffset) return 0;

            const int frameSize = static_cast<int>(offset - lastOffset);
            if (frameSize <= 0 || currentDataOffset + frameSize > dataTotalLen) {
                return 0;
            }
            if (totalDecodedSamples + SAMPLES_PER_FRAME > maxOutSamples) break;

            const int decoded = opus_decode(
                decoder,
                dataStart + currentDataOffset,
                frameSize,
                outPcm + totalDecodedSamples,
                std::min(
                    SAMPLES_PER_FRAME,
                    maxOutSamples - totalDecodedSamples),
                0);
            if (decoded <= 0) return 0;
            totalDecodedSamples += decoded;
            currentDataOffset += frameSize;
            lastOffset = offset;
        }

        return totalDecodedSamples;
    }

    static int EncodeToRawBuffer(
        OpusEncoder* encoder,
        const std::int16_t* pcmData,
        int pcmSamples,
        std::uint8_t* outBuffer,
        int maxOutSize) noexcept {
        if (!encoder || !pcmData || pcmSamples <= 0 || !outBuffer || maxOutSize < 5) {
            return 0;
        }

        std::array<std::uint8_t, MAX_OPUS_FRAME_SIZE_BYTES> opusBuffer{};
        const int encodedBytes = opus_encode(
            encoder,
            pcmData,
            pcmSamples,
            opusBuffer.data(),
            static_cast<opus_int32>(opusBuffer.size()));
        if (encodedBytes <= 0 || encodedBytes + 4 > maxOutSize) return 0;

        outBuffer[0] = 1;
        outBuffer[1] = 0; // Preserve EasyVoice/UE4 packet compatibility.
        const std::uint16_t frameOffset =
            static_cast<std::uint16_t>(encodedBytes);
        outBuffer[2] = static_cast<std::uint8_t>(frameOffset & 0xFFu);
        outBuffer[3] = static_cast<std::uint8_t>((frameOffset >> 8u) & 0xFFu);
        std::memcpy(outBuffer + 4, opusBuffer.data(),
            static_cast<std::size_t>(encodedBytes));
        return 4 + encodedBytes;
    }

    static bool EncodeFrame(
        OpusEncoder* encoder,
        const std::int16_t* pcmData,
        int pcmSamples,
        std::vector<std::uint8_t>* outFrame) {
        if (!outFrame) return false;
        outFrame->clear();
        if (!encoder || !pcmData || pcmSamples != SAMPLES_PER_FRAME) return false;
        std::array<std::uint8_t, MAX_OPUS_FRAME_SIZE_BYTES> encoded{};
        const int bytes = opus_encode(
            encoder,
            pcmData,
            pcmSamples,
            encoded.data(),
            static_cast<opus_int32>(encoded.size()));
        if (bytes <= 0) return false;
        outFrame->assign(encoded.begin(), encoded.begin() + bytes);
        return true;
    }

    // Build one UE4/EasyVoice-compatible packet from several 20 ms Opus
    // frames.  The second header byte is intentionally left at zero because
    // the supplied working encoder used that exact wire format.  SEMOD keeps
    // its segment id out-of-band instead of repurposing an undocumented byte.
    static bool BuildUE4Packet(
        const std::vector<std::vector<std::uint8_t>>& frames,
        std::vector<std::uint8_t>* outPacket) {
        if (!outPacket || frames.empty() || frames.size() > 255u) return false;
        std::size_t payloadBytes = 0;
        for (const auto& frame : frames) {
            if (frame.empty()) return false;
            payloadBytes += frame.size();
            if (payloadBytes > 0xFFFFu) return false;
        }

        const std::size_t headerBytes = 2u + frames.size() * 2u;
        outPacket->assign(headerBytes + payloadBytes, 0u);
        (*outPacket)[0] = static_cast<std::uint8_t>(frames.size());
        (*outPacket)[1] = 0u;

        std::size_t cumulative = 0;
        std::size_t payloadOffset = headerBytes;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const auto& frame = frames[i];
            cumulative += frame.size();
            const auto offset = static_cast<std::uint16_t>(cumulative);
            (*outPacket)[2u + i * 2u] = static_cast<std::uint8_t>(offset & 0xFFu);
            (*outPacket)[3u + i * 2u] =
                static_cast<std::uint8_t>((offset >> 8u) & 0xFFu);
            std::memcpy(outPacket->data() + payloadOffset, frame.data(), frame.size());
            payloadOffset += frame.size();
        }
        return true;
    }


    // A short fade-in on the first real PCM frame removes the independent
    // hard-onset click that can remain even when the RIFF data chunk is parsed
    // correctly.  This does not hide malformed metadata-as-PCM; that bug is
    // handled separately by ParseWavPcmFile/ParseWavPcmMemory.
    static void ApplyFadeIn(
        std::array<std::int16_t, SAMPLES_PER_FRAME>* frame,
        std::size_t fadeSamples = SAMPLE_RATE / 200) noexcept {
        if (!frame || fadeSamples == 0u) return;
        fadeSamples = std::min<std::size_t>(fadeSamples, frame->size());
        for (std::size_t i = 0; i < fadeSamples; ++i) {
            const double gain = fadeSamples <= 1u
                ? 1.0
                : static_cast<double>(i) / static_cast<double>(fadeSamples - 1u);
            const double value = static_cast<double>((*frame)[i]) * gain;
            (*frame)[i] = static_cast<std::int16_t>(std::clamp(
                value,
                static_cast<double>(std::numeric_limits<std::int16_t>::min()),
                static_cast<double>(std::numeric_limits<std::int16_t>::max())));
        }
    }

    // Natural EOF helper.  A short final frame is zero-padded to a complete
    // 20 ms Opus frame and its real tail is faded to zero, preventing the
    // abrupt DC discontinuity/click that the old sender produced.
    static void CopyFinalFrameWithFade(
        const std::int16_t* source,
        std::size_t sourceSamples,
        std::array<std::int16_t, SAMPLES_PER_FRAME>* outFrame) noexcept {
        if (!outFrame) return;
        outFrame->fill(0);
        if (!source || sourceSamples == 0) return;
        sourceSamples = std::min<std::size_t>(sourceSamples, SAMPLES_PER_FRAME);
        std::copy_n(source, sourceSamples, outFrame->begin());
        if (sourceSamples >= SAMPLES_PER_FRAME) return;

        // Fade over up to the last 10 ms of real PCM, then the padded silence
        // completes the 20 ms frame.
        const std::size_t fadeSamples =
            std::min<std::size_t>(sourceSamples, SAMPLE_RATE / 100);
        const std::size_t fadeStart = sourceSamples - fadeSamples;
        for (std::size_t i = 0; i < fadeSamples; ++i) {
            const double gain = fadeSamples <= 1u
                ? 0.0
                : static_cast<double>(fadeSamples - 1u - i) /
                    static_cast<double>(fadeSamples - 1u);
            const double value = static_cast<double>((*outFrame)[fadeStart + i]) * gain;
            (*outFrame)[fadeStart + i] = static_cast<std::int16_t>(
                std::clamp(
                    value,
                    static_cast<double>(std::numeric_limits<std::int16_t>::min()),
                    static_cast<double>(std::numeric_limits<std::int16_t>::max())));
        }
    }
};

#if defined(_WIN32)
// Small RAII waveOut helper retained for local diagnostics/preview paths.  Its
// Stop() implementation explicitly resets the device, unprepares every queued
// WAVEHDR and releases backing buffers before closing the handle.  This avoids
// stale queued audio leaking into a replay after Stop()/Play().
class AudioPlaybackManager final {
public:
    AudioPlaybackManager() = default;
    ~AudioPlaybackManager() { Stop(); }

    AudioPlaybackManager(const AudioPlaybackManager&) = delete;
    AudioPlaybackManager& operator=(const AudioPlaybackManager&) = delete;

    bool PlayPcm16Mono24000(const std::vector<std::int16_t>& pcm) {
        if (pcm.empty()) return false;

        // Stop/reopen under the same lock.  StopLocked() deliberately keeps the
        // old HWAVEOUT + backing storage alive if the driver still owns a
        // prepared header.  Never overwrite that live handle with a new
        // waveOutOpen call; doing so can leak the old queue and re-expose stale
        // buffers on rapid Stop()->Play().
        std::lock_guard<std::mutex> lock(mutex_);
        StopLocked();
        if (waveOut_ != nullptr) return false;

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 1;
        format.nSamplesPerSec = VoiceUtils::SAMPLE_RATE;
        format.wBitsPerSample = 16;
        format.nBlockAlign = 2;
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;

        if (waveOutOpen(&waveOut_, WAVE_MAPPER, &format, 0, 0,
                CALLBACK_NULL) != MMSYSERR_NOERROR) {
            waveOut_ = nullptr;
            return false;
        }

        buffers_.emplace_back(
            reinterpret_cast<const std::uint8_t*>(pcm.data()),
            reinterpret_cast<const std::uint8_t*>(pcm.data()) +
                pcm.size() * sizeof(std::int16_t));
        headers_.resize(1);
        headers_[0] = {};
        headers_[0].lpData = reinterpret_cast<LPSTR>(buffers_[0].data());
        headers_[0].dwBufferLength = static_cast<DWORD>(buffers_[0].size());
        if (waveOutPrepareHeader(waveOut_, &headers_[0], sizeof(WAVEHDR)) !=
            MMSYSERR_NOERROR) {
            StopLocked();
            return false;
        }
        if (waveOutWrite(waveOut_, &headers_[0], sizeof(WAVEHDR)) !=
            MMSYSERR_NOERROR) {
            StopLocked();
            return false;
        }
        return true;
    }

    void Stop() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        StopLocked();
    }

private:
    void StopLocked() noexcept {
        if (!waveOut_) {
            headers_.clear();
            buffers_.clear();
            return;
        }

        // waveOutReset returns all queued buffers to the application.  Do
        // not release their backing vectors until every WAVEHDR is actually
        // unprepared and the device handle is closed: freeing a still-prepared
        // buffer is exactly the use-after-free pattern that caused old
        // Stop()/replay crashes.
        waveOutReset(waveOut_);

        // waveOutReset is asynchronous with respect to driver callbacks on some
        // devices.  Wait briefly for every queued header to leave WHDR_INQUEUE
        // before unpreparing; otherwise a rapid Stop()->Play() can keep an old
        // buffer owned by winmm and replay stale audio on the next open.
        for (int attempt = 0; attempt < 200; ++attempt) {
            bool anyQueued = false;
            for (const auto& header : headers_) {
                if ((header.dwFlags & WHDR_INQUEUE) != 0u) {
                    anyQueued = true;
                    break;
                }
            }
            if (!anyQueued) break;
            Sleep(1);
        }

        bool allUnprepared = true;
        for (auto& header : headers_) {
            if ((header.dwFlags & WHDR_PREPARED) == 0u) continue;
            MMRESULT result = WAVERR_STILLPLAYING;
            for (int attempt = 0; attempt < 200; ++attempt) {
                result = waveOutUnprepareHeader(
                    waveOut_, &header, sizeof(WAVEHDR));
                if (result == MMSYSERR_NOERROR) break;
                if (result != WAVERR_STILLPLAYING) break;
                waveOutReset(waveOut_);
                Sleep(1);
            }
            if (result != MMSYSERR_NOERROR) allUnprepared = false;
        }
        if (!allUnprepared) {
            // Keep the handle and backing buffers alive.  A later Stop() can
            // retry cleanup; retaining memory is safer than freeing memory
            // still owned by winmm.
            return;
        }

        MMRESULT closeResult = waveOutClose(waveOut_);
        for (int attempt = 0;
             closeResult == WAVERR_STILLPLAYING && attempt < 100;
             ++attempt) {
            waveOutReset(waveOut_);
            Sleep(1);
            closeResult = waveOutClose(waveOut_);
        }
        if (closeResult != MMSYSERR_NOERROR) {
            // Same ownership rule: never free backing buffers while winmm may
            // still own the device/header state.
            return;
        }

        waveOut_ = nullptr;
        headers_.clear();
        buffers_.clear();
    }

    std::mutex mutex_;
    HWAVEOUT waveOut_ = nullptr;
    std::vector<WAVEHDR> headers_;
    std::vector<std::vector<std::uint8_t>> buffers_;
};
#endif // defined(_WIN32)

} // namespace semod
