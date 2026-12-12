#include "quic/stun.hpp"
#include "quic/udp_socket.hpp"

#include <bcrypt.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>

namespace pearsonal::quic {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t headerSize = 20;
constexpr std::size_t transactionOffset = 8;
constexpr std::uint32_t magicCookie = 0x2112a442;
constexpr std::uint16_t bindingSuccess = 0x0101;
constexpr std::uint16_t xorMappedAddress = 0x0020;
using Request = std::array<std::uint8_t, headerSize>;

std::uint16_t read16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((data[0] << 8) | data[1]);
}

std::uint32_t read32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(read16(data)) << 16) | read16(data + 2);
}

/// @brief Validates a STUN response and extracts the mapped IPv4 endpoint.
std::optional<sockaddr_in> parseResponse(const std::uint8_t* data, std::size_t size, const Request& request) {
    if (size < headerSize || read16(data) != bindingSuccess || read16(data + 2) != size - headerSize ||
        read32(data + 4) != magicCookie ||
        !std::equal(request.begin() + transactionOffset, request.end(), data + transactionOffset)) {
        return std::nullopt;
    }

    for (std::size_t offset = headerSize; size - offset >= 4;) {
        const auto type = read16(data + offset);
        const std::size_t length = read16(data + offset + 2);
        const auto paddedLength = (length + 3) & ~std::size_t{3};
        offset += 4;
        if (paddedLength > size - offset) {
            break;
        }
        if (type == xorMappedAddress && length == 8 && data[offset + 1] == 1) {
            sockaddr_in mapped{};
            mapped.sin_family = AF_INET;
            mapped.sin_port = htons(read16(data + offset + 2) ^ (magicCookie >> 16));
            mapped.sin_addr.s_addr = htonl(read32(data + offset + 4) ^ magicCookie);
            if (mapped.sin_port != 0 && mapped.sin_addr.s_addr != INADDR_ANY) {
                return mapped;
            }
        }
        offset += paddedLength;
    }
    return std::nullopt;
}

/// @brief Sends a STUN binding request and waits for the matching response.
std::optional<sockaddr_in> queryServer(SOCKET socket, const sockaddr_in& server) {
    Request request{0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xa4, 0x42};
    if (BCryptGenRandom(nullptr, request.data() + transactionOffset,
                        static_cast<ULONG>(request.size() - transactionOffset),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return std::nullopt;
    }

    std::array<std::uint8_t, 1024> response;
    for (const int waitMs : {500, 1000, 2000}) {
        if (sendto(socket, reinterpret_cast<const char*>(request.data()), static_cast<int>(request.size()), 0,
                   reinterpret_cast<const sockaddr*>(&server), sizeof(server)) == SOCKET_ERROR) {
            return std::nullopt;
        }

        const auto deadline = Clock::now() + std::chrono::milliseconds(waitMs);
        for (auto now = Clock::now(); now < deadline; now = Clock::now()) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
            timeval interval{static_cast<long>(remaining / 1000), static_cast<long>(remaining % 1000 * 1000)};
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(socket, &readable);
            if (select(0, &readable, nullptr, nullptr, &interval) <= 0) {
                break;
            }
            sockaddr_in source{};
            int sourceLength = sizeof(source);
            const auto count =
                recvfrom(socket, reinterpret_cast<char*>(response.data()), static_cast<int>(response.size()),
                         0, reinterpret_cast<sockaddr*>(&source), &sourceLength);
            if (count > 0 && source.sin_addr.s_addr == server.sin_addr.s_addr &&
                source.sin_port == server.sin_port) {
                if (const auto mapped =
                        parseResponse(response.data(), static_cast<std::size_t>(count), request)) {
                    return mapped;
                }
            }
        }
    }
    return std::nullopt;
}

} // namespace

StunClient::StunClient(SOCKET socket, const char* host, const char* port) : socket(socket) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* results = nullptr;
    if (getaddrinfo(host, port, &hints, &results) == 0) {
        for (auto* address = results; address; address = address->ai_next) {
            servers.push_back(*reinterpret_cast<const sockaddr_in*>(address->ai_addr));
        }
        freeaddrinfo(results);
    }
}

std::optional<sockaddr_in> StunClient::mappedAddress() const {
    for (const auto& server : servers) {
        if (const auto mapped = queryServer(socket, server)) {
            return mapped;
        }
    }
    return std::nullopt;
}

std::optional<sockaddr_in> StunClient::localAddress() const {
    sockaddr_in bound{};
    int size = sizeof(bound);
    if (getsockname(socket, reinterpret_cast<sockaddr*>(&bound), &size) != 0 || !bound.sin_port) {
        return std::nullopt;
    }

    // Let Windows choose the outgoing interface without connecting the actual chat socket.
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(3478);
    destination.sin_addr.s_addr = htonl(0x01010101);
    if (!servers.empty())
        destination = servers.front();
    const UdpSocket route;
    sockaddr_in local{};
    size = sizeof(local);
    if (route.handle == INVALID_SOCKET ||
        connect(route.handle, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination)) != 0 ||
        getsockname(route.handle, reinterpret_cast<sockaddr*>(&local), &size) != 0) {
        return std::nullopt;
    }
    const auto ip = ntohl(local.sin_addr.s_addr);
    if ((ip >> 24) != 10 && (ip >> 20) != 0xac1 && (ip >> 16) != 0xc0a8 && (ip >> 16) != 0xa9fe) {
        return std::nullopt;
    }
    local.sin_port = bound.sin_port;
    return local;
}

} // namespace pearsonal::quic
