#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "voice/voice_chat.hpp"
#include "voice/audio_gain.hpp"
#include "media/media_foundation.hpp"
#include "ui/chat_window.hpp"

#include <audioclient.h>
#include <avrt.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <opus.h>
extern "C" {
#include <rnnoise.h>
}
#include <winrt/base.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <tuple>

namespace pearsonal {
namespace {

using Microsoft::WRL::ComPtr;

/// @brief Enumerates active Windows audio devices in the selected direction.
std::vector<AudioEndpoint> enumerateEndpoints(IMMDeviceEnumerator& enumerator, EDataFlow direction) {
    ComPtr<IMMDeviceCollection> collection;
    UINT count = 0;
    if (FAILED(enumerator.EnumAudioEndpoints(direction, DEVICE_STATE_ACTIVE, collection.GetAddressOf())) ||
        FAILED(collection->GetCount(&count)))
        return {};

    std::vector<AudioEndpoint> endpoints;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> endpoint;
        LPWSTR id = nullptr;
        if (FAILED(collection->Item(index, endpoint.GetAddressOf())) || FAILED(endpoint->GetId(&id)))
            continue;
        AudioEndpoint item{winrt::to_string(id), "Audio device"};
        CoTaskMemFree(id);
        ComPtr<IPropertyStore> properties;
        if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, properties.GetAddressOf()))) {
            PROPVARIANT name{};
            if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR &&
                name.pwszVal)
                item.name = winrt::to_string(name.pwszVal);
            PropVariantClear(&name);
        }
        endpoints.push_back(std::move(item));
    }
    return endpoints;
}

} // namespace

AudioEndpoints listAudioEndpoints() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return {};
    AudioEndpoints endpoints;
    {
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                       IID_PPV_ARGS(enumerator.GetAddressOf())))) {
            endpoints.microphones = enumerateEndpoints(*enumerator.Get(), eCapture);
            endpoints.speakers = enumerateEndpoints(*enumerator.Get(), eRender);
        }
    }
    if (SUCCEEDED(initialized))
        CoUninitialize();
    return endpoints;
}

} // namespace pearsonal

namespace pearsonal::quic {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Samples = std::array<opus_int16, voiceFrameSamples>;
using Mix = std::array<int, voiceFrameSamples>;
using Encoder = std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)>;
using Decoder = std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)>;

constexpr auto voicePlayoutDelay = 60ms;
constexpr auto maxVoicePlayoutDelay = 120ms;
constexpr auto soundboardPlayoutDelay = 40ms;
constexpr auto soundboardFrameDuration = 20ms;
constexpr auto speakerTimeout = 240ms;
constexpr size_t jitterFrames = 8;
constexpr size_t maxPlayingSpeakers = 64;

/// @brief Reads the clip from Media Foundation and converts it to the voice format.
std::vector<std::int16_t> readSoundboardClip(const MediaFoundation& media, std::wstring path) {
    // Media Foundation expects conventional drive-letter and UNC paths.
    if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        path.replace(0, 8, L"\\\\");
    else if (path.size() > 5 && path.compare(0, 4, L"\\\\?\\") == 0 && path[5] == L':')
        path.erase(0, 4);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    constexpr DWORD stream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    if (FAILED(media.createReader(path.c_str(), nullptr, reader.GetAddressOf())) ||
        FAILED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(reader->SetStreamSelection(stream, TRUE)) ||
        FAILED(media.createMediaType(type.GetAddressOf())) ||
        FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) ||
        FAILED(type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1)) ||
        FAILED(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, voiceSampleRate)) ||
        FAILED(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
        FAILED(type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2)) ||
        FAILED(type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, voiceSampleRate * 2)) ||
        FAILED(reader->SetCurrentMediaType(stream, nullptr, type.Get())))
        return {};

    std::vector<std::int16_t> pcm;
    constexpr std::size_t sampleLimit = voiceSampleRate * maxSoundboardSeconds;
    const auto deadline = Clock::now() + 5s;
    while (Clock::now() < deadline) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, sample.GetAddressOf())) ||
            (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)))
            return {};
        if (sample) {
            ComPtr<IMFMediaBuffer> buffer;
            BYTE* bytes = nullptr;
            DWORD length = 0;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.GetAddressOf())) ||
                FAILED(buffer->Lock(&bytes, nullptr, &length)))
                return {};
            const auto count = length / sizeof(std::int16_t);
            const bool valid = length % sizeof(std::int16_t) == 0 && count <= sampleLimit - pcm.size();
            if (valid && count) {
                const auto* data = reinterpret_cast<const std::int16_t*>(bytes);
                pcm.insert(pcm.end(), data, data + count);
            }
            buffer->Unlock();
            if (!valid)
                return {};
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            return pcm;
    }
    return {};
}

/// @brief Configures Opus in-band error correction for the estimated loss rate.
void configureVoiceLoss(OpusEncoder* encoder, int percent) {
    opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(percent > 0 ? 1 : 0));
    opus_encoder_ctl(encoder, OPUS_SET_PACKET_LOSS_PERC(percent));
}

