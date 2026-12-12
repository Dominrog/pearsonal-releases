#include "quic/punch_link.hpp"
#include "quic/lan.hpp"
#include "quic/stun.hpp"

#include <mswsock.h>
#include <ws2tcpip.h>

#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>

namespace pearsonal::quic {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto probeInterval = std::chrono::milliseconds(250);
constexpr auto punchTimeout = std::chrono::seconds(45);
constexpr auto roomPunchTimeout = std::chrono::seconds(60);
// Keep the probe recognizable by older clients.
constexpr std::string_view probe = "p2pchat/punch/1";

bool parsePort(std::string_view text, std::uint16_t& port) {
    if (text.empty()) {
        return false;
    }
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, port);
    return result.ec == std::errc{} && result.ptr == end && port != 0;
}

sockaddr_in ipv4Address(ULONG ip, std::uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(ip);
    address.sin_port = htons(port);
    return address;
}

std::optional<sockaddr_in> peerEndpoint(const char* host, std::uint16_t port) {
    auto peer = ipv4Address(INADDR_ANY, port);
    if (InetPtonA(AF_INET, host, &peer.sin_addr) != 1) {
        return std::nullopt;
    }
    const auto ip = ntohl(peer.sin_addr.s_addr);
    if (ip == INADDR_ANY || ip >= 0xe0000000) {
        return std::nullopt;
    }
    return peer;
}

std::string addressText(const sockaddr_in& endpoint) {
    std::array<char, INET_ADDRSTRLEN> address{};
    InetNtopA(AF_INET, &endpoint.sin_addr, address.data(), address.size());
    return address.data();
}

/// @brief Binds a UDP socket for one address family and local port.
bool bindSocket(SOCKET socket, const sockaddr* address, int size) {
    const BOOL exclusive = TRUE;
    u_long nonBlocking = 1;
    return setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                      sizeof(exclusive)) == 0 &&
           bind(socket, address, size) == 0 && ioctlsocket(socket, FIONBIO, &nonBlocking) == 0;
}

/// @brief Binds a UDP socket for one address family and local port.
bool bindSocket(SOCKET socket, const sockaddr_in& address) {
    return bindSocket(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
}

/// @brief Disables Winsock errors triggered by unreachable UDP destinations.
void ignoreUnreachable(SOCKET socket) {
    // The remote port can return ICMP errors while the other program is starting.
    BOOL reportUnreachable = FALSE;
    DWORD returned = 0;
    WSAIoctl(socket, SIO_UDP_CONNRESET, &reportUnreachable, sizeof(reportUnreachable), nullptr, 0, &returned,
             nullptr, nullptr);
}

void sendProbe(SOCKET socket) {
    send(socket, probe.data(), static_cast<int>(probe.size()), 0);
}

bool isProbe(const char* data, int length) {
    return length == static_cast<int>(probe.size()) && std::string_view(data, probe.size()) == probe;
}

bool isRoomProbe(std::string_view packet, std::string_view key) {
    return !key.empty() && packet.size() == key.size() + 1 && packet.substr(1) == key &&
           (packet.front() == '?' || packet.front() == '!' || packet.front() == '+');
}

/// @brief Sends a probe tagged with the current room pairing key.
void sendRoomProbe(SOCKET socket, const RoomEndpoint& target, const std::string& packet) {
    if (socket != INVALID_SOCKET) {
        sendto(socket, packet.data(), static_cast<int>(packet.size()), 0, target.address(), target.size());
    }
}

} // namespace

PunchLink::~PunchLink() {
    stop = true;
    if (worker.joinable()) {
        worker.join();
    }
}

