#pragma once

#include <cstdint>
#include <string_view>

struct QUIC_API_TABLE;

namespace pearsonal {
class ChatWindow;
}

namespace pearsonal::quic {

inline constexpr std::uint16_t chatPort = 15433;
inline constexpr std::uint16_t discoveryPort = 15434;
inline constexpr int advertisementUnavailable = 2;

enum class ChatRole { Listen, Connect };
class PunchLink;

/// @brief Runs a single direct QUIC chat in listen or connect mode.
int runChat(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint, const char* address,
            bool advertise = false, PunchLink* punch = nullptr, ChatWindow* window = nullptr);
/// @brief Punches a UDP path to a supplied peer before starting chat.
int runPunchChat(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint,
                 const char* peerAddress, std::string_view peerPort, std::string_view localPort,
                 ChatWindow* window = nullptr);
/// @brief Prompts for a peer endpoint and starts a punched connection.
int runInteractivePunch(const QUIC_API_TABLE& api, std::string_view localPort = {},
                        ChatWindow* window = nullptr);
/// @brief Runs the lobby and starts a room or direct call from each request.
int runRoomChat(const QUIC_API_TABLE& api, ChatWindow& window);

} // namespace pearsonal::quic