/// @brief Applies the selected Opus bitrate, complexity, and silence options.
void configureVoiceEncoder(OpusEncoder* encoder, const AppSettings& settings) {
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(settings.voiceBitrate * 1000));
    opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(settings.voiceComplexity));
    opus_encoder_ctl(encoder, OPUS_SET_DTX(settings.voiceDtx ? 1 : 0));
    configureVoiceLoss(encoder, settings.voicePacketLoss);
}

/// @brief Checks whether the PCM frame exceeds the speaking indicator threshold.
bool hasVoiceActivity(const opus_int16* samples, int count) {
    constexpr int activityThreshold = 100;
    std::int64_t energy = 0;
    for (int i = 0; i < count; ++i)
        energy += samples[i] * samples[i];
    return count > 0 && energy >= static_cast<std::int64_t>(count) * activityThreshold * activityThreshold;
}

struct AudioDevice {
    ~AudioDevice() {
        close();
    }

    /// @brief Opens a WASAPI endpoint and falls back when direct capture is unsupported.
    bool open(EDataFlow direction, const std::string& id, bool bypassEffects = false) {
        close();
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> endpoint;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(enumerator.GetAddressOf()))))
            return false;
        const HRESULT selected =
            id.empty() ? enumerator->GetDefaultAudioEndpoint(direction, eConsole, endpoint.GetAddressOf())
                       : enumerator->GetDevice(winrt::to_hstring(id).c_str(), endpoint.GetAddressOf());
        if (FAILED(selected))
            return false;
        if (direction == eCapture && bypassEffects) {
            if (openStream(*endpoint.Get(), direction, AUDCLNT_STREAMOPTIONS_RAW)) {
                directCapture = true;
                return true;
            }
            close();
        }
        if (openStream(*endpoint.Get(), direction, AUDCLNT_STREAMOPTIONS_NONE))
            return true;
        close();
        return false;
    }

    /// @brief Initializes a capture or playback stream using the requested WASAPI mode.
    bool openStream(IMMDevice& endpoint, EDataFlow direction, AUDCLNT_STREAMOPTIONS options) {
        if (FAILED(endpoint.Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(client.GetAddressOf()))))
            return false;

        // Avoid the Communications category, which can duck other applications on both capture and playback.
        ComPtr<IAudioClient2> voiceClient;
        if (SUCCEEDED(client.As(&voiceClient))) {
            AudioClientProperties properties{};
            properties.cbSize = sizeof(properties);
            properties.eCategory = direction == eCapture ? AudioCategory_Speech : AudioCategory_Media;
            properties.Options = options;
            if (FAILED(voiceClient->SetClientProperties(&properties)) && options == AUDCLNT_STREAMOPTIONS_RAW)
                return false;
        } else if (options == AUDCLNT_STREAMOPTIONS_RAW) {
            return false;
        }

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 1;
        format.nSamplesPerSec = voiceSampleRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * sizeof(opus_int16);
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        constexpr REFERENCE_TIME bufferTime = 400000; // 40 ms in 100 ns units.
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferTime, 0, &format, nullptr)) ||
            FAILED(client->GetBufferSize(&capacity)) || capacity < voiceFrameSamples ||
            (direction == eCapture ? FAILED(client->GetService(IID_PPV_ARGS(capture.GetAddressOf())))
                                   : FAILED(client->GetService(IID_PPV_ARGS(render.GetAddressOf())))) ||
            (render && !primeOutput())) {
            return false;
        }

#ifdef __IAudioClientDuckingControl_INTERFACE_DEFINED__
        if (render) {
            ComPtr<IAudioClientDuckingControl> ducking;
            if (SUCCEEDED(client->GetService(IID_PPV_ARGS(ducking.GetAddressOf())))) {
                ducking->SetDuckingOptionsForCurrentStream(AUDIO_DUCKING_OPTIONS_DO_NOT_DUCK_OTHER_STREAMS);
            }
        }
#endif
        return SUCCEEDED(client->Start());
    }

    /// @brief Stops and releases the active WASAPI client.
    void close() {
        if (client)
            client->Stop();
        render.Reset();
        capture.Reset();
        client.Reset();
        directCapture = false;
    }

    /// @brief Primes the render buffer with silence before starting playback.
    bool primeOutput() const {
        BYTE* data = nullptr;
        return SUCCEEDED(render->GetBuffer(voiceFrameSamples, &data)) &&
               SUCCEEDED(render->ReleaseBuffer(voiceFrameSamples, AUDCLNT_BUFFERFLAGS_SILENT));
    }

    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioRenderClient> render;
    UINT32 capacity = 0;
    bool directCapture = false;
};

struct MicrophoneMonitor {
    static constexpr UINT32 maxBufferedSamples = 3 * voiceFrameSamples;
    AudioDevice output;
    std::deque<opus_int16> pending;

