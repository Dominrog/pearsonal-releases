#include "quic/chat.hpp"
#include "quic/lan.hpp"

#define NOMINMAX
#include "quic/udp_socket.hpp"
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <ncrypt.h>
#include <objbase.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace pearsonal::quic {
namespace {

// LAN discovery and existing certificates must remain compatible with older builds.
constexpr std::string_view discoveryTag = "p2pchat/discover/1";
constexpr size_t thumbprintLength = 40;
constexpr wchar_t certificateSubject[] = L"CN=p2pChat Local Peer";
using Probe = std::array<char, discoveryTag.size() + 16>;
using Reply = std::array<char, Probe{}.size() + thumbprintLength>;

bool waitForPacket(SOCKET socket, std::chrono::milliseconds timeout) {
    fd_set input;
    FD_ZERO(&input);
    FD_SET(socket, &input);
    timeval wait{static_cast<long>(timeout.count() / 1000), static_cast<long>(timeout.count() % 1000 * 1000)};
    return select(0, &input, nullptr, nullptr, &wait) > 0;
}

void sendProbe(SOCKET socket, const Probe& probe, uint32_t ipv4) {
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(discoveryPort);
    destination.sin_addr.s_addr = ipv4;
    sendto(socket, probe.data(), static_cast<int>(probe.size()), 0,
           reinterpret_cast<const sockaddr*>(&destination), sizeof(destination));
}

/// @brief Collects broadcast addresses for eligible local interfaces.
std::vector<uint32_t> broadcastTargets() {
    std::vector<uint32_t> targets{htonl(INADDR_LOOPBACK), INADDR_BROADCAST};
    // Send to each subnet explicitly so a VPN does not pick the sole broadcast route.
    ULONG size = 15000;
    std::vector<unsigned char> storage(size);
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    auto status = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    if (status == ERROR_BUFFER_OVERFLOW) {
        storage.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        status = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    }
    if (status != NO_ERROR) {
        return targets;
    }
    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
            continue;
        }
        for (auto* address = adapter->FirstUnicastAddress; address; address = address->Next) {
            if (address->Address.lpSockaddr->sa_family != AF_INET || address->OnLinkPrefixLength >= 31) {
                continue;
            }
            const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(address->Address.lpSockaddr);
            const auto hostMask = UINT32_MAX >> address->OnLinkPrefixLength;
            targets.push_back(htonl(ntohl(ipv4->sin_addr.s_addr) | hostMask));
        }
    }
    return targets;
}

struct DiscoveryResult {
    std::optional<std::string> address;
    bool sawPeer = false;
};

/// @brief Probes the LAN and filters responders by fingerprint when requested.
DiscoveryResult findPeer(std::string_view expectedThumbprint = {}) {
    const UdpSocket socket;
    const BOOL enable = TRUE;
    Probe probe{};
    std::copy(discoveryTag.begin(), discoveryTag.end(), probe.begin());
    if (socket.handle == INVALID_SOCKET ||
        setsockopt(socket.handle, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&enable),
                   sizeof(enable)) != 0 ||
        BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(probe.data() + discoveryTag.size()),
                        static_cast<ULONG>(probe.size() - discoveryTag.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }

    DiscoveryResult result;
    const auto targets = broadcastTargets();
    const auto start = std::chrono::steady_clock::now();
    const auto deadline =
        start + std::chrono::milliseconds(600 + 4 * static_cast<unsigned char>(probe.back()));
    auto nextProbe = start;
    for (auto now = start; now < deadline; now = std::chrono::steady_clock::now()) {
        if (now >= nextProbe) {
            for (const auto target : targets) {
                sendProbe(socket.handle, probe, target);
            }
            nextProbe = now + std::chrono::milliseconds(200);
        }
        const auto remaining =
            std::chrono::ceil<std::chrono::milliseconds>(std::min(nextProbe, deadline) - now);
        if (!waitForPacket(socket.handle, remaining)) {
            continue;
        }
        Reply reply{};
        sockaddr_in from{};
        int fromSize = sizeof(from);
        const auto size = recvfrom(socket.handle, reply.data(), static_cast<int>(reply.size()), 0,
                                   reinterpret_cast<sockaddr*>(&from), &fromSize);
        if (size == reply.size() && from.sin_port == htons(discoveryPort) &&
            std::equal(probe.begin(), probe.end(), reply.begin())) {
            const std::string_view fingerprint(reply.data() + probe.size(), thumbprintLength);
            char address[INET_ADDRSTRLEN]{};
            if (isCertificateThumbprint(fingerprint) &&
                InetNtopA(AF_INET, &from.sin_addr, address, sizeof(address))) {
                result.sawPeer = true;
                if (expectedThumbprint.empty() ||
                    std::equal(fingerprint.begin(), fingerprint.end(), expectedThumbprint.begin(),
                               [](unsigned char actual, unsigned char expected) {
                                   return std::toupper(actual) == std::toupper(expected);
                               })) {
                    result.address = address;
                    return result;
                }
            }
        }
    }
    return result;
}

