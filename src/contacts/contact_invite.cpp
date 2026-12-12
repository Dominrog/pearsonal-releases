#include "contacts/contact_invite.hpp"
#include "quic/lan.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <charconv>

namespace pearsonal {
namespace {

constexpr std::string_view ipv4Prefix = "pearsonal-contact-v1:";
constexpr std::string_view dualStackPrefix = "pearsonal-contact-v2:";

bool parsePort(std::string_view text, std::uint16_t& port) {
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, port);
    return result.ec == std::errc{} && result.ptr == end;
}

bool validIpv4(const std::string& address) {
    in_addr ip{};
    return !address.empty() && address.size() < INET_ADDRSTRLEN && address.find('\0') == std::string::npos &&
           InetPtonA(AF_INET, address.c_str(), &ip) == 1 && ip.s_addr != INADDR_ANY &&
           ntohl(ip.s_addr) < 0xe0000000;
}

bool validIpv6(const std::string& address) {
    in6_addr ip{};
    return !address.empty() && address.size() < INET6_ADDRSTRLEN && address.find('\0') == std::string::npos &&
           InetPtonA(AF_INET6, address.c_str(), &ip) == 1 && (ip.s6_addr[0] & 0xE0) == 0x20;
}

} // namespace

std::string contactInviteCode(const ContactInvite& invite) {
    const bool hasIpv6 = !invite.ipv6.empty();
    auto code = std::string(hasIpv6 ? dualStackPrefix : ipv4Prefix) + invite.fingerprint + ':' +
                invite.address + ':' + std::to_string(invite.port) + ':' + invite.token;
    if (hasIpv6)
        code += ":[" + invite.ipv6 + "]:" + std::to_string(invite.ipv6Port);
    return code;
}

std::optional<ContactInvite> parseContactInvite(std::string_view code) {
    const auto first = code.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos)
        return std::nullopt;
    code = code.substr(first, code.find_last_not_of(" \t\r\n") - first + 1);
    const bool hasIpv6 = code.substr(0, dualStackPrefix.size()) == dualStackPrefix;
    const auto prefix = hasIpv6 ? dualStackPrefix : ipv4Prefix;
    if (code.size() > 224 || code.substr(0, prefix.size()) != prefix)
        return std::nullopt;
    code.remove_prefix(prefix.size());

    const auto field = [&] {
        const auto separator = code.find(':');
        if (separator == std::string_view::npos)
            return std::string_view{};
        const auto value = code.substr(0, separator);
        code.remove_prefix(separator + 1);
        return value;
    };
    ContactInvite invite;
    invite.fingerprint = field();
    invite.address = field();
    if (!quic::isCertificateThumbprint(invite.fingerprint) || !parsePort(field(), invite.port))
        return std::nullopt;
    if (invite.address.empty()) {
        if (!hasIpv6 || invite.port)
            return std::nullopt;
    } else if (!invite.port || !validIpv4(invite.address))
        return std::nullopt;

    const auto token = hasIpv6 ? field() : code;
    if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        return std::nullopt;
    invite.token = token;
    if (hasIpv6) {
        const auto end = code.find("]:");
        if (code.empty() || code.front() != '[' || end == std::string_view::npos)
            return std::nullopt;
        invite.ipv6 = code.substr(1, end - 1);
        if (!validIpv6(invite.ipv6) || !parsePort(code.substr(end + 2), invite.ipv6Port) ||
            !invite.ipv6Port) {
            return std::nullopt;
        }
    }
    for (auto& ch : invite.fingerprint)
        if (ch >= 'a' && ch <= 'f')
            ch -= 'a' - 'A';
    return invite;
}

} // namespace pearsonal
