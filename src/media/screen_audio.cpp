#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "media/screen_audio.hpp"
#include "voice/audio_gain.hpp"
#include "chat/file_store.hpp"

#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <opus.h>
#include <winrt/base.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>

namespace pearsonal::quic {
namespace {

using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;
constexpr int sampleRate = 48000;
constexpr int frames = 960;
constexpr int channels = 2;
using Samples = std::array<opus_int16, frames * channels>;

WAVEFORMATEX audioFormat() {
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = channels;
    format.nSamplesPerSec = sampleRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = channels * sizeof(opus_int16);
    format.nAvgBytesPerSec = sampleRate * format.nBlockAlign;
    return format;
}

class LoopbackActivation final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IActivateAudioInterfaceCompletionHandler, Microsoft::WRL::FtmBase> {
public:
    winrt::handle completed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ComPtr<IAudioClient> client;

    /// @brief Receives the asynchronous result of WASAPI process-loopback activation.
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT result = E_FAIL;
        ComPtr<IUnknown> instance;
        if (SUCCEEDED(operation->GetActivateResult(&result, instance.GetAddressOf())) && SUCCEEDED(result)) {
            instance.As(&client);
        }
        SetEvent(completed.get());
        return S_OK;
    }
};

struct Capture {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> input;
    Samples samples{};
    size_t filled = 0;

    ~Capture() {
        close();
    }

    void close() {
        if (client)
            client->Stop();
        input.Reset();
        client.Reset();
        filled = 0;
    }

    /// @brief Opens the selected process or system audio capture stream.
    bool open(DWORD process, bool include) {
        auto handler = Microsoft::WRL::Make<LoopbackActivation>();
        if (!handler || !handler->completed)
            return false;
        AUDIOCLIENT_ACTIVATION_PARAMS request{};
        request.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        request.ProcessLoopbackParams.TargetProcessId = process;
        request.ProcessLoopbackParams.ProcessLoopbackMode =
            include ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
                    : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT activation{};
        activation.vt = VT_BLOB;
        activation.blob = {sizeof(request), reinterpret_cast<BYTE*>(&request)};
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        if (FAILED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                               &activation, handler.Get(), operation.GetAddressOf())) ||
            WaitForSingleObject(handler->completed.get(), 1500) != WAIT_OBJECT_0 || !handler->client)
            return false;
        const auto format = audioFormat();
        client = handler->client;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 0, 0, &format,
                                      nullptr)) ||
            FAILED(client->GetService(IID_PPV_ARGS(input.GetAddressOf()))) || FAILED(client->Start())) {
            close();
            return false;
        }
        return true;
    }

    /// @brief Reads available captured samples from the WASAPI buffer.
    bool read(const std::function<void(const Samples&)>& sendFrame) {
        UINT32 available = 0;
        while (SUCCEEDED(input->GetNextPacketSize(&available))) {
            if (!available)
                return true;
            BYTE* bytes = nullptr;
            UINT32 count = 0;
            DWORD flags = 0;
            if (FAILED(input->GetBuffer(&bytes, &count, &flags, nullptr, nullptr)))
                return false;
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
                filled = 0;
            const auto* source = reinterpret_cast<const opus_int16*>(bytes);
            for (size_t offset = 0; offset < count * channels;) {
                const auto take = std::min(samples.size() - filled, count * channels - offset);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                    std::fill_n(samples.data() + filled, take, 0);
                else
                    std::copy_n(source + offset, take, samples.data() + filled);
                filled += take;
                offset += take;
                if (filled == samples.size()) {
                    sendFrame(samples);
                    filled = 0;
                }
            }
            if (FAILED(input->ReleaseBuffer(count)))
                return false;
        }
        return false;
    }
};

struct Playback {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> output;
    UINT32 capacity = 0;

    ~Playback() {
        close();
    }

    void close() {
        if (client)
            client->Stop();
        output.Reset();
        client.Reset();
    }

    bool open(const std::string& id) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> endpoint;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(enumerator.GetAddressOf()))))
            return false;
        const auto selected =
            id.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, endpoint.GetAddressOf())
                       : enumerator->GetDevice(winrt::to_hstring(id).c_str(), endpoint.GetAddressOf());
        const auto format = audioFormat();
        if (FAILED(selected) || FAILED(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                          reinterpret_cast<void**>(client.GetAddressOf())))) {
            close();
            return false;
        }
        ComPtr<IAudioClient2> mediaClient;
        if (SUCCEEDED(client.As(&mediaClient))) {
            AudioClientProperties properties{};
            properties.cbSize = sizeof(properties);
            properties.eCategory = AudioCategory_Media;
            mediaClient->SetClientProperties(&properties);
        }
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                          AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      800000, 0, &format, nullptr)) ||
            FAILED(client->GetBufferSize(&capacity)) ||
            FAILED(client->GetService(IID_PPV_ARGS(output.GetAddressOf())))) {
            close();
            return false;
        }
#ifdef __IAudioClientDuckingControl_INTERFACE_DEFINED__
        ComPtr<IAudioClientDuckingControl> ducking;
        if (SUCCEEDED(client->GetService(IID_PPV_ARGS(ducking.GetAddressOf())))) {
            ducking->SetDuckingOptionsForCurrentStream(AUDIO_DUCKING_OPTIONS_DO_NOT_DUCK_OTHER_STREAMS);
        }
