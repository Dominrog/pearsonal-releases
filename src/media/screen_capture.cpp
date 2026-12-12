#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "media/screen_capture.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <dxgi.h>
#include <d3d10.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace pearsonal {
namespace {

/// @brief Collects a display and its current dimensions from Windows.
BOOL CALLBACK addMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto& displays = *reinterpret_cast<std::vector<ScreenMonitor>*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info))
        return TRUE;
    const auto& bounds = info.rcMonitor;
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0)
        return TRUE;
    const auto index = displays.size() + 1;
    auto label = "Display " + std::to_string(index) + " (" + std::to_string(width) + "x" +
                 std::to_string(height) + ")";
    if (info.dwFlags & MONITORINFOF_PRIMARY)
        label += " - Primary";
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const int refresh = EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
                                mode.dmDisplayFrequency > 1 && mode.dmDisplayFrequency <= quic::maxScreenFps
                            ? static_cast<int>(mode.dmDisplayFrequency)
                            : 60;
    displays.push_back({info.szDevice, std::move(label), width, height, bounds.left, bounds.top, refresh});
    return TRUE;
}

/// @brief Collects an eligible visible window for application capture.
BOOL CALLBACK addApplication(HWND window, LPARAM data) {
    DWORD pid = 0, cloaked = 0;
    GetWindowThreadProcessId(window, &pid);
    RECT bounds{};
    wchar_t title[256]{};
    if (!pid || pid == GetCurrentProcessId() || !IsWindowVisible(window) || IsIconic(window) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) ||
        (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) ||
        !GetWindowRect(window, &bounds) || bounds.right <= bounds.left || bounds.bottom <= bounds.top ||
        !GetWindowTextW(window, title, static_cast<int>(std::size(title))))
        return TRUE;
    const auto id = reinterpret_cast<std::uintptr_t>(window);
    auto& applications = *reinterpret_cast<std::vector<ScreenMonitor>*>(data);
    applications.push_back({L"app:" + std::to_wstring(id) + L':' + std::to_wstring(pid),
                            winrt::to_string(title), bounds.right - bounds.left, bounds.bottom - bounds.top,
                            bounds.left, bounds.top, 60, id, pid});
    return TRUE;
}

/// @brief Compresses the image within the supplied byte ceiling.
std::string encodeJpeg(IWICImagingFactory& codec, IWICBitmapSource& bitmap, float quality,
                       WICJpegYCrCbSubsamplingOption subsampling, std::size_t maximumBytes) {
    winrt::com_ptr<IStream> stream;
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    winrt::com_ptr<IPropertyBag2> properties;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put())) ||
        FAILED(codec.CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.put())) ||
        FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(frame.put(), properties.put())))
        return {};

    wchar_t qualityName[] = L"ImageQuality";
    wchar_t subsamplingName[] = L"JpegYCrCbSubsampling";
    PROPBAG2 options[2]{};
    options[0].pstrName = qualityName;
    options[1].pstrName = subsamplingName;
    VARIANT values[2]{};
    values[0].vt = VT_R4;
    values[0].fltVal = quality;
    values[1].vt = VT_UI1;
    values[1].bVal = static_cast<BYTE>(subsampling);
    auto format = GUID_WICPixelFormat24bppBGR;
    UINT width = 0, height = 0;
    if (FAILED(properties->Write(2, options, values)) || FAILED(frame->Initialize(properties.get())) ||
        FAILED(bitmap.GetSize(&width, &height)) || FAILED(frame->SetSize(width, height)) ||
        FAILED(frame->SetPixelFormat(&format)) || FAILED(frame->WriteSource(&bitmap, nullptr)) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return {};

    STATSTG stat{};
    LARGE_INTEGER start{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart == 0 ||
        stat.cbSize.QuadPart > maximumBytes || FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr)))
        return {};
    std::string jpeg(static_cast<size_t>(stat.cbSize.QuadPart), '\0');
    ULONG read = 0;
    if (FAILED(stream->Read(jpeg.data(), static_cast<ULONG>(jpeg.size()), &read)) || read != jpeg.size())
        return {};
    return jpeg;
}

} // namespace

std::vector<ScreenMonitor> screenMonitors() {
    std::vector<ScreenMonitor> displays;
    EnumDisplayMonitors(nullptr, nullptr, addMonitor, reinterpret_cast<LPARAM>(&displays));
    return displays;
}

