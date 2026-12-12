#pragma once

#include "voice/voice_ring.hpp"

#include <condition_variable>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace pearsonal {
class ChatWindow;
struct AppSettings;
}

namespace pearsonal::quic {

/// @brief Decodes a supported soundboard file to mono PCM.
std::vector<std::int16_t> loadSoundboardClip(const std::wstring& path);

/// @brief Runs local microphone monitoring with live input and processed levels.
class MicrophoneTest {
public:
    enum class State { Idle, Starting, Listening, Unavailable, OutputUnavailable };
    enum class InputMode { Standard, Direct, Fallback };

    struct Reading {
        State state = State::Idle;
        float inputDb = -60.0f;
        float processedDb = -60.0f;
        bool clipping = false;
        InputMode inputMode = InputMode::Standard;
    };

    ~MicrophoneTest();
    /// @brief Starts local monitoring with the supplied audio settings.
    void start(const AppSettings& settings);
    /// @brief Applies new test settings and reopens the input when required.
    void update(const AppSettings& settings);
    /// @brief Stops microphone monitoring and clears its readings.
    void stop();
    /// @brief Returns the current monitoring state, levels, and capture mode.
    Reading reading() const;

private:
    /// @brief Captures, processes, and plays microphone audio for the local test.
    void run();

    mutable std::mutex mutex;
    std::condition_variable wake;
    std::shared_ptr<const AppSettings> request;
    Reading current;
    std::size_t revision = 0;
    bool closing = false;
    std::thread worker;
};

/// @brief Captures, encodes, and plays voice for one room session.
class VoiceChat {
public:
    VoiceChat(ChatWindow& controls, const std::string& localOrigin)
        : controls(controls), localOrigin(localOrigin) {}

    /// @brief Enables or suspends the voice transport for the room.
    void setConnected(bool enabled);

    /// @brief Publishes the loss estimate used by the outgoing Opus encoder.
    void setPacketLossEstimate(std::optional<int> percent) {
        packetLossEstimate = percent.value_or(-1);
    }

    /// @brief Changes the room microphone mute state.
    void setMuted(bool enabled) {
        muted = enabled;
    }

    using SendAudio = std::function<void(std::string_view, bool)>;
    using SendTalkState = std::function<void(bool)>;
    /// @brief Checks whether the room can currently send voice or soundboard audio.
    bool canTransmit(bool soundboard) const;
    /// @brief Loads and schedules a soundboard clip for playback.
    bool playSound(const std::wstring& path, int gainDb);
    /// @brief Queues a received audio frame for the appropriate speaker.
    void receive(const VoiceFrame& frame);
    /// @brief Runs room voice capture and playback until the room stops.
    void run(HANDLE stop, const SendAudio& send, const std::function<void(std::string_view)>& status,
             const SendTalkState& sendTalkState);

private:
    using Clock = std::chrono::steady_clock;

    struct ReceivedFrame {
        std::string origin;
        std::uint64_t sequence;
        std::string payload;
        Clock::time_point arrival;
        bool soundboard;
    };

    /// @brief Runs microphone capture, Opus encoding, speaker mixing, and playback.
    void runAudio(HANDLE stop, const SendAudio& send, const std::function<void(std::string_view)>& status,
                  const SendTalkState& sendTalkState);
    /// @brief Drains received voice frames for the audio worker.
    std::deque<ReceivedFrame> takeReceived();
    /// @brief Checks whether the room can currently send voice or soundboard audio.
    bool canTransmit(const AppSettings& settings) const;

    ChatWindow& controls;
    const std::string localOrigin;
    std::atomic<bool> connected{false};
    std::atomic<int> packetLossEstimate{-1};
    std::atomic<std::uint64_t> transportRevision{0};
    std::atomic<bool> muted{false};
    std::mutex mutex;
    std::deque<ReceivedFrame> received;
    std::vector<std::int16_t> pendingSound;
};

} // namespace pearsonal::quic
