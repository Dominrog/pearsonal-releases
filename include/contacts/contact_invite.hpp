#pragma once

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>

namespace pearsonal {

struct ContactInvite {
    std::string fingerprint;
    std::string address;
    std::uint16_t port = 0;
    std::string token;
    std::string ipv6;
    std::uint16_t ipv6Port = 0;
    std::string lanAddress;
    std::uint16_t lanPort = 0;
};

struct SavedContact {
    ContactInvite invite;
    std::string name;
    std::optional<std::time_t> lastSeen;
};

/// @brief Encodes a contact identity and its advertised UDP endpoints.
std::string contactInviteCode(const ContactInvite& invite);
/// @brief Validates an invite code and extracts its contact details.
std::optional<ContactInvite> parseContactInvite(std::string_view code);

} // namespace pearsonal
