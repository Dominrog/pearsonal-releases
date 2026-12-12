#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace pearsonal::quic {

class RoomIdentity {
public:
    explicit RoomIdentity(std::string_view code);
    ~RoomIdentity();
    RoomIdentity(const RoomIdentity&) = delete;
    RoomIdentity& operator=(const RoomIdentity&) = delete;

    /// @brief Returns the persistent local identity used when rejoining the room.
    std::string_view key() const {
        return secret;
    }

private:
    HANDLE slot = INVALID_HANDLE_VALUE;
    std::string secret;
};

} // namespace pearsonal::quic
