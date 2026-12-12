#pragma once

#include "quic/chat.hpp"
#include "quic/udp_socket.hpp"

#include <ws2tcpip.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace pearsonal::quic {

struct RoomEndpoint {
    sockaddr_storage storage{};

    /// @brief Returns the socket address in the format expected by Winsock.
    const sockaddr* address() const {
        return reinterpret_cast<const sockaddr*>(&storage);
    }

    /// @brief Returns the length of the selected socket address.
    int size() const {
        return storage.ss_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
    }
};

class PunchLink {
public:
    PunchLink() = default;
    ~PunchLink();

    /// @brief Binds the IPv4 socket that owns the public UDP mapping.
    bool openLocal(std::uint16_t localPort);
    /// @brief Stores an endpoint for interactive hole punching.
    bool setPeer(const sockaddr_in& peer);
    /// @brief Probes the selected peer to open a direct UDP path.
    bool punch(ChatRole role);
    /// @brief Creates the IPv6 socket used for direct connection candidates.
    std::optional<sockaddr_in6> openIpv6(std::uint16_t localPort = 0);
    /// @brief Tests the room's UDP candidates and selects a working path.
    bool punchRoom(ChatRole role, const std::vector<RoomEndpoint>& candidates, std::string_view key,
                   const std::atomic<bool>& peerLeft, std::string_view prelude = {});
    /// @brief Clears the previous route while keeping the punch sockets available.
    void resetRoom();

    /// @brief Reports whether the selected room route uses IPv6.
    bool usesIpv6() const {
        return ipv6 && roomRelay == ipv6->handle;
    }

    /// @brief Returns the IPv4 socket used for probes and STUN.
    SOCKET udpSocket() const {
        return outer.handle;
    }

    /// @brief Returns the IPv6 socket used for probes when available.
    SOCKET udpIpv6Socket() const {
        return ipv6 ? ipv6->handle : INVALID_SOCKET;
    }

    /// @brief Returns the loopback UDP port used to bridge MsQuic to the selected path.
    std::uint16_t bridgePort() const {
        return localBridgePort;
    }

    /// @brief Sets the local MsQuic listener port for bridge forwarding.
    void setListenerPort(std::uint16_t port) {
        quicPort = port;
    }

    /// @brief Stops handshake probes once QUIC is established.
    void markConnected() {
        quicConnected = true;
    }

private:
    /// @brief Bridges UDP packets between MsQuic and the selected peer.
    void forward(ChatRole role);

    UdpSocket outer;
    UdpSocket inner;
    std::unique_ptr<UdpSocket> ipv6;
    SOCKET roomRelay = INVALID_SOCKET;
    std::uint16_t localBridgePort = 0;
    std::atomic<std::uint16_t> quicPort{0};
    std::atomic<bool> quicConnected{false};
    std::atomic<bool> stop{false};
    std::string roomKey;
    std::thread worker;
};

/// @brief Starts chat on a UDP path that has already been prepared.
int runPreparedPunch(const QUIC_API_TABLE& api, PunchLink& link, ChatRole role, std::string_view thumbprint,
                     const sockaddr_in& peer, std::uint16_t localPort, ChatWindow* window = nullptr);

} // namespace pearsonal::quic
