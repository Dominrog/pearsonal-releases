#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pearsonal::quic {

// Dedicated audio worker so window capture and JPEG encoding cannot stall the sound device.
class ScreenAudio {
public:
    using Send = std::function<bool(int, const std::string&)>;
    explicit ScreenAudio(Send send);
    ~ScreenAudio();
    /// @brief Starts the worker for capture and playback of stream audio.
    void start();
    /// @brief Stops the stream audio worker and releases its devices.
    void stop();
    /// @brief Updates audio routes, playback device, session, and volume.
    void update(std::uint32_t process, bool include, std::vector<std::pair<int, std::string>> routes,
                std::string viewerSession, std::string output, int volumeDb);
    /// @brief Queues received Opus audio for the selected stream session.
    void receive(std::string session, std::uint64_t sequence, std::string opus);

    /// @brief Reports whether stream audio capture currently needs a retry.
    bool captureFailed() const {
        return failed;
    }

private:
    /// @brief Processes stream audio capture, decoding, and playback.
    void run();

    struct Packet {
        std::uint64_t sequence;
        std::string opus;
    };

    struct Config {
        std::uint32_t process = 0;
        bool include = false;
        std::vector<std::pair<int, std::string>> routes;
        std::string viewerSession;
        std::string output;
        int volumeDb = 0;
    };

    const Send send;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    Config config;
    std::deque<Packet> pending;
    bool stopped = true;
    std::atomic<bool> failed{false};
};

} // namespace pearsonal::quic