std::string certificateThumbprint(PCCERT_CONTEXT certificate) {
    std::array<BYTE, thumbprintLength / 2> hash{};
    DWORD size = static_cast<DWORD>(hash.size());
    if (!CertGetCertificateContextProperty(certificate, CERT_SHA1_HASH_PROP_ID, hash.data(), &size) ||
        size != hash.size()) {
        return {};
    }
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(thumbprintLength);
    for (const auto byte : hash) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0f]);
    }
    return result;
}

/// @brief Creates and stores a local certificate for peer authentication.
std::string createCertificate(HCERTSTORE store, CERT_NAME_BLOB& subject) {
    BYTE usageBits = CERT_DIGITAL_SIGNATURE_KEY_USAGE;
    CRYPT_BIT_BLOB usage{1, &usageBits, 0};
    LPSTR authenticationOid = const_cast<char*>(szOID_PKIX_KP_SERVER_AUTH);
    CERT_ENHKEY_USAGE authentication{1, &authenticationOid};
    std::array<BYTE, 32> usageDer{}, authenticationDer{};
    DWORD usageLength = static_cast<DWORD>(usageDer.size());
    DWORD authenticationLength = static_cast<DWORD>(authenticationDer.size());
    if (!CryptEncodeObject(X509_ASN_ENCODING, X509_KEY_USAGE, &usage, usageDer.data(), &usageLength) ||
        !CryptEncodeObject(X509_ASN_ENCODING, X509_ENHANCED_KEY_USAGE, &authentication,
                           authenticationDer.data(), &authenticationLength)) {
        return {};
    }
    CERT_EXTENSION fields[]{
        {const_cast<char*>(szOID_KEY_USAGE), TRUE, {usageLength, usageDer.data()}},
        {const_cast<char*>(szOID_ENHANCED_KEY_USAGE),
         FALSE,
         {authenticationLength, authenticationDer.data()}},
    };
    CERT_EXTENSIONS extensions{static_cast<DWORD>(std::size(fields)), fields};

    GUID id{};
    wchar_t keyName[40]{};
    NCRYPT_PROV_HANDLE provider = 0;
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, keyName, static_cast<int>(std::size(keyName))) ||
        NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) {
        return {};
    }

    NCRYPT_KEY_HANDLE key = 0;
    DWORD keyBits = 2048;
    DWORD keyUsage = NCRYPT_ALLOW_SIGNING_FLAG | NCRYPT_ALLOW_DECRYPT_FLAG;
    std::string thumbprint;
    if (NCryptCreatePersistedKey(provider, &key, NCRYPT_RSA_ALGORITHM, keyName, 0, 0) == ERROR_SUCCESS &&
        NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&keyBits), sizeof(keyBits),
                          0) == ERROR_SUCCESS &&
        NCryptSetProperty(key, NCRYPT_KEY_USAGE_PROPERTY, reinterpret_cast<PBYTE>(&keyUsage),
                          sizeof(keyUsage), 0) == ERROR_SUCCESS &&
        NCryptFinalizeKey(key, 0) == ERROR_SUCCESS) {
        CRYPT_KEY_PROV_INFO keyInfo{};
        keyInfo.pwszContainerName = keyName;
        keyInfo.pwszProvName = const_cast<wchar_t*>(MS_KEY_STORAGE_PROVIDER);
        CRYPT_ALGORITHM_IDENTIFIER signature{const_cast<char*>(szOID_RSA_SHA256RSA), {}};
        const auto certificate = CertCreateSelfSignCertificate(key, &subject, 0, &keyInfo, &signature,
                                                               nullptr, nullptr, &extensions);
        if (certificate) {
            thumbprint = certificateThumbprint(certificate);
            if (!thumbprint.empty() &&
                !CertAddCertificateContextToStore(store, certificate, CERT_STORE_ADD_NEW, nullptr)) {
                thumbprint.clear();
            }
            CertFreeCertificateContext(certificate);
        }
    }
    if (key) {
        if (thumbprint.empty()) {
            if (NCryptDeleteKey(key, 0) != ERROR_SUCCESS) {
                NCryptFreeObject(key);
            }
        } else {
            NCryptFreeObject(key);
        }
    }
    NCryptFreeObject(provider);
    return thumbprint;
}