std::vector<ScreenMonitor> screenApplications() {
    std::vector<ScreenMonitor> applications;
    EnumWindows(addApplication, reinterpret_cast<LPARAM>(&applications));
    return applications;
}

bool GraphicsCapture::start(const ScreenMonitor& source, std::function<void()> frameReady) {
    using namespace winrt::Windows::Graphics::Capture;
    using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
    stop();
    try {
        if (!GraphicsCaptureSession::IsSupported())
            return false;
        const auto createDevice = [&](D3D_DRIVER_TYPE driver) {
            return D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                     D3D11_SDK_VERSION, device.put(), nullptr, context.put());
        };
        if (FAILED(createDevice(D3D_DRIVER_TYPE_HARDWARE)) && FAILED(createDevice(D3D_DRIVER_TYPE_WARP)))
            return false;
        const auto dxgi = device.as<IDXGIDevice>();
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
        runtimeDevice = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        const auto itemId = winrt::guid_of<GraphicsCaptureItem>();
        if (source.window) {
            winrt::check_hresult(interop->CreateForWindow(reinterpret_cast<HWND>(source.window), itemId,
                                                          winrt::put_abi(item)));
        } else {
            const POINT center{source.x + source.width / 2, source.y + source.height / 2};
            const auto monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONULL);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!monitor || !GetMonitorInfoW(monitor, &info) || source.device != info.szDevice) {
                stop();
                return false;
            }
            winrt::check_hresult(interop->CreateForMonitor(monitor, itemId, winrt::put_abi(item)));
        }
        size = item.Size();
        if (size.Width <= 0 || size.Height <= 0 || size.Width > quic::maxScreenDimension ||
            size.Height > quic::maxScreenDimension ||
            static_cast<long long>(size.Width) * size.Height > quic::maxScreenPixels) {
            stop();
            return false;
        }
        pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
            runtimeDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
        if (frameReady) {
            frameSubscription = pool.FrameArrived(winrt::auto_revoke,
                [notify = std::move(frameReady)](const auto&, const auto&) { notify(); });
        }
        session = pool.CreateCaptureSession(item);
        session.StartCapture();
        return true;
    } catch (const winrt::hresult_error&) {
        stop();
        return false;
    }
}

void GraphicsCapture::stop() {
    frameSubscription.revoke();
    try {
        if (session)
            session.Close();
    } catch (const winrt::hresult_error&) {
    }
    try {
        if (pool)
            pool.Close();
    } catch (const winrt::hresult_error&) {
    }
    session = nullptr;
    pool = nullptr;
    runtimeDevice = nullptr;
    staging = nullptr;
    rgbScaler = {};
    nv12Scaler = {};
    videoContext = nullptr;
    videoDevice = nullptr;
    context = nullptr;
    device = nullptr;
}

