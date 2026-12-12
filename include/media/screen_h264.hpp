#pragma once

#include "media/screen_share.hpp"

#include <memory>
#include <optional>
#include <d3d11.h>

namespace pearsonal::quic {

inline constexpr int maxH264Width = 3840;
inline constexpr int maxH264Height = 2160;

struct H264Frame {
    std::string bytes;
    bool keyframe = false;
};

class H264Encoder {
public:
    H264Encoder();
    ~H264Encoder();
    /// @brief Configures the Media Foundation encoder for the requested dimensions, frame rate, and bitrate.
    bool open(int width, int height, int fps, int bitrate, bool preferHardware = true,
              ID3D11Device* inputDevice = nullptr, std::function<void()> outputReady = {});
    bool hardware() const;
    /// @brief Encodes one frame and reports whether it can be decoded independently.
    std::optional<H264Frame> encode(const ScreenFrame& frame, ID3D11Texture2D* surface = nullptr);
    /// @brief Retrieves an asynchronous output packet without submitting an input frame.
    std::optional<H264Frame> takeOutput();

private:
    struct State;
    bool collectEvent();
    std::optional<H264Frame> readOutput();
    std::unique_ptr<State> state;
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();
    /// @brief Configures the Media Foundation decoder for the advertised dimensions.
    bool open(int width, int height);
    /// @brief Discards the current decoder and its reference frames.
    void reset();
    // An empty frame means the decoder accepted the input and needs more packets.
    /// @brief Feeds a compressed frame to the decoder and returns any decoded output.
    std::optional<std::shared_ptr<const ScreenFrame>> decode(std::string_view bytes);

private:
    struct State;
    std::unique_ptr<State> state;
};

} // namespace pearsonal::quic