/// @brief Finds or creates a usable Pearsonal certificate in the Windows store.
std::string localCertificate() {
    std::array<BYTE, 256> encoded{};
    DWORD length = static_cast<DWORD>(encoded.size());
    if (!CertStrToNameW(X509_ASN_ENCODING, certificateSubject, CERT_X500_NAME_STR, nullptr, encoded.data(),
                        &length, nullptr)) {
        return {};
    }
    const auto store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_CURRENT_USER, L"MY");
    if (!store) {
        return {};
    }

    CERT_NAME_BLOB subject{length, encoded.data()};
    std::string thumbprint;
    PCCERT_CONTEXT certificate = nullptr;
    while ((certificate = CertFindCertificateInStore(store, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_NAME,
                                                     &subject, certificate))) {
        DWORD keyInfoSize = 0;
        const auto info = certificate->pCertInfo;
        if (CertVerifyTimeValidity(nullptr, certificate->pCertInfo) == 0 &&
            CertFindExtension(szOID_ENHANCED_KEY_USAGE, info->cExtension, info->rgExtension) &&
            CertGetCertificateContextProperty(certificate, CERT_KEY_PROV_INFO_PROP_ID, nullptr,
                                              &keyInfoSize)) {
            thumbprint = certificateThumbprint(certificate);
            CertFreeCertificateContext(certificate);
            break;
        }
    }
    if (thumbprint.empty()) {
        thumbprint = createCertificate(store, subject);
    }
    CertCloseStore(store, 0);
    return thumbprint;
}

int askForThumbprint(const QUIC_API_TABLE& api, ChatWindow* window) {
    std::cout << "Found a waiting peer. Enter the fingerprint shown in their window:" << std::endl;
    std::string thumbprint;
    if (!std::getline(std::cin, thumbprint)) {
        return 1;
    }
    return connectLanPeer(api, thumbprint, window);
}

} // namespace

bool isCertificateThumbprint(std::string_view text) {
    return text.size() == thumbprintLength &&
           text.find_first_not_of("0123456789ABCDEFabcdef") == std::string_view::npos;
}

std::string getOrCreateChatThumbprint() {
    static std::mutex certificateMutex;
    const std::lock_guard lock(certificateMutex);
    auto thumbprint = localCertificate();
    if (thumbprint.empty()) {
        std::cerr << "Could not load or create the local Pearsonal certificate.\n";
    }
    return thumbprint;
}