winrt::com_ptr<ID3D11Texture2D> GraphicsCapture::scaleTexture(ID3D11Texture2D& source, UINT width,
                                                            UINT height, DXGI_FORMAT format) {
    const bool encoderInput = format == DXGI_FORMAT_NV12;
    auto& scaler = encoderInput ? nv12Scaler : rgbScaler;
    if (scaler.width != width || scaler.height != height) {
        scaler = {};
        scaler.width = width;
        scaler.height = height;
        videoContext = context.try_as<ID3D11VideoContext>();
        videoDevice = device.try_as<ID3D11VideoDevice>();
        if (!videoContext || !videoDevice)
            return nullptr;

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputWidth = size.Width;
        content.InputHeight = size.Height;
        content.OutputWidth = width;
        content.OutputHeight = height;
        content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
        UINT inputSupport = 0, outputSupport = 0;
        if (FAILED(videoDevice->CreateVideoProcessorEnumerator(&content, scaler.formats.put())) ||
            FAILED(scaler.formats->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &inputSupport)) ||
            !(inputSupport & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
            FAILED(scaler.formats->CheckVideoProcessorFormat(format, &outputSupport)) ||
            !(outputSupport & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) ||
            FAILED(videoDevice->CreateVideoProcessor(scaler.formats.get(), 0, scaler.processor.put())))
            return nullptr;

        if (encoderInput) {
            const auto multithread = context.try_as<ID3D10Multithread>();
            if (!multithread) {
                scaler.processor = nullptr;
                return nullptr;
            }
            multithread->SetMultithreadProtected(TRUE);
            D3D11_VIDEO_PROCESSOR_COLOR_SPACE inputColor{}, outputColor{};
            inputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
            outputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
            videoContext->VideoProcessorSetStreamColorSpace(scaler.processor.get(), 0, &inputColor);
            videoContext->VideoProcessorSetOutputColorSpace(scaler.processor.get(), &outputColor);
        }
        const RECT inputRect{0, 0, size.Width, size.Height};
        const RECT outputRect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        videoContext->VideoProcessorSetStreamAutoProcessingMode(scaler.processor.get(), 0, FALSE);
        videoContext->VideoProcessorSetStreamSourceRect(scaler.processor.get(), 0, TRUE, &inputRect);
        videoContext->VideoProcessorSetStreamDestRect(scaler.processor.get(), 0, TRUE, &outputRect);
        videoContext->VideoProcessorSetOutputTargetRect(scaler.processor.get(), TRUE, &outputRect);
    }
    if (!scaler.processor)
        return nullptr;

    winrt::com_ptr<ID3D11Texture2D> frameTexture = scaler.texture;
    winrt::com_ptr<ID3D11VideoProcessorOutputView> frameOutput = scaler.output;
    // The encoder can retain the surface after ProcessInput, so streamed surfaces are never overwritten.
    if (!frameOutput) {
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = width;
        texture.Height = height;
        texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
        texture.Format = format;
        texture.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output{};
        output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateTexture2D(&texture, nullptr, frameTexture.put())) ||
            FAILED(videoDevice->CreateVideoProcessorOutputView(frameTexture.get(), scaler.formats.get(),
                                                               &output, frameOutput.put()))) {
            scaler.processor = nullptr;
            return nullptr;
        }
        if (!encoderInput) {
            scaler.texture = frameTexture;
            scaler.output = frameOutput;
        }
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input{};
    input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    winrt::com_ptr<ID3D11VideoProcessorInputView> view;
    if (FAILED(videoDevice->CreateVideoProcessorInputView(&source, scaler.formats.get(), &input, view.put()))) {
        scaler.processor = nullptr;
        return nullptr;
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = view.get();
    if (FAILED(videoContext->VideoProcessorBlt(scaler.processor.get(), frameOutput.get(), 0, 1, &stream))) {
        scaler.processor = nullptr;
        return nullptr;
    }
    return frameTexture;
}

std::optional<ScreenFrame> GraphicsCapture::read(int heightLimit,
                                                winrt::com_ptr<ID3D11Texture2D>* encoderSurface,
                                                int encoderWidth, int encoderHeight,
                                                std::optional<ScreenFrame>* preview, int previewHeight,
                                                std::pair<int, int>* sourceSize) {
    if (encoderSurface)
        *encoderSurface = nullptr;
    if (!pool)
        return std::nullopt;
    try {
        auto frame = pool.TryGetNextFrame();
        if (!frame)
            return std::nullopt;
        if (auto newer = pool.TryGetNextFrame())
            frame = std::move(newer);
        const auto content = frame.ContentSize();
        if (content.Width <= 0 || content.Height <= 0 || content.Width > quic::maxScreenDimension ||
            content.Height > quic::maxScreenDimension ||
            static_cast<long long>(content.Width) * content.Height > quic::maxScreenPixels)
            return std::nullopt;
        if (content.Width != size.Width || content.Height != size.Height) {
            frame.Close();
            using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
            pool.Recreate(runtimeDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, content);
            staging = nullptr;
            rgbScaler = {};
            nv12Scaler = {};
            size = content;
            return std::nullopt;
        }
        const auto access =
            frame.Surface().as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> source;
        winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), source.put_void()));
        D3D11_TEXTURE2D_DESC format{};
        source->GetDesc(&format);
        if (format.Width < static_cast<UINT>(size.Width) || format.Height < static_cast<UINT>(size.Height))
            return std::nullopt;
        int width = size.Width, height = size.Height;
        if (sourceSize)
            *sourceSize = {width, height};
        if (encoderSurface && encoderWidth > 0 && encoderHeight > 0 &&
            encoderWidth <= width && encoderHeight <= height) {
            *encoderSurface = scaleTexture(*source.get(), encoderWidth, encoderHeight, DXGI_FORMAT_NV12);
            if (*encoderSurface) {
                context->Flush();
                if (!preview)
                    return ScreenFrame{encoderWidth, encoderHeight, {}};
                heightLimit = previewHeight;
            }
        }
        auto* readback = source.get();
        winrt::com_ptr<ID3D11Texture2D> scaled;
        if (heightLimit > 0 && heightLimit < height) {
            const int targetWidth = std::max(1, width * heightLimit / height);
            scaled = scaleTexture(*source.get(), targetWidth, heightLimit, DXGI_FORMAT_B8G8R8A8_UNORM);
            if (scaled) {
                readback = scaled.get();
                width = targetWidth;
                height = heightLimit;
            }
        }
        if (staging) {
            D3D11_TEXTURE2D_DESC existing{};
            staging->GetDesc(&existing);
            if (existing.Width != static_cast<UINT>(width) || existing.Height != static_cast<UINT>(height))
                staging = nullptr;
        }
        if (!staging) {
            readback->GetDesc(&format);
            format.Width = width;
            format.Height = height;
            format.Usage = D3D11_USAGE_STAGING;
            format.BindFlags = 0;
            format.MiscFlags = 0;
            format.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(device->CreateTexture2D(&format, nullptr, staging.put()));
        }
        const D3D11_BOX region{0, 0, 0, static_cast<UINT>(width), static_cast<UINT>(height), 1};
        context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, readback, 0, &region);
        const auto rowBytes = static_cast<std::size_t>(width) * 4;
        ScreenFrame pixels{width, height, std::vector<std::uint8_t>(rowBytes * height)};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        winrt::check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
        for (int row = 0; row < height; ++row) {
            std::memcpy(pixels.pixels.data() + row * rowBytes,
                        static_cast<BYTE*>(mapped.pData) + row * mapped.RowPitch, rowBytes);
        }
        context->Unmap(staging.get(), 0);
        if (encoderSurface && *encoderSurface) {
            *preview = std::move(pixels);
            return ScreenFrame{encoderWidth, encoderHeight, {}};
        }
        return pixels;
    } catch (const winrt::hresult_error&) {
        if (encoderSurface)
            *encoderSurface = nullptr;
        stop();
        return std::nullopt;
    }
}