    void addSamples(const opus_int16* samples, UINT32 count) {
        const auto first = count - std::min(count, maxBufferedSamples);
        while (pending.size() + count - first > maxBufferedSamples)
            pending.pop_front();
        for (auto i = first; i < count; ++i) {
            pending.push_back(samples[i]);
        }
    }

    void fillOutput(opus_int16* samples, UINT32 count, int volumeDb) {
        const auto gain = amplitudeFromDb(volumeDb);
        for (UINT32 i = 0; i < count; ++i) {
            samples[i] = static_cast<opus_int16>(std::clamp(pending.front() * gain, -32768.0f, 32767.0f));
            pending.pop_front();
        }
    }

    bool play(int volumeDb) {
        UINT32 padding = 0;
        if (FAILED(output.client->GetCurrentPadding(&padding)))
            return false;
        const auto target = std::min(output.capacity, static_cast<UINT32>(voiceFrameSamples));
        if (padding >= target || pending.empty())
            return true;
        const auto count = std::min(target - padding, static_cast<UINT32>(pending.size()));
        BYTE* bytes = nullptr;
        if (FAILED(output.render->GetBuffer(count, &bytes)))
            return false;
        fillOutput(reinterpret_cast<opus_int16*>(bytes), count, volumeDb);
        return SUCCEEDED(output.render->ReleaseBuffer(count, 0));
    }
};

struct Speaker {
    explicit Speaker(bool soundboard) : soundboard(soundboard) {}

    Decoder decoder{opus_decoder_create(voiceSampleRate, 1, nullptr), opus_decoder_destroy};
    std::map<std::uint64_t, std::string> frames;
    Clock::time_point lastArrival{};
    Clock::time_point start{};
    std::uint64_t next = 0;
    std::uint64_t latest = 0;
    double jitterMs = 0;
    unsigned int missing = 0;
    bool soundboard;

    /// @brief Calculates the speaker buffer delay from recent packet timing.
    std::chrono::milliseconds playoutDelay() const {
        if (soundboard)
            return soundboardPlayoutDelay;
        return std::min(maxVoicePlayoutDelay,
                        voicePlayoutDelay + std::chrono::milliseconds(std::lround(3 * jitterMs)));
    }

    /// @brief Queues a sequenced Opus frame and updates the jitter estimate.
    void add(std::uint64_t sequence, std::string payload, Clock::time_point arrival) {
        const auto resumed = frames.empty() && arrival - lastArrival >= (soundboard ? soundboardPlayoutDelay
                                                                                    : maxVoicePlayoutDelay);
        if (next && sequence < next && !resumed)
            return;
        if (next && (resumed || sequence - next >= jitterFrames)) {
            frames.clear();
            opus_decoder_ctl(decoder.get(), OPUS_RESET_STATE);
            next = 0;
            missing = 0;
        }
        if (!soundboard && latest && sequence > latest && sequence - latest <= 5 && !resumed) {
            const auto variation =
                std::abs(std::chrono::duration<double, std::milli>(arrival - lastArrival).count() -
                         (sequence - latest) * 20.0);
            jitterMs += (std::min(variation, 80.0) - jitterMs) / 8;
        }
        if (sequence > latest) {
            latest = sequence;
            lastArrival = arrival;
        }
        if (frames.empty() && next == 0)
            start = arrival + playoutDelay();
        frames.emplace(sequence, std::move(payload));
        if (frames.size() > jitterFrames)
            frames.erase(std::prev(frames.end()));
    }

    /// @brief Decodes or conceals the next audio frame and adds it to the output mix.
    bool mix(Clock::time_point now, Mix& output, int volumeDb) {
        // A soundboard clip sends no packets between plays. Do not consume the next clip's sequence numbers.
        if (soundboard && frames.empty())
            return false;
        if (next == 0) {
            if (frames.empty() || now < start)
                return false;
            next = frames.begin()->first;
        }
        const auto frame = frames.find(next++);
        Samples pcm{};
        int decoded = 0;
        bool audibleFrame = false;
        if (frame != frames.end()) {
            const auto& payload = frame->second;
            audibleFrame = payload.size() > 2;
            decoded = opus_decode(decoder.get(), reinterpret_cast<const unsigned char*>(payload.data()),
                                  static_cast<int>(payload.size()), pcm.data(), voiceFrameSamples, 0);
            frames.erase(frame);
            missing = 0;
        } else {
            // The following packet can carry a repair for this one. Keep it queued for normal playback.
            if (const auto following = frames.find(next); following != frames.end()) {
                const auto* data = reinterpret_cast<const unsigned char*>(following->second.data());
                const auto size = static_cast<opus_int32>(following->second.size());
                if (opus_packet_has_lbrr(data, size) > 0) {
                    decoded = opus_decode(decoder.get(), data, size, pcm.data(), voiceFrameSamples, 1);
                    audibleFrame = decoded > 0;
                }
            }
            if (audibleFrame) {
                missing = 0;
            } else if (++missing <= 3) {
                decoded = opus_decode(decoder.get(), nullptr, 0, pcm.data(), voiceFrameSamples, 0);
            } else {
                next = 0;
                missing = 0;
                if (!frames.empty())
                    start = now + std::min(40ms, playoutDelay() / 2);
                opus_decoder_ctl(decoder.get(), OPUS_RESET_STATE);
            }
        }
        const auto gain = amplitudeFromDb(volumeDb);
        for (int i = 0; i < decoded; ++i)
            output[i] += static_cast<int>(pcm[i] * gain);
        return audibleFrame && hasVoiceActivity(pcm.data(), decoded);
    }
};

