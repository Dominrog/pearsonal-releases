#define NOMINMAX
#include <windows.h>

#include "media/screen_h264.hpp"
#include "media/media_foundation.hpp"

#include <codecapi.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <winrt/base.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pearsonal::quic {
namespace {

using winrt::com_ptr;

com_ptr<IMFMediaType> videoType(const GUID& format, int width, int height, int fps) {
    com_ptr<IMFMediaType> type;
    const auto* media = mediaFoundation();
    if (!media || FAILED(media->createMediaType(type.put())) ||
        FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(type->SetGUID(MF_MT_SUBTYPE, format)) ||
        FAILED(MFSetAttributeSize(type.get(), MF_MT_FRAME_SIZE, width, height)) ||
        FAILED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) ||
        (fps && FAILED(MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, fps, 1))))
        return {};
    return type;
}

com_ptr<IMFSample> makeSample(DWORD capacity) {
    const auto* media = mediaFoundation();
    com_ptr<IMFSample> sample;
    com_ptr<IMFMediaBuffer> buffer;
    if (!media || FAILED(media->createSample(sample.put())) ||
        FAILED(media->createBuffer(capacity, buffer.put())) || FAILED(sample->AddBuffer(buffer.get())))
        return {};
    return sample;
}

/// @brief Reads a completed encoded or decoded sample from the transform.
HRESULT transformOutput(IMFTransform& transform, com_ptr<IMFSample>& sample, DWORD streamId = 0) {
    MFT_OUTPUT_STREAM_INFO info{};
    const auto status = transform.GetOutputStreamInfo(streamId, &info);
    if (FAILED(status))
        return status;
    if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
        sample = makeSample(info.cbSize);
        if (!sample)
            return E_OUTOFMEMORY;
    }
    MFT_OUTPUT_DATA_BUFFER output{};
    output.dwStreamID = streamId;
    output.pSample = sample.get();
    DWORD flags = 0;
    const auto result = transform.ProcessOutput(0, 1, &output, &flags);
    if (output.pEvents)
        output.pEvents->Release();
    if (output.pSample != sample.get())
        sample.attach(output.pSample);
    return result;
}

void startTransform(IMFTransform& transform) {
    transform.ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    transform.ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
}

/// @brief Selects the decoder's NV12 output format for the requested frame size.
bool selectNv12(IMFTransform& transform) {
    for (DWORD index = 0;; ++index) {
        com_ptr<IMFMediaType> type;
        if (FAILED(transform.GetOutputAvailableType(0, index, type.put())))
            return false;
        GUID format{};
        if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &format)) && format == MFVideoFormat_NV12) {
            return SUCCEEDED(transform.SetOutputType(0, type.get(), 0));
        }
    }
}

void setEncoderOption(ICodecAPI& codec, const GUID& option, ULONG number) {
    VARIANT value{};
    value.vt = VT_UI4;
    value.ulVal = number;
    codec.SetValue(&option, &value);
}

std::uint8_t channel(int value) {
    return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
}

