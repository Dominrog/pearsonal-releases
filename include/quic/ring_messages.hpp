#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pearsonal::quic {

struct RingMessage {
    int user;
    std::string_view origin;
    std::uint64_t sequence;
    std::string_view text;
    std::string_view channel;
};

struct RingProfile {
    int user;
    std::string_view origin;
    std::string_view name;
};

struct RingPresence {
    RingProfile profile;
    std::uint64_t sequence;
    std::optional<bool> microphoneMuted;
    std::optional<bool> inactive;
    std::string_view activity;
    std::optional<bool> pushToTalkHeld;
};

struct RingLiveness {
    RingProfile profile;
    std::uint64_t sequence;
    bool leaving;
};

inline constexpr int maxUsernameCharacters = 30;

/// @brief Checks the UTF-8 length and rejects hidden-only or unsafe display names.
bool validUsername(std::string_view name);
/// @brief Creates a random identifier for this room session.
std::string makeMessageOrigin();
/// @brief Checks the hexadecimal format of a room session identifier.
bool validOrigin(std::string_view origin);
/// @brief Validates a ring chat frame and extracts its sender, channel, and body.
std::optional<RingMessage> parseRingMessage(std::string_view packet);
/// @brief Validates a peer profile and extracts its display name.
std::optional<RingProfile> parseRingProfile(std::string_view packet);
/// @brief Decodes a presence update and its optional activity fields.
std::optional<RingPresence> parseRingPresence(std::string_view packet);
/// @brief Validates a peer heartbeat or graceful departure announcement.
std::optional<RingLiveness> parseRingLiveness(std::string_view packet);
/// @brief Accepts a valid session start timestamp within the allowed clock tolerance.
std::optional<std::int64_t> parseRoomStart(std::string_view packet, std::int64_t nowMs);

class RingHistory {
public:
    /// @brief Records a sequence number and rejects duplicates from the same origin.
    bool accept(std::string_view origin, std::uint64_t sequence);

private:
    // Merge consecutive sequence numbers so a long conversation does not need one entry per message.
    std::unordered_map<std::string, std::map<std::uint64_t, std::uint64_t>> origins;
};

} // namespace pearsonal::quic