std::pair<int, int> screenSize(const ScreenMonitor& monitor, int height) {
    const auto targetHeight = height ? std::min(height, quic::maxScreenDimension) : quic::maxScreenDimension;
    const auto pixels = static_cast<double>(monitor.width) * monitor.height;
    const double scale = std::min({1.0, static_cast<double>(targetHeight) / monitor.height,
                                   static_cast<double>(quic::maxScreenDimension) / monitor.width,
                                   std::sqrt(quic::maxScreenPixels / pixels)});
    return {std::max(1, static_cast<int>(monitor.width * scale)),
            std::max(1, static_cast<int>(monitor.height * scale))};
}

winrt::com_ptr<IWICImagingFactory> createScreenCodec() {
    winrt::com_ptr<IWICImagingFactory> codec;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(codec.put()));
    return codec;
}

std::optional<ScreenFrame> captureWindow(const ScreenMonitor& source) {
    const auto window = reinterpret_cast<HWND>(source.window);
    DWORD pid = 0;
    RECT bounds{};
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid != source.process || IsIconic(window) || !GetWindowRect(window, &bounds))
        return std::nullopt;
    const auto width = bounds.right - bounds.left;
    const auto height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0 || width > quic::maxScreenDimension || height > quic::maxScreenDimension ||
        static_cast<long long>(width) * height > quic::maxScreenPixels)
        return std::nullopt;
    ScreenFrame frame{width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    const auto memory = CreateCompatibleDC(nullptr);
    if (!memory)
        return std::nullopt;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    const auto bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const auto previous = bitmap ? SelectObject(memory, bitmap) : nullptr;
    bool captured = false;
    if (previous && previous != HGDI_ERROR) {
        std::memset(pixels, 0, frame.pixels.size());
        DWORD_PTR unused = 0;
        captured = SendMessageTimeoutW(window, WM_PRINT, reinterpret_cast<WPARAM>(memory),
                                       PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND | PRF_CHILDREN,
                                       SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &unused) != 0;
        if (captured) {
            GdiFlush();
            std::memcpy(frame.pixels.data(), pixels, frame.pixels.size());
        }
        SelectObject(memory, previous);
    }
    if (bitmap)
        DeleteObject(bitmap);
    DeleteDC(memory);
    if (!captured)
        return std::nullopt;
    return frame;
}