#endif
        if (FAILED(client->Start())) {
            close();
            return false;
        }
        return true;
    }

    /// @brief Writes a PCM block when the render buffer has space.
    bool write(const Samples& samples, int volumeDb) {
        BYTE* data = nullptr;
        if (FAILED(output->GetBuffer(frames, &data)))
            return false;
        auto* pcm = reinterpret_cast<opus_int16*>(data);
        const auto gain = amplitudeFromDb(volumeDb);
        for (size_t i = 0; i < samples.size(); ++i)
            pcm[i] = static_cast<opus_int16>(std::clamp(samples[i] * gain, -32768.0f, 32767.0f));
        return SUCCEEDED(output->ReleaseBuffer(frames, 0));
    }
};

} // namespace

ScreenAudio::ScreenAudio(Send send) : send(std::move(send)) {}

ScreenAudio::~ScreenAudio() {
    stop();
}

void ScreenAudio::start() {
    const std::lock_guard lock(mutex);
    if (!stopped)
        return;
    stopped = false;
    worker = std::thread([this] { run(); });
}

void ScreenAudio::stop() {
    {
        const std::lock_guard lock(mutex);
        stopped = true;
        pending.clear();
    }
    wake.notify_one();
    if (worker.joinable())
        worker.join();
}

void ScreenAudio::update(std::uint32_t process, bool include, std::vector<std::pair<int, std::string>> routes,
                         std::string viewerSession, std::string output, int volumeDb) {
    const std::lock_guard lock(mutex);
    if (config.viewerSession != viewerSession)
        pending.clear();
    const bool starting = (config.routes.empty() && config.viewerSession.empty()) &&
                          (!routes.empty() || !viewerSession.empty());
    config = {process, include, std::move(routes), std::move(viewerSession), std::move(output), volumeDb};
    if (starting)
        wake.notify_one();
}

void ScreenAudio::receive(std::string session, std::uint64_t sequence, std::string opus) {
    const std::lock_guard lock(mutex);
    if (stopped || config.viewerSession != session)
        return;
    if (pending.size() >= 10)
        pending.pop_front();
    pending.push_back({sequence, std::move(opus)});
}

void ScreenAudio::run() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return;
    {
        Capture capture;
        Playback playback;
        std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)> encoder(
            opus_encoder_create(sampleRate, channels, OPUS_APPLICATION_AUDIO, nullptr), opus_encoder_destroy);
        std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> decoder(
            opus_decoder_create(sampleRate, channels, nullptr), opus_decoder_destroy);
        if (encoder)
            opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(80000));
        std::uint64_t sent = 0, received = 0;
        std::uint32_t captureProcess = 0;
        bool captureInclude = false, buffering = true;
        std::string session, output;
        auto retryCapture = std::chrono::steady_clock::time_point{};
        auto retryOutput = retryCapture;
        while (encoder && decoder) {
            std::unique_lock lock(mutex);
            if (!capture.client && !playback.client && config.routes.empty() &&
                config.viewerSession.empty()) {
                wake.wait(lock,
                          [&] { return stopped || !config.routes.empty() || !config.viewerSession.empty(); });
            } else {
                wake.wait_for(lock, 5ms, [&] { return stopped; });
            }
            if (stopped)
                break;
            const auto current = config;
            lock.unlock();
            const auto now = std::chrono::steady_clock::now();
            const auto process = current.routes.empty() ? 0 : current.process;
            if (process != captureProcess || current.include != captureInclude) {
                capture.close();
                captureProcess = process;
                captureInclude = current.include;
                retryCapture = now;
                failed = false;
                opus_encoder_ctl(encoder.get(), OPUS_RESET_STATE);
            }
            if (process && !capture.client && now >= retryCapture) {
                failed = !capture.open(process, current.include);
                retryCapture = now + 3s;
            }
            if (capture.client && !capture.read([&](const Samples& samples) {
                    std::array<unsigned char, 512> bytes{};
                    const int size =
                        opus_encode(encoder.get(), samples.data(), frames, bytes.data(), bytes.size());
                    if (size <= 0)
                        return;
                    const auto tail =
                        std::to_string(++sent) + ' ' +
                        encodeFileBytes(std::string_view(reinterpret_cast<const char*>(bytes.data()), size));
                    for (const auto& route : current.routes)
                        send(route.first, route.second + tail);
                })) {
                capture.close();
                failed = true;
                retryCapture = now + 1s;
            }
            if (session != current.viewerSession || output != current.output) {
                playback.close();
                session = current.viewerSession;
                output = current.output;
                received = 0;
                buffering = true;
                retryOutput = now;
                opus_decoder_ctl(decoder.get(), OPUS_RESET_STATE);
            }
            if (session.empty())
                continue;
            if (!playback.client && now >= retryOutput) {
                {
                    const std::lock_guard pendingLock(mutex);
                    if (config.viewerSession != session || pending.empty())
                        continue;
                }
                playback.open(output);
                retryOutput = now + 2s;
            }
            UINT32 padding = 0;
            if (!playback.client || FAILED(playback.client->GetCurrentPadding(&padding)) ||
                padding > frames || padding + frames > playback.capacity)
                continue;
            lock.lock();
            while (!pending.empty() && pending.front().sequence <= received)
                pending.pop_front();
            if (pending.empty())
                buffering = padding == 0;
            if (config.viewerSession != session || pending.empty() || (buffering && pending.size() < 3))
                continue;
            auto packet = std::move(pending.front());
            pending.pop_front();
            lock.unlock();
            buffering = false;
            received = packet.sequence;
            Samples samples{};
            const auto size =
                opus_decode(decoder.get(), reinterpret_cast<const unsigned char*>(packet.opus.data()),
                            static_cast<int>(packet.opus.size()), samples.data(), frames, 0);
            if (size == frames && !playback.write(samples, current.volumeDb))
                playback.close();
        }
    }
    CoUninitialize();
}

} // namespace pearsonal::quic