using SpeakerStreams = std::array<std::unordered_map<std::string, Speaker>, 2>;

/// @brief Counts capture samples recorded before the push-to-talk key was pressed.
std::size_t audioBeforePress(UINT32 count, UINT64 packetTime, UINT64 pressTime) {
    constexpr UINT64 ticksPerSecond = 10'000'000;
    if (packetTime >= pressTime)
        return 0;
    const auto ticks = pressTime - packetTime;
    if (ticks > count * ticksPerSecond / voiceSampleRate)
        return count;
    return static_cast<std::size_t>((ticks * voiceSampleRate + ticksPerSecond - 1) / ticksPerSecond);
}

constexpr int denoiseSamples = voiceSampleRate / 100;
using DenoiseFrame = std::array<float, denoiseSamples>;
using Denoiser = std::unique_ptr<DenoiseState, decltype(&rnnoise_destroy)>;

/// @brief Allocates and initializes one RNNoise state.
Denoiser makeDenoiser() {
    auto* state = static_cast<DenoiseState*>(std::malloc(rnnoise_get_size()));
    if (state)
        rnnoise_init(state);
    return {state, rnnoise_destroy};
}

struct MicrophonePeaks {
    int input = 0;
    int processed = 0;
};

struct Microphone {
    AudioDevice device;
    Samples pcm{};
    size_t filled = 0;
    Denoiser denoiser{nullptr, rnnoise_destroy};
    DenoiseFrame delayedDry{};

    /// @brief Applies microphone gain and noise reduction while measuring both levels.
    void processSamples(const AppSettings& settings, MicrophonePeaks* levels) {
        if (levels) {
            for (const int sample : pcm)
                levels->input = std::max(levels->input, std::abs(sample));
        }

        if (settings.noiseReduction == 0)
            denoiser.reset();
        else if (!denoiser) {
            // Version 0.1 lazily initializes tables shared by every microphone and test.
            static const bool initialized = [] {
                auto initial = makeDenoiser();
                if (!initial)
                    return false;
                DenoiseFrame zero{}, output{};
                rnnoise_process_frame(initial.get(), output.data(), zero.data());
                return true;
            }();
            if (initialized)
                denoiser = makeDenoiser();
            delayedDry.fill(0);
        }

        const float inputGain = amplitudeFromDb(settings.microphoneGainDb);
        const auto writeSample = [&](float value) {
            const auto sample = static_cast<opus_int16>(std::clamp(value * inputGain, -32768.0f, 32767.0f));
            if (levels)
                levels->processed = std::max(levels->processed, std::abs(static_cast<int>(sample)));
            return sample;
        };

        if (!denoiser) {
            for (auto& sample : pcm)
                sample = writeSample(sample);
            return;
        }

        const float blend = settings.noiseReduction / 100.0f;
        for (std::size_t offset = 0; offset < pcm.size(); offset += denoiseSamples) {
            DenoiseFrame dry{}, wet{};
            std::copy_n(pcm.data() + offset, dry.size(), dry.begin());
            rnnoise_process_frame(denoiser.get(), wet.data(), dry.data());
            // RNNoise emits the previous 10 ms block. Align the unfiltered signal before mixing.
            for (std::size_t i = 0; i < dry.size(); ++i) {
                pcm[offset + i] = writeSample(delayedDry[i] + blend * (wet[i] - delayedDry[i]));
            }
            delayedDry = dry;
        }
    }

    /// @brief Drains WASAPI input into complete voice frames and trims pre-press samples.
    bool read(const AppSettings& settings, bool transmit, const std::function<void(const Samples&)>& onFrame,
              UINT64 pressTime = 0, bool allowUntimed = true, MicrophonePeaks* levels = nullptr) {
        auto* capture = device.capture.Get();
        UINT32 available = 0;
        for (;;) {
            if (FAILED(capture->GetNextPacketSize(&available)))
                return false;
            if (!available)
                return true;
            BYTE* bytes = nullptr;
            UINT32 count = 0;
            DWORD flags = 0;
            UINT64 packetTime = 0;
            if (FAILED(
                    capture->GetBuffer(&bytes, &count, &flags, nullptr, pressTime ? &packetTime : nullptr)))
                return false;
            if (!count)
                return SUCCEEDED(capture->ReleaseBuffer(0));
            if (!transmit) {
                if (FAILED(capture->ReleaseBuffer(count)))
                    return false;
                continue;
            }
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
                resetInput();
            const auto* samples = reinterpret_cast<const opus_int16*>(bytes);
            const bool timed = packetTime && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
            const auto skip = timed          ? audioBeforePress(count, packetTime, pressTime)
                              : allowUntimed ? 0
                                             : count;
            for (size_t offset = skip; offset < count;) {
                const auto take = std::min<size_t>(pcm.size() - filled, count - offset);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                    std::fill_n(pcm.data() + filled, take, 0);
                else
                    std::copy_n(samples + offset, take, pcm.data() + filled);
                filled += take;
                offset += take;
                if (filled == pcm.size()) {
                    processSamples(settings, levels);
                    onFrame(pcm);
                    filled = 0;
                }
            }
            if (FAILED(capture->ReleaseBuffer(count)))
                return false;
        }
    }

