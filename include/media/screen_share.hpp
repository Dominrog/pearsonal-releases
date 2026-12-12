#pragma once

#include "quic/connection_quality.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pearsonal {

struct ScreenMonitor {
    std::wstring device;
    std::string label;
    int width;
    int height;
    int x;
    int y;
    int refreshRate = 60;
    std::uintptr_t window = 0;
    std::uint32_t process = 0;
};

struct ScreenOffer {
    std::string origin;
    int width;
    int height;
    int fps;

    bool operator==(const ScreenOffer& other) const {
        return origin == other.origin && width == other.width && height == other.height && fps == other.fps;
    }
};

struct ScreenFrame {
    int width;
    int height;
    std::vector<std::uint8_t> pixels;
};

struct ScreenView {
    std::vector<ScreenOffer> offers;
    std::string watching;
    std::shared_ptr<const ScreenFrame> frame;
    std::shared_ptr<const ScreenFrame> preview;
    std::shared_ptr<const ScreenFrame> snapshot;
    std::string snapshotSource;
    std::vector<std::string> viewers;
    std::string status;
    int receiveHeight = 0;
    int receiveFps = 0;
    int receiveVolumeDb = 0;
    bool sharing = false;
    bool adaptingQuality = false;
    bool watchingH264 = false;

    bool operator==(const ScreenView& other) const {
        return offers == other.offers && watching == other.watching && frame == other.frame &&
               preview == other.preview && snapshot == other.snapshot &&
               snapshotSource == other.snapshotSource && viewers == other.viewers && status == other.status &&
               receiveHeight == other.receiveHeight && receiveFps == other.receiveFps &&
               receiveVolumeDb == other.receiveVolumeDb && sharing == other.sharing &&
               adaptingQuality == other.adaptingQuality && watchingH264 == other.watchingH264;
    }
};

inline constexpr int defaultScreenBitrateMbps = 8;

struct ScreenCommand {
    enum class Action { Start, Stop, Watch, StopWatching, ReceiveSettings, ReceiveVolume, Snapshot };
    Action action;
    std::wstring monitor;
    std::string target;
    int height = 0;
    int fps = 0;
    int bitrateMbps = defaultScreenBitrateMbps;
    bool audio = false;
    int volumeDb = 0;
};

/// @brief Enumerates displays available for sharing.
std::vector<ScreenMonitor> screenMonitors();
/// @brief Enumerates application windows available for sharing.
std::vector<ScreenMonitor> screenApplications();

class ChatWindow;

namespace quic {

inline constexpr int maxScreenDimension = 8192;
inline constexpr int maxScreenPixels = 7680 * 4320;
inline constexpr int maxScreenFps = 1000;
inline constexpr int maxStreamFps = 60;
inline constexpr std::size_t standardScreenJpegBytes = 384 * 1024;
inline constexpr std::size_t maxScreenJpegBytes = 1024 * 1024;
inline constexpr std::size_t screenPacketHeaderBytes = 82;
inline constexpr std::size_t maxScreenPacketBytes = maxScreenJpegBytes + screenPacketHeaderBytes;

/// @brief Coordinates screen capture, video routes, and playback in a room.
class RoomScreen {
public:
    using Send = std::function<bool(int, const std::string&)>;
    using Broadcast = std::function<void(int, const std::string&)>;
    using SendFrame = std::function<void(int, std::string_view, std::string)>;
    using ConnectionQuality = std::function<std::optional<LinkQuality>(int)>;

    RoomScreen(ChatWindow& window, std::string origin, Send send, Broadcast broadcast, SendFrame sendFrame,
               ConnectionQuality connectionQuality);
    ~RoomScreen();
    /// @brief Starts the worker for screen sharing and playback.
    void start();
    /// @brief Stops screen sharing and joins the worker.
    void stop();
    /// @brief Requests a fresh screen-sharing offer after a peer joins.
    void announce();
    /// @brief Queues a screen-sharing action requested by the UI.
    void command(ScreenCommand command);
    /// @brief Queues a screen-sharing control message from a neighboring peer.
    void receive(int via, std::string_view control);
    /// @brief Queues a received video frame for forwarding or decoding.
    void receiveFrame(int via, std::string bytes);

private:
    class State;
    std::unique_ptr<State> state;
};

} // namespace quic
} // namespace pearsonal
