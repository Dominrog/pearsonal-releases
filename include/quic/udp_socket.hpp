#pragma once

#include <winsock2.h>

namespace pearsonal::quic {

struct UdpSocket {
    explicit UdpSocket(int family = AF_INET) {
        if (WSADATA data{}; WSAStartup(MAKEWORD(2, 2), &data) == 0) {
            started = true;
            handle = socket(family, SOCK_DGRAM, IPPROTO_UDP);
        }
    }

    ~UdpSocket() {
        if (handle != INVALID_SOCKET) {
            closesocket(handle);
        }
        if (started) {
            WSACleanup();
        }
    }

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    SOCKET handle = INVALID_SOCKET;

private:
    bool started = false;
};

} // namespace pearsonal::quic