struct LanAdvertisement::State {
    UdpSocket socket;
    std::atomic<bool> stop{false};
    std::thread worker;
};

LanAdvertisement::LanAdvertisement() = default;

LanAdvertisement::~LanAdvertisement() {
    stop();
}

bool LanAdvertisement::start(std::string_view thumbprint) {
    auto advertisement = std::make_unique<State>();
    const auto socket = advertisement->socket.handle;
    const BOOL exclusive = TRUE;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(discoveryPort);
    if (socket == INVALID_SOCKET ||
        setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive)) != 0 ||
        bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        std::cerr << "LAN discovery could not bind UDP port " << discoveryPort << " (" << WSAGetLastError()
                  << ").\n";
        return false;
    }

    advertisement->worker = std::thread([entry = advertisement.get(), fingerprint = std::string(thumbprint)] {
        const auto handle = entry->socket.handle;
        while (!entry->stop) {
            if (!waitForPacket(handle, std::chrono::milliseconds(100))) {
                continue;
            }
            Probe probe{};
            sockaddr_in source{};
            int sourceSize = sizeof(source);
            const auto size = recvfrom(handle, probe.data(), static_cast<int>(probe.size()), 0,
                                       reinterpret_cast<sockaddr*>(&source), &sourceSize);
            if (size == probe.size() && std::equal(discoveryTag.begin(), discoveryTag.end(), probe.begin())) {
                Reply reply{};
                std::copy(probe.begin(), probe.end(), reply.begin());
                std::copy(fingerprint.begin(), fingerprint.end(), reply.begin() + probe.size());
                sendto(handle, reply.data(), static_cast<int>(reply.size()), 0,
                       reinterpret_cast<const sockaddr*>(&source), sourceSize);
            }
        }
    });
    state = std::move(advertisement);
    return true;
}

void LanAdvertisement::stop() {
    if (state) {
        state->stop = true;
        state->worker.join();
        state.reset();
    }
}

int runLanChat(const QUIC_API_TABLE& api, bool openFirewall, ChatWindow* window) {
    std::cout << "Looking for a waiting Pearsonal peer on the LAN..." << std::endl;
    if (findPeer().sawPeer) {
        return askForThumbprint(api, window);
    }

    const auto thumbprint = getOrCreateChatThumbprint();
    if (thumbprint.empty()) {
        return 1;
    }
    if (openFirewall && !configureLanFirewall()) {
        std::cerr << "Starting the listener with the existing firewall rules.\n";
    }
    // Another peer may have started listening during certificate or firewall setup.
    if (findPeer().sawPeer) {
        return askForThumbprint(api, window);
    }

    std::cout << "No peer found. Waiting for a connection. Your fingerprint: " << thumbprint << '\n';
    const auto status = runChat(api, ChatRole::Listen, thumbprint, "0.0.0.0", true, nullptr, window);
    if (status == advertisementUnavailable) {
        if (findPeer().sawPeer) {
            return askForThumbprint(api, window);
        }
    }
    return status;
}

int connectLanPeer(const QUIC_API_TABLE& api, std::string_view thumbprint, ChatWindow* window) {
    if (!isCertificateThumbprint(thumbprint)) {
        std::cerr << "The certificate fingerprint must have 40 hexadecimal characters.\n";
        return 1;
    }
    const auto peer = findPeer(thumbprint);
    if (peer.address) {
        std::cout << "Matching peer on the LAN: " << *peer.address << ".\n";
        return runChat(api, ChatRole::Connect, thumbprint, peer.address->c_str(), false, nullptr, window);
    }
    if (peer.sawPeer) {
        std::cerr << "No waiting LAN peer advertised that fingerprint.\n";
        return 1;
    }
    // Explicit listeners from the local test mode do not advertise on the LAN.
    return runChat(api, ChatRole::Connect, thumbprint, "localhost", false, nullptr, window);
}

} // namespace pearsonal::quic
