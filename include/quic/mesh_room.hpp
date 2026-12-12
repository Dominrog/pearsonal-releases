#pragma once

#include "quic/chat.hpp"

#include <string>

namespace pearsonal::quic {

struct DirectContact;
class Tracker;
enum class DirectRoomResult { Ended, UdpUnavailable, QuicFailed, ReconnectFailed };
/// @brief Runs a room using the relay-free ring advertised by the tracker.
int runMeshRoom(const QUIC_API_TABLE& api, const Tracker& tracker, const std::wstring& path,
                const std::string& roomKey, const std::string& token, int localUser,
                const std::string& fingerprint, const std::string& username, ChatWindow& window);
/// @brief Runs a tracker-free chat starting with an accepted contact connection.
DirectRoomResult runDirectRoom(const QUIC_API_TABLE& api, const DirectContact& contact,
                               const std::string& username, ChatWindow& window);

} // namespace pearsonal::quic