    /// @brief Clears buffered microphone samples and resets suppression state.
    void resetInput() {
        filled = 0;
        if (denoiser)
            rnnoise_init(denoiser.get());
        delayedDry.fill(0);
    }

    void reset(OpusEncoder* encoder) {
        resetInput();
        if (encoder)
            opus_encoder_ctl(encoder, OPUS_RESET_STATE);
    }

    /// @brief Stops and releases the active WASAPI client.
    void close(OpusEncoder* encoder) {
        device.close();
        reset(encoder);
    }
};

struct SoundboardPlayback {
    std::vector<std::int16_t> clip;
    std::size_t renderOffset = 0;
    std::size_t sendOffset = 0;
    Clock::time_point nextSend{};
    Clock::time_point renderUntil{};

    void start(std::vector<std::int16_t> samples, Clock::time_point now) {
        clip = std::move(samples);
        renderOffset = sendOffset = 0;
        nextSend = now;
    }

    bool pendingRender() const {
        return renderOffset < clip.size();
    }

    bool pendingSend() const {
        return sendOffset < clip.size();
    }

    template <typename Sample>
    std::size_t fill(std::array<Sample, voiceFrameSamples>& frame, std::size_t offset) const {
        const auto count = std::min(frame.size(), clip.size() - offset);
        std::copy_n(clip.begin() + offset, count, frame.begin());
        return count;
    }
};

/// @brief Combines participant audio using local mute and volume preferences.
void mixOutput(opus_int16* samples, SpeakerStreams& speakers, Clock::time_point now, int volumeDb,
               ChatWindow& controls, Mix& mix) {
    for (std::size_t stream = 0; stream < speakers.size(); ++stream) {
        for (auto& [origin, speaker] : speakers[stream]) {
            const auto audio = controls.participantAudioForOrigin(origin);
            const auto gainDb = stream == 0 ? audio.volumeDb : audio.soundboardVolumeDb;
            if (speaker.mix(now, mix, audio.muted ? mutedGainDb : gainDb))
                controls.noteSpeech(origin);
        }
    }
    const auto gain = amplitudeFromDb(volumeDb);
    for (size_t i = 0; i < mix.size(); ++i)
        samples[i] = static_cast<opus_int16>(std::clamp(mix[i] * gain, -32768.0f, 32767.0f));
}

/// @brief Writes one mixed PCM frame when the output device has space.
bool writeOutput(AudioDevice& output, SpeakerStreams& speakers, Clock::time_point now, int volumeDb,
                 ChatWindow& controls, SoundboardPlayback& sound) {
    UINT32 padding = 0;
    if (FAILED(output.client->GetCurrentPadding(&padding)))
        return false;
    if (padding > voiceFrameSamples || output.capacity - padding < voiceFrameSamples)
        return true;
    BYTE* bytes = nullptr;
    if (FAILED(output.render->GetBuffer(voiceFrameSamples, &bytes)))
        return false;
    Mix mix{};
    const auto rendered = sound.fill(mix, sound.renderOffset);
    mixOutput(reinterpret_cast<opus_int16*>(bytes), speakers, now, volumeDb, controls, mix);
    if (FAILED(output.render->ReleaseBuffer(voiceFrameSamples, 0)))
        return false;
    sound.renderOffset += rendered;
    if (rendered)
        sound.renderUntil = Clock::now() + soundboardPlayoutDelay + soundboardFrameDuration;
    return true;
}

} // namespace

std::vector<std::int16_t> loadSoundboardClip(const std::wstring& path) {
    const auto* media = mediaFoundation();
    if (!media)
        return {};
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || !size || size > maxSoundboardFileBytes || !soundboardFileName(winrt::to_string(path)))
        return {};
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE)
        return {};
    std::vector<std::int16_t> pcm;
    if (SUCCEEDED(media->startup(MF_VERSION, MFSTARTUP_LITE))) {
        pcm = readSoundboardClip(*media, path);
        media->shutdown();
    }
    if (SUCCEEDED(apartment))
        CoUninitialize();
    return pcm;
}

MicrophoneTest::~MicrophoneTest() {
    {
        const std::lock_guard lock(mutex);
        closing = true;
    }
    wake.notify_one();
    if (worker.joinable())
        worker.join();
}

