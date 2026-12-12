#pragma once

#include "media/screen_share.hpp"

#include <wincodec.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <d3d11.h>

#include <optional>

namespace pearsonal {

class GraphicsCapture {
public:
    /// @brief Starts Windows Graphics Capture for the selected window or display.
    bool start(const ScreenMonitor& source, std::function<void()> frameReady = {});
    /// @brief Stops capture and releases its graphics resources.
    void stop();
    /// @brief Returns the newest available frame.
    std::optional<ScreenFrame> read(int heightLimit = 0,
                                    winrt::com_ptr<ID3D11Texture2D>* encoderSurface = nullptr,
                                    int encoderWidth = 0, int encoderHeight = 0,
                                    std::optional<ScreenFrame>* preview = nullptr, int previewHeight = 0,
                                    std::pair<int, int>* sourceSize = nullptr);
    bool active() const { return static_cast<bool>(pool); }

private:
    struct VideoScaler {
        winrt::com_ptr<ID3D11VideoProcessorEnumerator> formats;
        winrt::com_ptr<ID3D11VideoProcessor> processor;
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::com_ptr<ID3D11VideoProcessorOutputView> output;
        UINT width = 0, height = 0;
    };
    winrt::com_ptr<ID3D11Texture2D> scaleTexture(ID3D11Texture2D& source, UINT width, UINT height,
                                                DXGI_FORMAT format);
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<ID3D11Texture2D> staging;
    winrt::com_ptr<ID3D11VideoDevice> videoDevice;
    winrt::com_ptr<ID3D11VideoContext> videoContext;
    VideoScaler rgbScaler, nv12Scaler;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice runtimeDevice{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker frameSubscription;
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::SizeInt32 size{};
};

/// @brief Calculates the output dimensions while preserving aspect ratio.
std::pair<int, int> screenSize(const ScreenMonitor& monitor, int height);
/// @brief Creates the Windows Imaging Component factory used by screen capture.
winrt::com_ptr<IWICImagingFactory> createScreenCodec();
/// @brief Downsamples captured pixels using bilinear interpolation.
std::optional<ScreenFrame> scaleScreenFrame(IWICImagingFactory& codec, const ScreenFrame& frame,
                                            int width, int height);
/// @brief Captures a display and scales it to the requested height limit.
std::optional<ScreenFrame> captureScreen(const ScreenMonitor& monitor, int height);
/// @brief Captures a window through the fallback capture path.
std::optional<ScreenFrame> captureWindow(const ScreenMonitor& source);
/// @brief Encodes a screen frame as JPEG within a size budget.
std::string encodeScreenFrame(IWICImagingFactory& codec, const ScreenFrame& frame, int height,
                              std::size_t targetBytes);
/// @brief Decodes a JPEG and validates its dimensions against the offer.
std::shared_ptr<const ScreenFrame> decodeScreenFrame(IWICImagingFactory& codec, std::string_view jpeg,
                                                     int maxWidth, int maxHeight);

} // namespace pearsonal
