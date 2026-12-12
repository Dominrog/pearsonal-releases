#pragma once

#include "quic/mesh_channel.hpp"

#include <bitset>
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace pearsonal::quic {

inline constexpr int voiceSampleRate = 48000;
inline constexpr int voiceFrameSamples = voiceSampleRate / 50;
inline constexpr size_t voiceHeaderBytes = 2 + 32 + sizeof(std::uint64_t);
inline constexpr size_t maxVoicePayload = maxVoicePacketBytes - voiceHeaderBytes;

struct VoiceFrame {
    std::string_view origin;
    std::uint64_t sequence;
    std::string_view payload;
    bool soundboard = false;
};

/// @brief Encodes an Opus frame with sender identity and sequence number.
std::string makeVoicePacket(std::string_view origin, std::uint64_t sequence, std::string_view opus,
                            bool soundboard = false);
/// @brief Validates and extracts the metadata and payload of a voice frame.
std::optional<VoiceFrame> parseVoicePacket(std::string_view packet);

class VoiceHistory {
public:
    /// @brief Rejects duplicate or outdated frames from the same sender.
    bool accept(std::string_view origin, std::uint64_t sequence);

private:
    using Clock = std::chrono::steady_clock;

    struct Origin {
        std::uint64_t newest = 0;
        std::bitset<256> seen;
        Clock::time_point lastAccepted{};
    };

    Clock::time_point nextCleanup{};
    std::unordered_map<std::string, Origin> origins;
};

} // namespace pearsonal::quic