void MicrophoneTest::start(const AppSettings& settings) {
    const std::lock_guard lock(mutex);
    request = std::make_shared<const AppSettings>(settings);
    current = {State::Starting};
    ++revision;
    if (!worker.joinable())
        worker = std::thread([this] { run(); });
    wake.notify_one();
}

void MicrophoneTest::update(const AppSettings& settings) {
    const std::lock_guard lock(mutex);
    if (!request)
        return;
    const auto& old = *request;
    if (std::tie(old.microphone, old.speakers, old.bypassMicrophoneEffects, old.microphoneGainDb,
                 old.playbackGainDb, old.noiseReduction, old.voiceBitrate, old.voiceComplexity,
                 old.voicePacketLoss, old.voiceDtx) ==
        std::tie(settings.microphone, settings.speakers, settings.bypassMicrophoneEffects,
                 settings.microphoneGainDb, settings.playbackGainDb, settings.noiseReduction,
                 settings.voiceBitrate, settings.voiceComplexity, settings.voicePacketLoss,
                 settings.voiceDtx))
        return;
    if (old.microphone != settings.microphone || old.speakers != settings.speakers ||
        old.bypassMicrophoneEffects != settings.bypassMicrophoneEffects) {
        current = {State::Starting};
        ++revision;
    }
    request = std::make_shared<const AppSettings>(settings);
    wake.notify_one();
}

void MicrophoneTest::stop() {
    const std::lock_guard lock(mutex);
    if (current.state == State::Idle)
        return;
    request.reset();
    current = {};
    ++revision;
    wake.notify_one();
}

MicrophoneTest::Reading MicrophoneTest::reading() const {
    const std::lock_guard lock(mutex);
    return current;
}

void MicrophoneTest::run() {
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::unique_lock lock(mutex);
    while (!closing) {
        wake.wait(lock, [&] { return closing || request; });
        if (closing)
            break;
        auto test = request;
        const auto started = revision;
        const auto ended = [&] { return closing || revision != started; };
        lock.unlock();
        {
            MicrophoneMonitor monitor;
            Microphone mic;
            Encoder encoder(opus_encoder_create(voiceSampleRate, 1, OPUS_APPLICATION_VOIP, nullptr),
                            opus_encoder_destroy);
            Decoder decoder(opus_decoder_create(voiceSampleRate, 1, nullptr), opus_decoder_destroy);
            if (encoder)
                configureVoiceEncoder(encoder.get(), *test);
            bool inputReady = encoder && decoder && SUCCEEDED(apartment) &&
                              mic.device.open(eCapture, test->microphone, test->bypassMicrophoneEffects);
            const auto inputMode = mic.device.directCapture        ? InputMode::Direct
                                   : test->bypassMicrophoneEffects ? InputMode::Fallback
                                                                   : InputMode::Standard;
            bool outputReady = inputReady && monitor.output.open(eRender, test->speakers);
            lock.lock();
            Clock::time_point clipUntil{};
            while (!ended()) {
                MicrophonePeaks peaks;
                if (inputReady && outputReady) {
                    const bool changed = test != request;
                    test = request;
                    lock.unlock();
                    if (changed)
                        configureVoiceEncoder(encoder.get(), *test);
                    inputReady = mic.read(
                        *test, true,
                        [&](const Samples& samples) {
                            std::array<unsigned char, maxVoicePayload> buffer{};
                            const int size =
                                opus_encode(encoder.get(), samples.data(), voiceFrameSamples, buffer.data(),
                                            static_cast<opus_int32>(buffer.size()));
                            if (size <= 0)
                                return;
                            Samples decoded{};
                            const auto count = opus_decode(decoder.get(), buffer.data(), size, decoded.data(),
                                                           voiceFrameSamples, 0);
                            if (count > 0)
                                monitor.addSamples(decoded.data(), count);
                        },
                        0, true, &peaks);
                    if (inputReady)
                        outputReady = monitor.play(test->playbackGainDb);
                    lock.lock();
                    if (ended())
                        break;
                }
                if (!inputReady || !outputReady) {
                    current = {inputReady ? State::OutputUnavailable : State::Unavailable};
                    request.reset();
                    break;
                }
                const auto db = [](int peak) {
                    return 20.0f * std::log10(std::max(peak / 32768.0f, 0.001f));
                };
                const auto now = Clock::now();
                if (std::max(peaks.input, peaks.processed) >= 32767)
                    clipUntil = now + 1s;
                current = {State::Listening, std::max(db(peaks.input), current.inputDb - 0.6f),
                           std::max(db(peaks.processed), current.processedDb - 0.6f), now < clipUntil,
                           inputMode};
                wake.wait_for(lock, 5ms, ended);
            }
            lock.unlock();
        }
        lock.lock();
    }
    lock.unlock();
    if (SUCCEEDED(apartment))
        CoUninitialize();
}