bool PunchLink::openLocal(std::uint16_t localPort) {
    if (outer.handle == INVALID_SOCKET || !bindSocket(outer.handle, ipv4Address(INADDR_ANY, localPort))) {
        std::cerr << "UDP-Port " << localPort << " could not be opened for hole punching ("
                  << WSAGetLastError() << ").\n";
        return false;
    }
    ignoreUnreachable(outer.handle);

    auto loopback = ipv4Address(INADDR_LOOPBACK, 0);
    int size = sizeof(loopback);
    if (inner.handle == INVALID_SOCKET || !bindSocket(inner.handle, loopback) ||
        getsockname(inner.handle, reinterpret_cast<sockaddr*>(&loopback), &size) != 0) {
        std::cerr << "Could not open the local QUIC UDP socket (" << WSAGetLastError() << ").\n";
        return false;
    }
    localBridgePort = ntohs(loopback.sin_port);
    return true;
}

std::optional<sockaddr_in6> PunchLink::openIpv6(std::uint16_t localPort) {
    // UDP connect selects a source address without sending a packet.
    UdpSocket route(AF_INET6);
    sockaddr_in6 destination{};
    destination.sin6_family = AF_INET6;
    destination.sin6_port = htons(53);
    if (route.handle == INVALID_SOCKET ||
        InetPtonA(AF_INET6, "2606:4700:4700::1111", &destination.sin6_addr) != 1 ||
        connect(route.handle, reinterpret_cast<const sockaddr*>(&destination), sizeof(destination)) != 0) {
        return std::nullopt;
    }
    sockaddr_in6 local{};
    int size = sizeof(local);
    if (getsockname(route.handle, reinterpret_cast<sockaddr*>(&local), &size) != 0 ||
        (local.sin6_addr.s6_addr[0] & 0xE0) != 0x20) {
        return std::nullopt;
    }

    sockaddr_in6 bound{};
    bound.sin6_family = AF_INET6;
    if (!ipv6) {
        auto socket = std::make_unique<UdpSocket>(AF_INET6);
        bound.sin6_port = htons(localPort);
        if (socket->handle == INVALID_SOCKET ||
            !bindSocket(socket->handle, reinterpret_cast<const sockaddr*>(&bound), sizeof(bound))) {
            return std::nullopt;
        }
        ignoreUnreachable(socket->handle);
        ipv6 = std::move(socket);
    }
    if (getsockname(ipv6->handle, reinterpret_cast<sockaddr*>(&bound), &size) != 0)
        return std::nullopt;
    local.sin6_port = bound.sin6_port;
    return local;
}