std::optional<ScreenFrame> captureScreen(const ScreenMonitor& monitor, int height) {
    const auto [width, rows] = screenSize(monitor, height);
    ScreenFrame frame{width, rows, std::vector<std::uint8_t>(static_cast<size_t>(width) * rows * 4)};
    const auto desktop = GetDC(nullptr);
    if (!desktop)
        return std::nullopt;
    const auto memory = CreateCompatibleDC(desktop);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -rows;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    const auto bitmap =
        memory ? CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    const auto previous = bitmap ? SelectObject(memory, bitmap) : nullptr;
    bool captured = false;
    if (previous && previous != HGDI_ERROR) {
        SetStretchBltMode(memory, HALFTONE);
        SetBrushOrgEx(memory, 0, 0, nullptr);
        // CAPTUREBLT can temporarily hide the local cursor during repeated desktop captures.
        captured = StretchBlt(memory, 0, 0, width, rows, desktop, monitor.x, monitor.y, monitor.width,
                              monitor.height, SRCCOPY) != FALSE;
        if (captured) {
            GdiFlush();
            std::memcpy(frame.pixels.data(), pixels, frame.pixels.size());
        }
        SelectObject(memory, previous);
    }
    if (bitmap)
        DeleteObject(bitmap);
    if (memory)
        DeleteDC(memory);
    ReleaseDC(nullptr, desktop);
    if (!captured)
        return std::nullopt;
    return frame;
}

std::optional<ScreenFrame> scaleScreenFrame(IWICImagingFactory& codec, const ScreenFrame& frame,
                                            int width, int height) {
#if defined(_M_X64) || defined(__x86_64__)
    (void)codec;
    struct Sample {
        int first, second, weight;
    };
    const auto sampleAt = [](int position, int source, int target) {
        const auto center = ((2LL * position + 1) * source * 128 / target) - 128;
        const auto offset = std::clamp(center, 0LL, (source - 1LL) * 256);
        const auto first = static_cast<int>(offset / 256);
        return Sample{first, std::min(first + 1, source - 1), static_cast<int>(offset % 256)};
    };
    std::vector<Sample> columns;
    columns.reserve(width);
    for (int x = 0; x < width; ++x)
        columns.push_back(sampleAt(x, frame.width, width));
    ScreenFrame scaled{width, height,
                       std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    const auto zero = _mm_setzero_si128();
    const auto load = [&](const std::uint8_t* row, int x) {
        std::int32_t pixel;
        std::memcpy(&pixel, row + x * 4, sizeof(pixel));
        return _mm_unpacklo_epi8(_mm_cvtsi32_si128(pixel), zero);
    };
    const auto blend = [](__m128i first, __m128i second, __m128i weight, __m128i inverse) {
        return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(first, inverse),
                                                        _mm_mullo_epi16(second, weight)),
                                          _mm_set1_epi16(128)), 8);
    };
    auto* out = scaled.pixels.data();
    for (int y = 0; y < height; ++y) {
        const auto vertical = sampleAt(y, frame.height, height);
        const auto* top = frame.pixels.data() + static_cast<std::size_t>(vertical.first) * frame.width * 4;
        const auto* bottom = frame.pixels.data() + static_cast<std::size_t>(vertical.second) * frame.width * 4;
        const auto verticalWeight = _mm_set1_epi16(static_cast<short>(vertical.weight));
        const auto verticalInverse = _mm_set1_epi16(static_cast<short>(256 - vertical.weight));
        for (const auto& column : columns) {
            const auto weight = _mm_set1_epi16(static_cast<short>(column.weight));
            const auto inverse = _mm_set1_epi16(static_cast<short>(256 - column.weight));
            const auto above = blend(load(top, column.first), load(top, column.second), weight, inverse);
            const auto below = blend(load(bottom, column.first), load(bottom, column.second), weight, inverse);
            const auto value = blend(above, below, verticalWeight, verticalInverse);
            const auto pixel = _mm_cvtsi128_si32(_mm_packus_epi16(value, zero));
            std::memcpy(out, &pixel, sizeof(pixel));
            out += sizeof(pixel);
        }
    }
    return scaled;