bool VoiceChat::canTransmit(bool soundboard) const {
    return soundboard ? connected && !muted && !controls.isMicrophoneTesting()
                      : canTransmit(*controls.settings());
}

bool VoiceChat::canTransmit(const AppSettings& settings) const {
    return connected && !muted && !controls.isMicrophoneTesting() &&
           (!settings.pushToTalk || controls.isPushToTalkPressed());
}

bool VoiceChat::playSound(const std::wstring& path, int gainDb) {
    if (muted || controls.isMicrophoneTesting())
        return false;
    auto clip = loadSoundboardClip(path);
    if (clip.empty() || muted || controls.isMicrophoneTesting())
        return false;
    const float gain = (2.0f / 3.0f) * amplitudeFromDb(std::clamp(gainDb, mutedGainDb, maxGainDb));
    for (auto& sample : clip)
        sample = static_cast<std::int16_t>(std::clamp(sample * gain, -32768.0f, 32767.0f));
    const std::lock_guard lock(mutex);
    pendingSound = std::move(clip);
    return true;
}

void VoiceChat::setConnected(bool enabled) {
    if (connected.exchange(enabled) && !enabled) {
        packetLossEstimate = -1;
        const std::lock_guard lock(mutex);
        received.clear();
        ++transportRevision;
    }
}

void VoiceChat::receive(const VoiceFrame& frame) {
    const std::lock_guard lock(mutex);
    if (!connected)
        return;
    if (received.size() >= 256)
        received.pop_front();
    received.push_back({std::string(frame.origin), frame.sequence, std::string(frame.payload), Clock::now(),
                        frame.soundboard});
}

std::deque<VoiceChat::ReceivedFrame> VoiceChat::takeReceived() {
    std::deque<ReceivedFrame> batch;
    const std::lock_guard lock(mutex);
    batch.swap(received);
    return batch;
}

void VoiceChat::run(HANDLE stop, const SendAudio& send, const std::function<void(std::string_view)>& status,
                    const SendTalkState& sendTalkState) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        status("Could not initialize Windows audio.");
        return;
    }
    DWORD taskIndex = 0;
    const auto audioTask = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
    runAudio(stop, send, status, sendTalkState);
    if (audioTask)
        AvRevertMmThreadCharacteristics(audioTask);
    CoUninitialize();
}