bool PunchLink::setPeer(const sockaddr_in& peer) {
    if (connect(outer.handle, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == 0) {
        return true;
    }
    std::cerr << "Could not set the UDP destination (" << WSAGetLastError() << ").\n";
    return false;
}

bool PunchLink::punch(ChatRole role) {
    const auto deadline = Clock::now() + punchTimeout;
    auto nextProbe = Clock::now();
    std::array<char, 2048> packet;
    for (auto now = Clock::now(); now < deadline; now = Clock::now()) {
        if (now >= nextProbe) {
            sendProbe(outer.handle);
            nextProbe = now + probeInterval;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(outer.handle, &readable);
        timeval interval{0, 100000};
        const auto ready = select(0, &readable, nullptr, nullptr, &interval);
        if (ready == SOCKET_ERROR) {
            std::cerr << "UDP probe failed (" << WSAGetLastError() << ").\n";
            return false;
        }
        if (ready > 0) {
            const auto length = recv(outer.handle, packet.data(), static_cast<int>(packet.size()), 0);
            if (isProbe(packet.data(), length)) {
                sendProbe(outer.handle);
                worker = std::thread(&PunchLink::forward, this, role);
                return true;
            }
        }
    }
    std::cerr
        << "No UDP probe arrived within 45 seconds. Check both external ports and try again at roughly the same time.\n";
    return false;
}

bool PunchLink::punchRoom(ChatRole role, const std::vector<RoomEndpoint>& candidates, std::string_view key,
                          const std::atomic<bool>& peerLeft, std::string_view prelude) {
    roomKey = key;
    const auto probePacket = '?' + roomKey;
    const auto replyPacket = '!' + roomKey;
    const auto confirmPacket = '+' + roomKey;
    const bool listening = role == ChatRole::Listen;
    const auto deadline = Clock::now() + roomPunchTimeout;
    auto nextProbe = Clock::now();
    std::array<char, 2048> packet;
    const auto ipv6Socket = ipv6 ? ipv6->handle : INVALID_SOCKET;
    const SOCKET sockets[]{ipv6Socket, outer.handle};
    for (auto now = Clock::now(); now < deadline && !peerLeft; now = Clock::now()) {
        if (now >= nextProbe) {
            for (const auto& candidate : candidates) {
                const auto socket = candidate.storage.ss_family == AF_INET6 ? ipv6Socket : outer.handle;
                if (!prelude.empty() && socket != INVALID_SOCKET) {
                    sendto(socket, prelude.data(), static_cast<int>(prelude.size()), 0, candidate.address(),
                           candidate.size());
                }
                sendRoomProbe(socket, candidate, probePacket);
            }
            nextProbe = now + probeInterval;
        }
        fd_set readable;
        FD_ZERO(&readable);
        for (const auto socket : sockets) {
            if (socket != INVALID_SOCKET)
                FD_SET(socket, &readable);
        }
        timeval interval{0, 100000};
        const auto ready = select(0, &readable, nullptr, nullptr, &interval);
        if (ready == SOCKET_ERROR) {
            return false;
        }
        if (ready == 0) {
            continue;
        }

        for (const auto socket : sockets) {
            if (socket == INVALID_SOCKET || !FD_ISSET(socket, &readable))
                continue;
            RoomEndpoint source;
            int sourceSize = sizeof(source.storage);
            const auto size = recvfrom(socket, packet.data(), static_cast<int>(packet.size()), 0,
                                       reinterpret_cast<sockaddr*>(&source.storage), &sourceSize);
            if (size <= 0 || !isRoomProbe(std::string_view(packet.data(), size), roomKey))
                continue;
            // A NAT can choose a different source port for this peer than for the STUN server.
            if (packet[0] == '?') {
                sendRoomProbe(socket, source, listening ? replyPacket : probePacket);
            }
            if ((listening && packet[0] == '+') || (!listening && packet[0] == '!')) {
                if (connect(socket, source.address(), source.size()) != 0)
                    continue;
                if (!listening)
                    send(socket, confirmPacket.data(), static_cast<int>(confirmPacket.size()), 0);
                roomRelay = socket;
                worker = std::thread(&PunchLink::forward, this, role);
                return true;
            }
        }
    }

    return false;
}

void PunchLink::resetRoom() {
    if (worker.joinable()) {
        stop = true;
        worker.join();
        sockaddr_storage disconnected{};
        connect(roomRelay, reinterpret_cast<const sockaddr*>(&disconnected),
                usesIpv6() ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
    }
    roomRelay = INVALID_SOCKET;
    roomKey.clear();
    quicPort = 0;
    quicConnected = false;
    stop = false;
}

void PunchLink::forward(ChatRole role) {
    // The outer socket owns the NAT mapping for both probes and all QUIC datagrams.
    auto nextProbe = Clock::now();
    const auto confirmPacket = '+' + roomKey;
    const auto networkSocket = roomRelay == INVALID_SOCKET ? outer.handle : roomRelay;
    std::array<char, 2048> packet;
    while (!stop) {
        if (!quicConnected && Clock::now() >= nextProbe) {
            if (roomKey.empty()) {
                sendProbe(networkSocket);
            } else if (role == ChatRole::Connect) {
                send(networkSocket, confirmPacket.data(), static_cast<int>(confirmPacket.size()), 0);
            }
            nextProbe = Clock::now() + probeInterval;
        }
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(networkSocket, &readable);
        FD_SET(inner.handle, &readable);
        timeval interval{0, 100000};
        const auto ready = select(0, &readable, nullptr, nullptr, &interval);
        if (ready == SOCKET_ERROR) {
            std::cerr << "QUIC UDP forwarding failed (" << WSAGetLastError() << ").\n";
            return;
        }
        if (ready == 0) {
            continue;
        }
        if (FD_ISSET(inner.handle, &readable)) {
            sockaddr_in source{};
            int sourceSize = sizeof(source);
            const auto length = recvfrom(inner.handle, packet.data(), static_cast<int>(packet.size()), 0,
                                         reinterpret_cast<sockaddr*>(&source), &sourceSize);
            if (length > 0 && source.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
                const auto sourcePort = ntohs(source.sin_port);
                if (role == ChatRole::Connect && quicPort == 0) {
                    quicPort = sourcePort;
                }
                if (quicPort == sourcePort) {
                    send(networkSocket, packet.data(), length, 0);
                }
            }
        }
        if (FD_ISSET(networkSocket, &readable)) {
            const auto length = recv(networkSocket, packet.data(), static_cast<int>(packet.size()), 0);
            const auto port = quicPort.load();
            if (length > 0 && port != 0 && !isProbe(packet.data(), length) &&
                !isRoomProbe(std::string_view(packet.data(), length), roomKey)) {
                const auto destination = ipv4Address(INADDR_LOOPBACK, port);
                sendto(inner.handle, packet.data(), length, 0,
                       reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
            }
        }
    }
}

int runPreparedPunch(const QUIC_API_TABLE& api, PunchLink& link, ChatRole role, std::string_view thumbprint,
                     const sockaddr_in& peer, std::uint16_t localPort, ChatWindow* window) {
    if (!link.setPeer(peer)) {
        return 1;
    }
    std::cout << "Hole punching from UDP port " << localPort << " to " << addressText(peer) << ':'
              << ntohs(peer.sin_port) << " (45 seconds)." << std::endl;
    if (!link.punch(role)) {
        return 1;
    }
    std::cout << "Received a UDP probe from the other peer. Starting QUIC." << std::endl;
    return runChat(api, role, thumbprint, "127.0.0.1", false, &link, window);
}

namespace {

class StunKeepAlive {
public:
    explicit StunKeepAlive(const StunClient& stun)
        : worker([this, &stun] {
              std::unique_lock lock(mutex);
              // Keep the advertised mapping alive while the users exchange their addresses.
              while (!wake.wait_for(lock, std::chrono::seconds(15), [this] { return done; })) {
                  lock.unlock();
                  stun.mappedAddress();
                  lock.lock();
              }
          }) {}

    ~StunKeepAlive() {
        {
            const std::lock_guard lock(mutex);
            done = true;
        }
        wake.notify_one();
        worker.join();
    }

private:
    std::mutex mutex;
    std::condition_variable wake;
    bool done = false;
    std::thread worker;
};

bool readInput(const char* label, std::string& value) {
    std::cout << label << std::flush;
    if (!std::getline(std::cin, value)) {
        return false;
    }
    const auto first = value.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
        value.clear();
    } else {
        value.erase(value.find_last_not_of(" \t\r") + 1);
        value.erase(0, first);
    }
    return true;
}

struct PeerInput {
    sockaddr_in endpoint{};
    std::string listenerThumbprint;
};

/// @brief Reads and validates the endpoint supplied for manual hole punching.
std::optional<PeerInput> readPeer(const StunClient& stun) {
    const StunKeepAlive keepAlive(stun);
    std::string host;
    std::optional<sockaddr_in> endpoint;
    while (readInput("Other peer's public IPv4 address: ", host)) {
        endpoint = peerEndpoint(host.c_str(), 0);
        if (endpoint) {
            break;
        }
        std::cerr << "Enter a valid IPv4 address.\n";
    }
    if (!endpoint) {
        return std::nullopt;
    }

    PeerInput result{*endpoint, {}};
    std::string portText;
    std::uint16_t port = 0;
    while (readInput("Other peer's external UDP port: ", portText)) {
        if (parsePort(portText, port)) {
            break;
        }
        port = 0;
        std::cerr << "Enter a UDP port between 1 and 65535.\n";
    }
    if (!port) {
        return std::nullopt;
    }
    result.endpoint.sin_port = htons(port);

    while (readInput("Listener's fingerprint (leave blank to listen instead): ", result.listenerThumbprint)) {
        if (result.listenerThumbprint.empty() || isCertificateThumbprint(result.listenerThumbprint)) {
            return result;
        }
        std::cerr << "The certificate fingerprint must have 40 hexadecimal characters.\n";
    }
    return std::nullopt;
}

} // namespace

int runPunchChat(const QUIC_API_TABLE& api, ChatRole role, std::string_view thumbprint,
                 const char* peerAddress, std::string_view peerPort, std::string_view localPort,
                 ChatWindow* window) {
    auto bindPort = chatPort;
    std::uint16_t targetPort = 0;
    if (!parsePort(peerPort, targetPort) || (!localPort.empty() && !parsePort(localPort, bindPort))) {
        std::cerr << "UDP ports must be between 1 and 65535.\n";
        return 1;
    }
    const auto peer = peerEndpoint(peerAddress, targetPort);
    if (!peer) {
        std::cerr << "Enter the other peer's valid IPv4 address for hole punching.\n";
        return 1;
    }

    std::string localThumbprint;
    if (role == ChatRole::Listen) {
        localThumbprint = getOrCreateChatThumbprint();
        if (localThumbprint.empty()) {
            return 1;
        }
        thumbprint = localThumbprint;
        std::cout << "Your fingerprint: " << thumbprint << '\n';
    } else if (!isCertificateThumbprint(thumbprint)) {
        std::cerr << "The certificate fingerprint must have 40 hexadecimal characters.\n";
        return 1;
    }

    PunchLink link;
    if (!link.openLocal(bindPort)) {
        return 1;
    }
    return runPreparedPunch(api, link, role, thumbprint, *peer, bindPort, window);
}

int runInteractivePunch(const QUIC_API_TABLE& api, std::string_view localPort, ChatWindow* window) {
    auto bindPort = chatPort;
    if (!localPort.empty() && !parsePort(localPort, bindPort)) {
        std::cerr << "The local UDP port must be between 1 and 65535.\n";
        return 1;
    }

    PunchLink link;
    if (!link.openLocal(bindPort)) {
        return 1;
    }
    std::cout << "Finding your public IPv4 address and external UDP port using Cloudflare STUN..."
              << std::endl;
    const StunClient stun(link.udpSocket());
    auto ownEndpoint = stun.mappedAddress();
    if (!ownEndpoint) {
        std::cerr
            << "Cloudflare STUN did not return an IPv4 UDP address. Use --help for manual connection options.\n";
        return 1;
    }
    const auto ownThumbprint = getOrCreateChatThumbprint();
    if (ownThumbprint.empty()) {
        return 1;
    }

    for (;;) {
        std::cout << "Your public IPv4 address: " << addressText(*ownEndpoint) << '\n'
                  << "Your external UDP port: " << ntohs(ownEndpoint->sin_port) << '\n'
                  << "Your fingerprint: " << ownThumbprint << '\n'
                  << "Exchange IPv4 addresses and UDP ports, then decide who will listen.\n";
        const auto peer = readPeer(stun);
        if (!peer) {
            return 1;
        }

        const auto refreshed = stun.mappedAddress();
        if (!refreshed) {
            std::cerr << "Could not recheck your UDP address.\n";
            return 1;
        }
        if (refreshed->sin_addr.s_addr != ownEndpoint->sin_addr.s_addr ||
            refreshed->sin_port != ownEndpoint->sin_port) {
            std::cout << "Your external UDP address changed. Share the updated address and port.\n";
            ownEndpoint = refreshed;
            continue;
        }

        const bool listening = peer->listenerThumbprint.empty();
        const auto role = listening ? ChatRole::Listen : ChatRole::Connect;
        const auto& thumbprint = listening ? ownThumbprint : peer->listenerThumbprint;
        return runPreparedPunch(api, link, role, thumbprint, peer->endpoint, bindPort, window);
    }
}

} // namespace pearsonal::quic