/// @brief Converts NV12 to RGBA using the same limited-range matrix on both paths.
void nv12ToRgba(const BYTE* luma, const BYTE* chroma, UINT32 stride, UINT32 width, UINT32 height,
                BYTE* rgba) {
    for (UINT32 y = 0; y < height; ++y) {
        const auto* row = luma + y * stride;
        const auto* uv = chroma + y / 2 * stride;
        UINT32 x = 0;
#if defined(_M_X64) || defined(__x86_64__)
        const auto zero = _mm_setzero_si128();
        const auto alpha = _mm_set1_epi8(-1);
        const auto bias = _mm_set1_epi32(128);
        const auto red = _mm_setr_epi16(0, 409, 0, 409, 0, 409, 0, 409);
        const auto green = _mm_setr_epi16(-100, -208, -100, -208, -100, -208, -100, -208);
        const auto blue = _mm_setr_epi16(516, 0, 516, 0, 516, 0, 516, 0);
        for (; x + 4 <= width; x += 4) {
            std::int32_t packedY, packedUv;
            std::memcpy(&packedY, row + x, sizeof(packedY));
            std::memcpy(&packedUv, uv + x, sizeof(packedUv));
            const auto y16 = _mm_subs_epu16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(packedY), zero),
                                           _mm_set1_epi16(16));
            const auto scaled = _mm_add_epi32(
                _mm_madd_epi16(_mm_unpacklo_epi16(y16, zero), _mm_set1_epi16(298)), bias);
            const auto uv16 = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(packedUv), zero),
                                           _mm_set1_epi16(128));
            const auto pairs = _mm_unpacklo_epi32(uv16, uv16);
            const auto convert = [&](const __m128i coefficients) {
                const auto color = _mm_srai_epi32(_mm_add_epi32(scaled, _mm_madd_epi16(pairs, coefficients)), 8);
                return _mm_packus_epi16(_mm_packs_epi32(color, zero), zero);
            };
            const auto rg = _mm_unpacklo_epi8(convert(red), convert(green));
            const auto ba = _mm_unpacklo_epi8(convert(blue), alpha);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(rgba), _mm_unpacklo_epi16(rg, ba));
            rgba += 16;
        }
#endif
        for (; x < width; ++x) {
            const int yValue = std::max(0, row[x] - 16) * 298;
            const auto offset = x & ~1u;
            const int u = uv[offset] - 128, v = uv[offset + 1] - 128;
            *rgba++ = channel((yValue + 409 * v + 128) >> 8);
            *rgba++ = channel((yValue - 100 * u - 208 * v + 128) >> 8);
            *rgba++ = channel((yValue + 516 * u + 128) >> 8);
            *rgba++ = 255;
        }
    }
}

/// @brief Converts captured pixels to the encoder's NV12 input layout.
void toNv12(const ScreenFrame& source, int width, int height, BYTE* bytes) {
    auto* uv = bytes + static_cast<std::size_t>(width) * height;
    std::vector<int> columns(width);
    for (int x = 0; x < width; ++x)
        columns[x] = x * source.width / width * 4;
    const auto rowAt = [&](int y) {
        return source.pixels.data() + static_cast<std::size_t>(y * source.height / height) * source.width * 4;
    };
    for (int y = 0; y < height; ++y) {
        const auto* row = rowAt(y);
        int x = 0;
#if defined(_M_X64) || defined(__x86_64__)
        const auto zero = _mm_setzero_si128();
        const auto weights = _mm_setr_epi16(25, 129, 66, 0, 25, 129, 66, 0);
        const auto bias = _mm_set1_epi32(128 + 16 * 256);
        for (; x + 4 <= width; x += 4) {
            std::int32_t pixels[4];
            for (int sample = 0; sample < 4; ++sample)
                std::memcpy(&pixels[sample], row + columns[x + sample], sizeof(pixels[sample]));
            const auto bgra = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels));
            const auto low = _mm_madd_epi16(_mm_unpacklo_epi8(bgra, zero), weights);
            const auto high = _mm_madd_epi16(_mm_unpackhi_epi8(bgra, zero), weights);
            const auto bg = _mm_castps_si128(
                _mm_shuffle_ps(_mm_castsi128_ps(low), _mm_castsi128_ps(high), _MM_SHUFFLE(2, 0, 2, 0)));
            const auto r = _mm_castps_si128(
                _mm_shuffle_ps(_mm_castsi128_ps(low), _mm_castsi128_ps(high), _MM_SHUFFLE(3, 1, 3, 1)));
            const auto y32 = _mm_srli_epi32(_mm_add_epi32(_mm_add_epi32(bg, r), bias), 8);
            const auto packed = _mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(y32, zero), zero));
            std::memcpy(bytes, &packed, sizeof(packed));
            bytes += sizeof(packed);
        }