#else
    winrt::com_ptr<IWICBitmap> bitmap;
    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(codec.CreateBitmapFromMemory(frame.width, frame.height, GUID_WICPixelFormat32bppBGR,
                                            frame.width * 4, static_cast<UINT>(frame.pixels.size()),
                                            const_cast<BYTE*>(frame.pixels.data()), bitmap.put())) ||
        FAILED(codec.CreateBitmapScaler(scaler.put())) ||
        FAILED(scaler->Initialize(bitmap.get(), width, height, WICBitmapInterpolationModeLinear)))
        return std::nullopt;
    ScreenFrame scaled{width, height,
                       std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    if (FAILED(scaler->CopyPixels(nullptr, width * 4, static_cast<UINT>(scaled.pixels.size()),
                                  scaled.pixels.data())))
        return std::nullopt;
    return scaled;
#endif
}

std::string encodeScreenFrame(IWICImagingFactory& codec, const ScreenFrame& frame, int height,
                              std::size_t targetBytes) {
    winrt::com_ptr<IWICBitmap> bitmap;
    if (FAILED(codec.CreateBitmapFromMemory(frame.width, frame.height, GUID_WICPixelFormat32bppBGR,
                                            frame.width * 4, static_cast<UINT>(frame.pixels.size()),
                                            const_cast<BYTE*>(frame.pixels.data()), bitmap.put()))) {
        return {};
    }
    IWICBitmapSource* source = bitmap.get();
    winrt::com_ptr<IWICBitmapScaler> scaler;
    int width = frame.width;
    if (height < frame.height) {
        width = std::max(1, frame.width * height / frame.height);
        if (FAILED(codec.CreateBitmapScaler(scaler.put())) ||
            FAILED(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant)))
            return {};
        source = scaler.get();
    }
    winrt::com_ptr<IWICFormatConverter> converter;
    if (FAILED(codec.CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr,
                                     0.0, WICBitmapPaletteTypeCustom)))
        return {};
    // Keep colored text sharp when the bitrate allows it.
    const auto pixels = static_cast<std::size_t>(width) * height;
    const auto maximumBytes =
        width <= 1920 && height <= 1080 ? quic::standardScreenJpegBytes : quic::maxScreenJpegBytes;
    std::string smallest;
    if (targetBytes >= pixels / 20) {
        smallest = encodeJpeg(codec, *converter.get(), 0.90f, WICJpegYCrCbSubsampling444, maximumBytes);
        if (!smallest.empty() && smallest.size() <= targetBytes)
            return smallest;
    }
    for (const float quality : {0.72f, 0.48f, 0.24f}) {
        if (quality == 0.72f && targetBytes < pixels / 40)
            continue;
        auto jpeg = encodeJpeg(codec, *converter.get(), quality, WICJpegYCrCbSubsampling420, maximumBytes);
        if (jpeg.empty())
            continue;
        if (jpeg.size() <= targetBytes)
            return jpeg;
        if (smallest.empty() || jpeg.size() < smallest.size())
            smallest = std::move(jpeg);
    }
    if (smallest.empty())
        return encodeJpeg(codec, *converter.get(), 0.08f, WICJpegYCrCbSubsampling420, maximumBytes);
    return smallest;
}

std::shared_ptr<const ScreenFrame> decodeScreenFrame(IWICImagingFactory& codec, std::string_view jpeg,
                                                     int maxWidth, int maxHeight) {
    if (jpeg.size() < 3 || jpeg.size() > quic::maxScreenJpegBytes ||
        static_cast<unsigned char>(jpeg[0]) != 0xff || static_cast<unsigned char>(jpeg[1]) != 0xd8)
        return {};
    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICFormatConverter> converter;
    UINT width = 0, height = 0;
    if (FAILED(codec.CreateStream(stream.put())) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(jpeg.data())),
                                            static_cast<DWORD>(jpeg.size()))) ||
        FAILED(codec.CreateDecoder(GUID_ContainerFormatJpeg, nullptr, decoder.put())) ||
        FAILED(decoder->Initialize(stream.get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, frame.put())) || FAILED(frame->GetSize(&width, &height)) || !width ||
        !height || width > static_cast<UINT>(maxWidth) || height > static_cast<UINT>(maxHeight) ||
        FAILED(codec.CreateFormatConverter(converter.put())) ||
        FAILED(converter->Initialize(frame.get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return {};
    auto result = std::make_shared<ScreenFrame>(
        ScreenFrame{static_cast<int>(width), static_cast<int>(height),
                    std::vector<std::uint8_t>(static_cast<size_t>(width) * height * 4)});
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(result->pixels.size()),
                                     result->pixels.data())))
        return {};
    return result;
}

} // namespace pearsonal
