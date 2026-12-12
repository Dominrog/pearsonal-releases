#pragma once

#include "quic/chat.hpp"
#include "quic/connection_quality.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace pearsonal::quic {

class ChatConsole;

/// @brief Queues reliable messages and media for one peer's QUIC connection.
class MeshChannel {
public:
    MeshChannel() = default;
    ~MeshChannel();
    MeshChannel(const MeshChannel&) = delete;
    MeshChannel& operator=(const MeshChannel&) = delete;

    /// @brief Reports whether the Windows events used by the channel were created.
    bool valid() const {
        return stopped && queued;
    }

    /// @brief Reports whether the connected peer accepts the required voice datagrams.
    bool voiceReady() const;
    /// @brief Records whether a sent voice datagram was delivered or lost.
    void recordVoiceOutcome(bool lost);
    /// @brief Updates the Opus loss estimate after enough datagram outcomes arrive.
    std::optional<int> sampleVoiceLoss();
    /// @brief Counts an outgoing voice packet discarded locally.
    void recordVoiceDrop();
    /// @brief Publishes transport metrics with the latest local voice drop count.
    void updateQuality(LinkQuality sample);
    /// @brief Returns the last available sample for a connected peer.
    std::optional<LinkQuality> connectionQuality();
    /// @brief Clears unsent data and samples before the next connection.
    void resetForReconnect();
    /// @brief Signals the connection worker to stop.
    void cancel();
    /// @brief Queues a reliable message when the peer has queue capacity.
    bool enqueue(const std::string& line);
    /// @brief Queues a short-lived voice datagram and discards stale backlog.
    void enqueueVoice(std::string_view packet);
    /// @brief Drains the reliable message queue for the transport worker.
    std::deque<std::string> takeMessages();

    struct VoicePacket {
        std::string bytes;
        std::chrono::steady_clock::time_point expires;
    };

    /// @brief Drains live voice packets within the requested send budget.
    std::deque<VoicePacket> takeVoice(std::size_t available);
    /// @brief Queues a video frame on the route to a viewer.
    void enqueueScreen(std::string_view viewer, std::string bytes);
    /// @brief Returns the next eligible video frame for transmission.
    std::string takeScreen();

    const HANDLE stopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE queued = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<bool> cancelled{false};
    std::atomic<bool> connected{false};
    std::atomic<uint16_t> maxDatagram{0};

private:
    std::mutex mutex;
    std::deque<std::string> messages;
    std::deque<VoicePacket> voice;
    unsigned deliveredVoice = 0;
    unsigned lostVoice = 0;
    std::optional<int> estimatedVoiceLoss;
    std::uint64_t droppedVoice = 0;
    std::optional<LinkQuality> quality;

    struct ScreenPacket {
        std::string viewer;
        std::string bytes;
        std::chrono::steady_clock::time_point expires;
    };

    std::deque<ScreenPacket> screen;
};

inline constexpr std::size_t maxChatMessageBytes = 4096;
inline constexpr std::size_t maxRingFrameBytes = maxChatMessageBytes + 112;
inline constexpr std::size_t maxVoicePacketBytes = 512;
using ReceiveMessage = std::function<void(int, std::string_view)>;
using ReceiveScreen = std::function<void(int, std::string)>;

/// @brief Runs one authenticated QUIC edge of the room ring.
int runMeshPeer(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint, PunchLink& punch,
                ChatConsole& console, int peer, MeshChannel& channel, const ReceiveMessage& receive,
                const ReceiveMessage& receiveVoice, const ReceiveScreen& receiveScreen,
                const std::function<void(bool connectionChanged)>& stateChanged,
                std::string_view ownThumbprint = {});

} // namespace pearsonal::quic