#endif
        for (; x < width; ++x) {
            const auto* pixel = row + columns[x];
            const int b = pixel[0], g = pixel[1], r = pixel[2];
            *bytes++ = channel(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
        if (y % 2)
            continue;
        const auto* next = rowAt(y + 1);
        for (int x = 0; x < width; x += 2) {
            const int a = columns[x], b = columns[x + 1];
            const int blue = row[a] + row[b] + next[a] + next[b];
            const int green = row[a + 1] + row[b + 1] + next[a + 1] + next[b + 1];
            const int red = row[a + 2] + row[b + 2] + next[a + 2] + next[b + 2];
            *uv++ = channel(((-38 * red - 74 * green + 112 * blue + 512) >> 10) + 128);
            *uv++ = channel(((112 * red - 94 * green - 18 * blue + 512) >> 10) + 128);
        }
    }
}

/// @brief Checks dimensions against the supported H.264 image bounds.
bool validVideoSize(int width, int height) {
    return width >= 2 && width <= maxH264Width && height >= 2 && height <= maxH264Height && !(width % 2) &&
           !(height % 2);
}

/// @brief Looks for a NAL unit type in an Annex B bitstream.
bool hasNal(std::string_view bytes, unsigned int nal) {
    for (std::size_t i = 0; i + 3 < bytes.size(); ++i) {
        if (!bytes[i] && !bytes[i + 1] && bytes[i + 2] == 1 &&
            (static_cast<unsigned char>(bytes[i + 3]) & 31) == nal)
            return true;
    }
    return false;
}

} // namespace

struct EncoderEventCallback : winrt::implements<EncoderEventCallback, IMFAsyncCallback> {
    explicit EncoderEventCallback(std::function<void()> notify) : notify(std::move(notify)) {}

    HRESULT __stdcall GetParameters(DWORD*, DWORD*) noexcept override { return E_NOTIMPL; }

    HRESULT __stdcall Invoke(IMFAsyncResult* event) noexcept override {
        {
            std::lock_guard lock(mutex);
            if (closed)
                return S_OK;
            pending.copy_from(event);
        }
        notify();
        return S_OK;
    }

    com_ptr<IMFAsyncResult> take() {
        std::lock_guard lock(mutex);
        return std::move(pending);
    }

    void close() {
        std::lock_guard lock(mutex);
        closed = true;
        pending = nullptr;
    }

    const std::function<void()> notify;
    std::mutex mutex;
    com_ptr<IMFAsyncResult> pending;
    bool closed = false;
};

struct H264Encoder::State {
    com_ptr<IMFDXGIDeviceManager> deviceManager;
    com_ptr<IMFTransform> transform;
    com_ptr<IMFMediaEventGenerator> events;
    com_ptr<EncoderEventCallback> callback;
    DWORD inputStream = 0, outputStream = 0;
    bool hardware = false;
    unsigned int inputRequests = 0;
    unsigned int outputRequests = 0;
    int width = 0, height = 0;
    LONGLONG time = 0, duration = 0;

    ~State() {
        if (callback)
            callback->close();
    }
};

H264Encoder::H264Encoder() = default;
H264Encoder::~H264Encoder() = default;

bool H264Encoder::hardware() const {
    return state && state->hardware;
}

