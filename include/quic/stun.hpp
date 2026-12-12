#pragma once

#include <winsock2.h>

#include <optional>
#include <vector>

namespace pearsonal::quic {

class StunClient {
public:
    explicit StunClient(SOCKET socket, const char* host = "stun.cloudflare.com", const char* port = "3478");
    /// @brief Uses STUN to discover the public address and port of the bound socket.
    std::optional<sockaddr_in> mappedAddress() const;
    /// @brief Returns the local address and port of the bound socket.
    std::optional<sockaddr_in> localAddress() const;

private:
    const SOCKET socket;
    std::vector<sockaddr_in> servers;
};

} // namespace pearsonal::quic