void VoiceChat::runAudio(HANDLE stop, const SendAudio& send,
                         const std::function<void(std::string_view)>& status,
                         const SendTalkState& sendTalkState) {
    Encoder encoder(opus_encoder_create(voiceSampleRate, 1, OPUS_APPLICATION_VOIP, nullptr),
                    opus_encoder_destroy);
    Encoder soundEncoder(opus_encoder_create(voiceSampleRate, 1, OPUS_APPLICATION_AUDIO, nullptr),
                         opus_encoder_destroy);
    if (!encoder)
        status("Could not start the voice encoder.");
    Microphone mic;
    AudioDevice output;
    SpeakerStreams speakers;
    Clock::time_point retryMic{}, retryOutput{};
    bool micFailed = false;
    bool outputFailed = false;
    bool transmitting = false;
    UINT64 lastPress = 0;
    std::uint64_t audioRevision = 0;
    bool talkHeld = false;
    SoundboardPlayback sound;
    const auto encode = [&](const Samples& samples, bool soundboard) {
        std::array<unsigned char, maxVoicePayload> opus{};
        auto* activeEncoder = soundboard ? soundEncoder.get() : encoder.get();
        const auto size = opus_encode(activeEncoder, samples.data(), voiceFrameSamples, opus.data(),
                                      static_cast<opus_int32>(opus.size()));
        if (size <= 0)
            return;
        send(std::string_view(reinterpret_cast<const char*>(opus.data()), size), soundboard);
        if (size > 2 && hasVoiceActivity(samples.data(), voiceFrameSamples))
            controls.noteSpeech(localOrigin);
    };
    const std::function<void(const Samples&)> onMicFrame = [&](const Samples& samples) {
        encode(samples, false);
    };
    std::shared_ptr<const AppSettings> applied;
    int appliedLoss = -1;
    const auto report = [&](bool& reported, Clock::time_point& retry, const char* message) {
        if (!reported)
            status(message);
        reported = true;
        retry = Clock::now() + 3s;
    };

    while (WaitForSingleObject(stop, connected || sound.pendingSend() || output.client ? 4 : 50) ==
           WAIT_TIMEOUT) {
        const auto now = Clock::now();
        const auto revision = transportRevision.load();
        if (audioRevision != revision) {
            audioRevision = revision;
            mic.close(encoder.get());
            output.close();
            for (auto& stream : speakers)
                stream.clear();
            retryMic = retryOutput = now;
            micFailed = outputFailed = false;
            transmitting = false;
            sound.sendOffset = sound.clip.size();
        }
        {
            const std::lock_guard lock(mutex);
            if (!pendingSound.empty()) {
                sound.start(std::move(pendingSound), now);
                pendingSound.clear();
                if (soundEncoder)
                    opus_encoder_ctl(soundEncoder.get(), OPUS_RESET_STATE);
            }
        }
        if (muted || controls.isMicrophoneTesting()) {
            sound.start({}, now);
        }
        if (!connected)
            for (auto& stream : speakers)
                stream.clear();
        const auto settings = controls.settings();
        const bool held = settings->pushToTalk && controls.isPushToTalkPressed() && canTransmit(*settings);
        if (talkHeld != held) {
            talkHeld = held;
            sendTalkState(held);
        }
        if (!connected && !sound.pendingRender() && !sound.pendingSend() && now >= sound.renderUntil) {
            if (mic.device.client)
                mic.close(encoder.get());
            if (output.client)
                output.close();
            transmitting = false;
            takeReceived();
            continue;
        }
        if (settings != applied) {
            if (!applied || settings->microphone != applied->microphone ||
                settings->bypassMicrophoneEffects != applied->bypassMicrophoneEffects) {
                mic.close(encoder.get());
                micFailed = false;
                retryMic = now;
            }
            if (!applied || settings->speakers != applied->speakers) {
                output.close();
                for (auto& stream : speakers)
                    stream.clear();
                outputFailed = false;
                retryOutput = now;
            }
            if (encoder)
                configureVoiceEncoder(encoder.get(), *settings);
            appliedLoss = settings->voicePacketLoss;
            if (soundEncoder) {
                configureVoiceEncoder(soundEncoder.get(), *settings);
                opus_encoder_ctl(soundEncoder.get(), OPUS_SET_DTX(0));
            }
            applied = settings;
        }
        const auto estimate = packetLossEstimate.load();
        const int loss =
            settings->automaticVoicePacketLoss && estimate >= 0 ? estimate : settings->voicePacketLoss;
        if (encoder && appliedLoss != loss) {
            configureVoiceLoss(encoder.get(), loss);
            appliedLoss = loss;
        }
        if (!connected || muted || !encoder || controls.isMicrophoneTesting()) {
            if (mic.device.client)
                mic.close(encoder.get());
            transmitting = false;
        } else {
            if (!mic.device.client && now >= retryMic) {
                if (mic.device.open(eCapture, settings->microphone, settings->bypassMicrophoneEffects))
                    micFailed = false;
                else
                    report(micFailed, retryMic, "The selected microphone is unavailable. Retrying.");
            }
            const bool transmit = canTransmit(*settings);
            const auto press = settings->pushToTalk ? controls.pushToTalkPressTime() : 0;
            if ((!transmit && transmitting) || (press && press != lastPress))
                mic.reset(encoder.get());
            const bool allowUntimed = !press || (transmitting && press == lastPress);
            if (mic.device.client && !mic.read(*settings, transmit, onMicFrame, press, allowUntimed)) {
                mic.close(encoder.get());
                report(micFailed, retryMic, "The microphone disconnected. Retrying.");
            }
            transmitting = transmit;
            lastPress = press;
        }

        const auto sendTime = Clock::now();
        if (sound.pendingSend() && sendTime >= sound.nextSend) {
            Samples frame{};
            sound.sendOffset += sound.fill(frame, sound.sendOffset);
            if (soundEncoder && canTransmit(true))
                encode(frame, true);
            sound.nextSend =
                std::max(sound.nextSend + soundboardFrameDuration, sendTime + soundboardFrameDuration / 2);
        }

        if (!output.client && now >= retryOutput) {
            if (output.open(eRender, settings->speakers))
                outputFailed = false;
            else
                report(outputFailed, retryOutput, "The selected audio output is unavailable. Retrying.");
        }
        for (auto& stream : speakers) {
            for (auto it = stream.begin(); it != stream.end();) {
                if (now - it->second.lastArrival >= speakerTimeout)
                    it = stream.erase(it);
                else
                    ++it;
            }
        }
        for (auto& frame : takeReceived()) {
            const auto maxAge = (frame.soundboard ? soundboardPlayoutDelay : maxVoicePlayoutDelay) * 2;
            if (!connected || !output.client || now - frame.arrival >= maxAge)
                continue;
            auto& stream = speakers[frame.soundboard ? 1 : 0];
            auto speaker = stream.find(frame.origin);
            if (speaker == stream.end()) {
                if (stream.size() >= maxPlayingSpeakers)
                    continue;
                speaker = stream.try_emplace(std::move(frame.origin), frame.soundboard).first;
                if (!speaker->second.decoder) {
                    stream.erase(speaker);
                    continue;
                }
            }
            speaker->second.add(frame.sequence, std::move(frame.payload), frame.arrival);
        }
        if (output.client && !writeOutput(output, speakers, now, settings->playbackGainDb, controls, sound)) {
            output.close();
            for (auto& stream : speakers)
                stream.clear();
            report(outputFailed, retryOutput, "The audio output disconnected. Retrying.");
        }
        if (!sound.pendingRender() && !sound.pendingSend() && !sound.clip.empty())
            sound.start({}, now);
    }
}

} // namespace pearsonal::quic