bool H264Encoder::open(int width, int height, int fps, int bitrate, bool preferHardware,
                       ID3D11Device* inputDevice, std::function<void()> outputReady) {
    state.reset();
    if (!validVideoSize(width, height) || fps < 1 || fps > 60)
        return false;
    auto video = std::make_unique<State>();
    const auto* media = mediaFoundation();
    if (inputDevice) {
        UINT token = 0;
        if (!preferHardware || !media || !media->createDeviceManager || !media->createSurfaceBuffer ||
            FAILED(media->createDeviceManager(&token, video->deviceManager.put())) ||
            FAILED(video->deviceManager->ResetDevice(inputDevice, token)))
            return false;
    }
    auto output = videoType(MFVideoFormat_H264, width, height, fps);
    auto input = videoType(MFVideoFormat_NV12, width, height, fps);
    if (!input || !output || FAILED(output->SetUINT32(MF_MT_AVG_BITRATE, bitrate)) ||
        FAILED(output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main)))
        return false;

    const auto configure = [&](IMFTransform& transform) {
        DWORD inputs = 0, outputs = 0;
        if (FAILED(transform.GetStreamCount(&inputs, &outputs)) || inputs != 1 || outputs != 1)
            return false;
        DWORD inputStream = 0, outputStream = 0;
        const auto ids = transform.GetStreamIDs(1, &inputStream, 1, &outputStream);
        if (FAILED(ids) && ids != E_NOTIMPL)
            return false;
        com_ptr<ICodecAPI> codec;
        if (SUCCEEDED(transform.QueryInterface(IID_PPV_ARGS(codec.put())))) {
            VARIANT lowLatency{};
            lowLatency.vt = VT_BOOL;
            lowLatency.boolVal = VARIANT_TRUE;
            codec->SetValue(&CODECAPI_AVLowLatencyMode, &lowLatency);
            setEncoderOption(*codec.get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
            setEncoderOption(*codec.get(), CODECAPI_AVEncCommonMeanBitRate, bitrate);
            setEncoderOption(*codec.get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
            setEncoderOption(*codec.get(), CODECAPI_AVEncMPVGOPSize, std::max(1, fps / 2));
        }
        if (FAILED(transform.SetOutputType(outputStream, output.get(), 0)) ||
            FAILED(transform.SetInputType(inputStream, input.get(), 0)))
            return false;
        video->inputStream = inputStream;
        video->outputStream = outputStream;
        return true;
    };
    if (preferHardware && media && media->enumTransforms) {
        IMFActivate** matches = nullptr;
        UINT32 count = 0;
        const MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12};
        const MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, MFVideoFormat_H264};
        if (SUCCEEDED(media->enumTransforms(MFT_CATEGORY_VIDEO_ENCODER,
                                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                                           &in, &out, &matches, &count))) {
            for (UINT32 i = 0; i < count; ++i) {
                com_ptr<IMFTransform> transform;
                com_ptr<IMFAttributes> attributes;
                com_ptr<IMFMediaEventGenerator> events;
                if (!video->transform && SUCCEEDED(matches[i]->ActivateObject(IID_PPV_ARGS(transform.put())))) {
                    UINT32 asynchronous = FALSE;
                    if (SUCCEEDED(transform->GetAttributes(attributes.put())))
                        attributes->GetUINT32(MF_TRANSFORM_ASYNC, &asynchronous);
                    if ((!asynchronous ||
                         (SUCCEEDED(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE)) &&
                          SUCCEEDED(transform->QueryInterface(IID_PPV_ARGS(events.put()))))) &&
                        (!inputDevice || SUCCEEDED(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                            reinterpret_cast<ULONG_PTR>(video->deviceManager.get())))) &&
                        configure(*transform.get())) {
                        video->transform = std::move(transform);
                        video->events = std::move(events);
                        video->hardware = true;
                    }
                }
                matches[i]->Release();
            }
            CoTaskMemFree(matches);
        }
    }
    if (!video->transform &&
        (inputDevice || FAILED(CoCreateInstance(__uuidof(CMSH264EncoderMFT), nullptr, CLSCTX_INPROC_SERVER,
                                 IID_PPV_ARGS(video->transform.put()))) ||
         !configure(*video->transform.get())))
        return false;
    video->width = width;
    video->height = height;
    video->duration = 10'000'000 / fps;
    if (video->events) {
        if (!outputReady)
            return false;
        video->callback = winrt::make_self<EncoderEventCallback>(std::move(outputReady));
        if (FAILED(video->events->BeginGetEvent(video->callback.get(), nullptr)))
            return false;
    }
    startTransform(*video->transform.get());
    state = std::move(video);
    return true;
}

bool H264Encoder::collectEvent() {
    if (!state->callback)
        return true;
    auto ready = state->callback->take();
    if (!ready)
        return true;
    com_ptr<IMFMediaEvent> event;
    HRESULT status = S_OK;
    MediaEventType type{};
    if (FAILED(state->events->EndGetEvent(ready.get(), event.put())) ||
        FAILED(event->GetStatus(&status)) || FAILED(status) || FAILED(event->GetType(&type)) ||
        FAILED(state->events->BeginGetEvent(state->callback.get(), nullptr)))
        return false;
    if (type == METransformNeedInput)
        ++state->inputRequests;
    if (type == METransformHaveOutput)
        ++state->outputRequests;
    return true;
}

std::optional<H264Frame> H264Encoder::takeOutput() {
    if (!state || !collectEvent())
        return std::nullopt;
    if (!state->events || !state->outputRequests)
        return H264Frame{};
    --state->outputRequests;
    return readOutput();
}

std::optional<H264Frame> H264Encoder::encode(const ScreenFrame& frame, ID3D11Texture2D* surface) {
    if (!state || static_cast<bool>(state->deviceManager) != (surface != nullptr))
        return std::nullopt;
    BYTE* bytes = nullptr;
    if (!state->events || state->inputRequests) {
        const auto length = static_cast<DWORD>(state->width * state->height * 3 / 2);
        com_ptr<IMFSample> input;
        com_ptr<IMFMediaBuffer> buffer;
        if (surface) {
            const auto* media = mediaFoundation();
            if (FAILED(media->createSample(input.put())) ||
                FAILED(media->createSurfaceBuffer(__uuidof(ID3D11Texture2D), surface, 0, FALSE, buffer.put())) ||
                FAILED(input->AddBuffer(buffer.get())))
                return std::nullopt;
        } else {
            input = makeSample(length);
            if (!input || FAILED(input->GetBufferByIndex(0, buffer.put())) ||
                FAILED(buffer->Lock(&bytes, nullptr, nullptr)))
                return std::nullopt;
            toNv12(frame, state->width, state->height, bytes);
            buffer->Unlock();
            if (FAILED(buffer->SetCurrentLength(length)))
                return std::nullopt;
        }
        if (FAILED(input->SetSampleTime(state->time)) ||
            FAILED(input->SetSampleDuration(state->duration)) ||
            FAILED(state->transform->ProcessInput(state->inputStream, input.get(), 0)))
            return std::nullopt;
        state->time += state->duration;
        if (state->events)
            --state->inputRequests;
    }
    return state->events ? std::optional<H264Frame>{H264Frame{}} : readOutput();
}

std::optional<H264Frame> H264Encoder::readOutput() {
    com_ptr<IMFSample> output;
    const auto status = transformOutput(*state->transform.get(), output, state->outputStream);
    if (status == MF_E_TRANSFORM_NEED_MORE_INPUT)
        return H264Frame{};
    com_ptr<IMFMediaBuffer> encoded;
    BYTE* bytes = nullptr;
    DWORD used = 0;
    if (FAILED(status) || !output || FAILED(output->ConvertToContiguousBuffer(encoded.put())) ||
        FAILED(encoded->Lock(&bytes, nullptr, &used)))
        return std::nullopt;
    std::string packet(reinterpret_cast<const char*>(bytes), used);
    encoded->Unlock();
    const bool keyframe = hasNal(packet, 5);
    if (keyframe && !hasNal(packet, 7)) {
        com_ptr<IMFMediaType> type;
        UINT32 size = 0;
        if (FAILED(state->transform->GetOutputCurrentType(state->outputStream, type.put())) ||
            FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) || size > 4096)
            return std::nullopt;
        std::string header(size, '\0');
        if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, reinterpret_cast<BYTE*>(header.data()), size,
                                 nullptr)) ||
            !hasNal(header, 7))
            return std::nullopt;
        packet.insert(0, header);
    }
    return H264Frame{std::move(packet), keyframe};
}

struct H264Decoder::State {
    com_ptr<IMFTransform> transform;
    int width = 0, height = 0;
};

H264Decoder::H264Decoder() = default;
H264Decoder::~H264Decoder() = default;

void H264Decoder::reset() {
    state.reset();
}

bool H264Decoder::open(int width, int height) {
    reset();
    if (!validVideoSize(width, height))
        return false;
    auto video = std::make_unique<State>();
    auto input = videoType(MFVideoFormat_H264, width, height, 0);
    auto output = videoType(MFVideoFormat_NV12, width, height, 0);
    if (!input || !output ||
        FAILED(CoCreateInstance(__uuidof(CMSH264DecoderMFT), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(video->transform.put()))))
        return false;
    com_ptr<IMFAttributes> attributes;
    if (SUCCEEDED(video->transform->GetAttributes(attributes.put())))
        attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    if (FAILED(video->transform->SetInputType(0, input.get(), 0)) ||
        FAILED(video->transform->SetOutputType(0, output.get(), 0)))
        return false;
    video->width = width;
    video->height = height;
    startTransform(*video->transform.get());
    state = std::move(video);
    return true;
}

std::optional<std::shared_ptr<const ScreenFrame>> H264Decoder::decode(std::string_view bytes) {
    if (!state || bytes.empty())
        return {};
    auto input = makeSample(static_cast<DWORD>(bytes.size()));
    com_ptr<IMFMediaBuffer> buffer;
    BYTE* data = nullptr;
    if (!input || FAILED(input->GetBufferByIndex(0, buffer.put())) ||
        FAILED(buffer->Lock(&data, nullptr, nullptr)))
        return {};
    std::memcpy(data, bytes.data(), bytes.size());
    buffer->Unlock();
    if (FAILED(buffer->SetCurrentLength(static_cast<DWORD>(bytes.size()))) ||
        FAILED(state->transform->ProcessInput(0, input.get(), 0)))
        return {};

    com_ptr<IMFSample> output;
    auto status = transformOutput(*state->transform.get(), output);
    if (status == MF_E_TRANSFORM_STREAM_CHANGE) {
        if (!selectNv12(*state->transform.get()))
            return {};
        output = nullptr;
        status = transformOutput(*state->transform.get(), output);
    }
    if (status == MF_E_TRANSFORM_NEED_MORE_INPUT)
        return std::shared_ptr<const ScreenFrame>{};
    if (FAILED(status) || !output)
        return {};
    com_ptr<IMFMediaType> type;
    UINT32 codedWidth = 0, codedHeight = 0, stride = 0;
    const auto width = static_cast<UINT32>(state->width);
    const auto height = static_cast<UINT32>(state->height);
    if (FAILED(state->transform->GetOutputCurrentType(0, type.put())) ||
        FAILED(MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &codedWidth, &codedHeight)) ||
        codedWidth < width || codedWidth > width + 15 || codedHeight < height || codedHeight > height + 15)
        return {};
    if (FAILED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)))
        stride = codedWidth;
    if (stride < codedWidth || stride > 8192)
        return {};
    buffer = nullptr;
    DWORD length = 0;
    if (FAILED(output->ConvertToContiguousBuffer(buffer.put())) ||
        FAILED(buffer->Lock(&data, nullptr, &length)))
        return {};
    std::shared_ptr<ScreenFrame> frame;
    if (length >= static_cast<std::size_t>(stride) * codedHeight * 3 / 2) {
        frame = std::make_shared<ScreenFrame>(
            ScreenFrame{static_cast<int>(width), static_cast<int>(height),
                        std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)});
        nv12ToRgba(data, data + stride * codedHeight, stride, width, height, frame->pixels.data());
    }
    buffer->Unlock();
    if (!frame)
        return {};
    return std::shared_ptr<const ScreenFrame>(std::move(frame));
}

} // namespace pearsonal::quic
