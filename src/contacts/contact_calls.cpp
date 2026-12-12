#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "quic/punch_link.hpp"
#include "contacts/contact_calls.hpp"
#include "app/settings.hpp"
#include "quic/lan.hpp"
#include "quic/ring_messages.hpp"
#include "quic/room_identity.hpp"
#include "quic/stun.hpp"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <sstream>

namespace pearsonal::quic {
namespace {

using namespace std::chrono_literals;
constexpr std::uint16_t contactPort = 15435;
constexpr std::string_view packetTag = "pearsonal-call-v1";
constexpr auto probeInterval = 3s;
constexpr auto probeTimeout = 10s;
constexpr auto invitationTimeout = 60s;

auto unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// @brief Computes a message authentication tag for the contact protocol.
std::string authenticate(std::string_view key, std::string_view text) {
    std::array<unsigned char, 32> hash{};
    if (BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
                   static_cast<ULONG>(key.size()), reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
                   static_cast<ULONG>(text.size()), hash.data(), static_cast<ULONG>(hash.size())) != 0)
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(hash.size() * 2);
    for (const auto byte : hash) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

/// @brief Compares authentication tags without exiting early on a mismatch.
bool matchesTag(std::string_view received, std::string_view expected) {
    if (expected.empty() || received.size() != expected.size())
        return false;
    unsigned difference = 0;
    for (std::size_t n = 0; n < received.size(); ++n)
        difference |= received[n] ^ expected[n];
    return difference == 0;
}

/// @brief Copies the discovered address and port into the invite for its IP family.
bool setContactEndpoint(ContactInvite& invite, const RoomEndpoint& endpoint) {
    std::array<char, INET6_ADDRSTRLEN> address{};
    if (endpoint.storage.ss_family == AF_INET6) {
        const auto& ip = reinterpret_cast<const sockaddr_in6&>(endpoint.storage);
        if (!ip.sin6_port || !InetNtopA(AF_INET6, &ip.sin6_addr, address.data(), address.size()))
            return false;
        invite.ipv6 = address.data();
        invite.ipv6Port = ntohs(ip.sin6_port);
    } else if (endpoint.storage.ss_family == AF_INET) {
        const auto& ip = reinterpret_cast<const sockaddr_in&>(endpoint.storage);
        if (!ip.sin_port || !InetNtopA(AF_INET, &ip.sin_addr, address.data(), address.size()))
            return false;
        invite.address = address.data();
        invite.port = ntohs(ip.sin_port);
    } else
        return false;
    return true;
}

std::optional<ContactInvite> discoverInvite(PunchLink& link, std::string fingerprint, std::string token,
                                            std::uint16_t port = 0, bool includeLan = false) {
    ContactInvite invite;
    invite.fingerprint = std::move(fingerprint);
    invite.token = std::move(token);
    StunClient stun(link.udpSocket());
    if (const auto mapped = stun.mappedAddress()) {
        RoomEndpoint endpoint;
        reinterpret_cast<sockaddr_in&>(endpoint.storage) = *mapped;
        setContactEndpoint(invite, endpoint);
    }
    if (includeLan) {
        if (const auto local = stun.localAddress()) {
            RoomEndpoint endpoint;
            reinterpret_cast<sockaddr_in&>(endpoint.storage) = *local;
            ContactInvite candidate;
            if (setContactEndpoint(candidate, endpoint)) {
                invite.lanAddress = candidate.address;
                invite.lanPort = candidate.port;
                if (!invite.port) {
                    invite.address = std::move(candidate.address);
                    invite.port = candidate.port;
                }
            }
        }
    }
    auto ipv6 = link.openIpv6(port);
    if (!ipv6 && link.udpIpv6Socket() == INVALID_SOCKET && port)
        ipv6 = link.openIpv6();
    if (ipv6) {
        RoomEndpoint endpoint;
        reinterpret_cast<sockaddr_in6&>(endpoint.storage) = *ipv6;
        setContactEndpoint(invite, endpoint);
    }
    return invite.port || invite.ipv6Port ? std::optional(std::move(invite)) : std::nullopt;
}

std::string encodeOffer(const ContactInvite& candidate) {
    auto code = contactInviteCode(candidate);
    if (candidate.lanPort)
        code += '|' + candidate.lanAddress + ':' + std::to_string(candidate.lanPort);
    return code;
}

std::optional<ContactInvite> parseOffer(std::string_view offer, std::string_view fingerprint) {
    const auto separator = offer.find('|');
    auto candidate = parseContactInvite(offer.substr(0, separator));
    if (!candidate || candidate->fingerprint != fingerprint)
        return std::nullopt;
    if (separator != std::string_view::npos) {
        const auto lan = offer.substr(separator + 1);
        const auto colon = lan.find(':');
        if (colon == std::string_view::npos)
            return std::nullopt;
        const std::string address(lan.substr(0, colon));
        const auto portText = lan.substr(colon + 1);
        const auto end = portText.data() + portText.size();
        const auto port = std::from_chars(portText.data(), end, candidate->lanPort);
        in_addr ipv4{};
        if (port.ec != std::errc{} || port.ptr != end || !candidate->lanPort ||
            InetPtonA(AF_INET, address.c_str(), &ipv4) != 1 || ipv4.s_addr == INADDR_ANY ||
            ntohl(ipv4.s_addr) >= 0xe0000000)
            return std::nullopt;
        candidate->lanAddress = address;
    }
    return candidate;
}

/// @brief Sends a contact datagram to the peer's advertised endpoints.
void sendPacket(SOCKET socket, const RoomEndpoint& peer, std::string_view packet) {
    if (socket == INVALID_SOCKET || packet.empty())
        return;
    sendto(socket, packet.data(), static_cast<int>(packet.size()), 0, peer.address(), peer.size());
}

/// @brief Sends a contact datagram to the peer's advertised endpoints.
void sendPacket(const PunchLink& link, const ContactInvite& invite, std::string_view packet) {
    for (const auto& peer : contactEndpoints(invite)) {
        sendPacket(peer.storage.ss_family == AF_INET6 ? link.udpIpv6Socket() : link.udpSocket(), peer,
                   packet);
    }
}

} // namespace

std::vector<RoomEndpoint> contactEndpoints(const ContactInvite& invite) {
    std::vector<RoomEndpoint> endpoints;
    if (invite.ipv6Port) {
        RoomEndpoint target;
        auto& addr = reinterpret_cast<sockaddr_in6&>(target.storage);
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(invite.ipv6Port);
        if (InetPtonA(AF_INET6, invite.ipv6.c_str(), &addr.sin6_addr) == 1)
            endpoints.push_back(target);
    }
    if (invite.port) {
        RoomEndpoint target;
        auto& addr = reinterpret_cast<sockaddr_in&>(target.storage);
        addr.sin_family = AF_INET;
        addr.sin_port = htons(invite.port);
        if (InetPtonA(AF_INET, invite.address.c_str(), &addr.sin_addr) == 1)
            endpoints.push_back(target);
    }
    if (invite.lanPort && (invite.lanPort != invite.port || invite.lanAddress != invite.address)) {
        RoomEndpoint target;
        auto& addr = reinterpret_cast<sockaddr_in&>(target.storage);
        addr.sin_family = AF_INET;
        addr.sin_port = htons(invite.lanPort);
        if (InetPtonA(AF_INET, invite.lanAddress.c_str(), &addr.sin_addr) == 1)
            endpoints.push_back(target);
    }
    return endpoints;
}

struct ContactCalls::Transport {
    RoomIdentity identity{"CONTACTS"};
    std::string fingerprint = getOrCreateChatThumbprint();
    std::shared_ptr<PunchLink> link = std::make_shared<PunchLink>();

    /// @brief Derives a shared key from the two contact identities and invite tokens.
    std::string pairKey(const ContactInvite& peer) const {
        const auto token = std::string(identity.key());
        return fingerprint < peer.fingerprint ? token + peer.token : peer.token + token;
    }
};

void ContactCalls::startLookup() {
    lookup = std::async(std::launch::async, [current = transport] {
        auto source = current;
        if (!source) {
            source = std::make_shared<Transport>();
            if (source->identity.key().empty() || source->fingerprint.empty() ||
                (!source->link->openLocal(contactPort) && !source->link->openLocal(0)))
                return Lookup{};
        }
        return Lookup{source, discoverInvite(*source->link, source->fingerprint,
                                             std::string(source->identity.key()), contactPort)};
    });
}

void ContactCalls::prepareCall() {
    if (!call || callLookup.valid() || !transport)
        return;
    lookupCallId = call->id;
    callLookup = std::async(std::launch::async, [fingerprint = transport->fingerprint] {
        auto punch = std::make_shared<PunchLink>();
        std::optional<ContactInvite> candidate;
        if (punch->openLocal(0))
            candidate = discoverInvite(*punch, fingerprint, std::string(64, '0'), 0, true);
        return std::pair(std::move(punch), std::move(candidate));
    });
}

int ContactCalls::remainingSeconds() const {
    return call ? std::max(
                      0, static_cast<int>(
                             std::chrono::ceil<std::chrono::seconds>(call->deadline - Clock::now()).count()))
                : 0;
}

void ContactCalls::requestInvite() {
    copyRequested = true;
    feedback = "Looking up your public address...";
    if (!lookup.valid())
        startLookup();
}

void ContactCalls::ensurePublicInvite() {
    if (!ownInvite && !lookup.valid())
        startLookup();
}

std::optional<std::string> ContactCalls::takeInviteCode() {
    return std::exchange(clipboardCode, std::nullopt);
}

std::optional<DirectContact> ContactCalls::takeConnection() {
    return std::exchange(ready, std::nullopt);
}

ContactPresence ContactCalls::presence(const SavedContact& contact) const {
    ContactPresence presence;
    presence.lastSeen = contact.lastSeen;
    const auto sighting = sightings.find(contact.invite.fingerprint);
    if (sighting != sightings.end())
        presence.lastSeen = std::max(presence.lastSeen, std::optional{sighting->second});
    const auto probe = probes.find(contact.invite.fingerprint);
    if (probe != probes.end() && probe->second.activeSince > 0 &&
        Clock::now() - probe->second.lastReply < probeTimeout) {
        presence.active = true;
        presence.activeSince = probe->second.activeSince;
    }
    return presence;
}

void ContactCalls::resetPresence(const std::string& fingerprint) {
    probes.erase(fingerprint);
    nextProbe = Clock::time_point{};
}

void ContactCalls::tick(const std::vector<SavedContact>& contacts, bool inLobby, bool inDirectChat) {
    const auto now = Clock::now();
    if (lookup.valid()) {
        if (lookup.wait_for(0s) != std::future_status::ready)
            return;
        auto result = lookup.get();
        transport = std::move(result.transport);
        const bool changed =
            ownInvite && result.invite &&
            (ownInvite->address != result.invite->address || ownInvite->port != result.invite->port ||
             ownInvite->ipv6 != result.invite->ipv6 || ownInvite->ipv6Port != result.invite->ipv6Port);
        if (result.invite)
            ownInvite = result.invite;
        if (copyRequested) {
            if (result.invite && (inLobby || inDirectChat))
                clipboardCode = contactInviteCode(*result.invite);
            feedback = result.invite ? "" : "Could not find a public IPv4 or IPv6 address.";
            copyRequested = false;
        } else if (changed) {
            feedback = "Your address changed. Share a new invite code.";
        }
        nextLookup = now + 15s;
    }
    if (!inLobby && !inDirectChat)
        return;
    if (call && now >= call->deadline) {
        feedback = call->incoming    ? "The request expired."
                   : call->delivered ? "Request delivered, but not accepted in time."
                                     : "No delivery confirmation. Check the invite code and try again.";
        completed[call->id] = now + 240s;
        call.reset();
    }
    for (auto it = completed.begin(); it != completed.end();) {
        if (it->second <= now)
            it = completed.erase(it);
        else
            ++it;
    }
    if (approved && now >= approved->deadline)
        approved.reset();
    if (dismissed && now >= dismissed->deadline)
        dismissed.reset();
    if (callLookup.valid() && callLookup.wait_for(0s) == std::future_status::ready) {
        auto [punch, candidate] = callLookup.get();
        if (call && call->id == lookupCallId) {
            if (!candidate) {
                if (!call->incoming && !call->joinsExistingChat) {
                    call->modern = false;
                } else {
                    dismiss();
                    feedback = "Could not prepare a direct connection.";
                }
            } else {
                call->punch = std::move(punch);
                call->offer = encodeOffer(*candidate);
                call->legacyAfter = now + 15s;
                if (call->accepting) {
                    connect(std::move(*call), true);
                    call.reset();
                }
            }
        }
    }
    if (call && call->modern && !call->punch && (!call->incoming || call->accepting))
        prepareCall();
    if (transport && now >= nextProbe) {
        const auto id = makeMessageOrigin();
        if (!id.empty()) {
            probeId = id;
            for (const auto& peer : contacts) {
                if (peer.invite.fingerprint == transport->fingerprint)
                    continue;
                probes.try_emplace(peer.invite.fingerprint);
                send('P', peer.invite, probeId);
            }
        }
        nextProbe = now + probeInterval;
    }
    if (transport) {
        const SOCKET sockets[]{transport->link->udpIpv6Socket(), transport->link->udpSocket()};
        for (const auto socket : sockets) {
            if (socket != INVALID_SOCKET)
                receive(contacts, socket, inLobby);
        }
    }
    if (call && !call->incoming && (!call->modern || call->punch) && now >= nextCall) {
        if (call->modern && !call->joinsExistingChat && !call->delivered && now >= call->legacyAfter)
            call->modern = false;
        if (!call->roomCode.empty()) {
            sendPacket(*transport->link, call->peer.invite,
                       packet('I', call->peer.invite, call->id, call->roomCode));
        } else if (call->modern) {
            const auto payload = std::to_string(call->localUser) + ' ' + std::to_string(call->remoteUser) +
                                 ' ' + (call->joinsExistingChat ? "1 " : "0 ") + call->offer;
            sendPacket(*transport->link, call->peer.invite,
                       packet('J', call->peer.invite, call->id, payload));
        } else {
            send('C', call->peer.invite, call->id);
        }
        nextCall = now + 600ms;
    }
    if (!call && !ready && now >= nextLookup && (transport || !contacts.empty()))
        startLookup();
}

void ContactCalls::dial(const SavedContact& peer, int localUser, std::string roomCode) {
    if (!transport || !ownInvite) {
        feedback = "Copy and exchange your invite codes first.";
        return;
    }
    if (lookup.valid() || call)
        return;
    if (peer.invite.fingerprint == transport->fingerprint) {
        feedback = "Choose a contact on another device.";
        return;
    }
    const auto id = makeMessageOrigin();
    if (id.empty()) {
        feedback = "Could not start the request.";
        return;
    }
    const auto now = Clock::now();
    call = Call{peer, id, now + 90s, false};
    if (!roomCode.empty()) {
        call->roomCode = std::move(roomCode);
        nextCall = Clock::time_point{};
        feedback.clear();
        return;
    }
    call->modern = true;
    call->joinsExistingChat = localUser != 0;
    call->localUser = localUser ? localUser : 2;
    unsigned guest = 0;
    std::from_chars(id.data(), id.data() + 7, guest, 16);
    call->remoteUser = localUser ? static_cast<int>(guest + 3) : 1;
    if (call->remoteUser == localUser)
        ++call->remoteUser;
    nextCall = Clock::time_point{};
    feedback.clear();
    prepareCall();
}

void ContactCalls::accept() {
    if (!call || !call->incoming)
        return;
    if (!call->roomCode.empty()) {
        send('Y', call->peer.invite, call->id);
        completed[call->id] = Clock::now() + 240s;
        roomInvitation = std::move(call->roomCode);
        call.reset();
        return;
    }
    if (call->modern) {
        call->accepting = true;
        call->deadline = Clock::now() + 15s;
        prepareCall();
        return;
    }
    connect(std::move(*call), true);
    call.reset();
}

void ContactCalls::dismiss() {
    if (!call)
        return;
    completed[call->id] = Clock::now() + 240s;
    if (call->incoming) {
        send('D', call->peer.invite, call->id);
        dismissed = std::move(call);
        dismissed->deadline = Clock::now() + 240s;
    } else {
        send('X', call->peer.invite, call->id);
    }
    call.reset();
    feedback.clear();
}

std::string ContactCalls::packet(char kind, const ContactInvite& peer, std::string_view id,
                                 std::string_view payload) const {
    auto body = std::string(packetTag) + ' ' + kind + ' ' + transport->fingerprint + ' ' + peer.fingerprint +
                ' ' + std::string(id) + ' ' + std::to_string(unixSeconds());
    if (!payload.empty()) {
        body += ' ';
        body += payload;
    }
    const auto signature = authenticate(transport->pairKey(peer), body);
    return signature.empty() ? std::string{} : body + ' ' + signature;
}

void ContactCalls::send(char kind, const ContactInvite& peer, std::string_view id) {
    sendPacket(*transport->link, peer, packet(kind, peer, id));
}

void ContactCalls::connect(Call active, bool accepting) {
    const auto key = authenticate(transport->pairKey(active.peer.invite), "punch " + active.id);
    const auto approval = accepting
                              ? packet(active.modern ? 'B' : 'A', active.peer.invite, active.id, active.offer)
                              : std::string{};
    if (key.empty() || (accepting && approval.empty())) {
        feedback = "Could not authorize the connection.";
        return;
    }
    if (active.modern) {
        if (!active.candidate || !active.punch)
            return;
        if (accepting) {
            sendPacket(*transport->link, active.peer.invite, approval);
            approved = active;
            approved->punch.reset();
            approved->deadline = Clock::now() + invitationTimeout;
        }
        auto peer = std::move(active.peer);
        peer.invite = std::move(*active.candidate);
        ready =
            DirectContact{std::move(peer),  std::move(active.punch), transport->fingerprint,   key,      {},
                          active.localUser, active.remoteUser,       active.joinsExistingChat, accepting};
        completed[active.id] = Clock::now() + 240s;
        feedback.clear();
        return;
    }
    if (accepting) {
        sendPacket(*transport->link, active.peer.invite, approval);
        dismissed = active;
        dismissed->deadline = Clock::now() + 240s;
    }
    ready = DirectContact{std::move(active.peer),
                          transport->link,
                          transport->fingerprint,
                          key,
                          approval,
                          0,
                          0,
                          false,
                          accepting};
    feedback.clear();
}

void ContactCalls::receive(const std::vector<SavedContact>& contacts, std::uintptr_t socket, bool inLobby) {
    for (int n = 0; n < 32 && !ready; ++n) {
        RoomEndpoint from;
        int fromSize = sizeof(from.storage);
        std::array<char, 768> bytes{};
        const auto size = recvfrom(socket, bytes.data(), static_cast<int>(bytes.size()), 0,
                                   reinterpret_cast<sockaddr*>(&from.storage), &fromSize);
        if (size == SOCKET_ERROR)
            break;
        const std::string_view wire(bytes.data(), size);
        if (wire.substr(0, packetTag.size()) != packetTag)
            continue;
        std::istringstream fields{std::string(wire)};
        char kind = 0;
        std::string tag, sender, target, id, signature, extra, offer;
        std::int64_t sentAt = 0;
        int inviter = 0, guest = 0, group = 0;
        if (!(fields >> tag >> kind >> sender >> target >> id >> sentAt) || tag != packetTag ||
            target != transport->fingerprint || !validOrigin(id))
            continue;
        if (kind == 'J' &&
            (!(fields >> inviter >> guest >> group) || inviter <= 0 || guest <= 0 || inviter == guest ||
             (group != 0 && group != 1) || (group == 0 && (inviter != 2 || guest != 1))))
            continue;
        if ((kind == 'J' || kind == 'B' || kind == 'I') && !(fields >> offer))
            continue;
        if (!(fields >> signature) || (fields >> extra))
            continue;
        const auto now = unixSeconds();
        if (sentAt < now - 120 || sentAt > now + 120)
            continue;
        const auto found = std::find_if(contacts.begin(), contacts.end(), [&](const SavedContact& item) {
            return item.invite.fingerprint == sender;
        });
        if (found == contacts.end() ||
            !matchesTag(signature, authenticate(transport->pairKey(found->invite),
                                                wire.substr(0, wire.find_last_of(' ')))))
            continue;

        const bool sameCall = call && call->id == id && call->peer.invite.fingerprint == sender;
        auto peer = *found;
        if (!setContactEndpoint(peer.invite, from))
            continue;
        if (kind == 'P') {
            sendPacket(socket, from, packet('R', peer.invite, id));
        } else if (kind == 'R' && id == probeId) {
            const auto probe = probes.find(sender);
            if (probe == probes.end() || probe->second.lastProbeId == id)
                continue;
            auto& state = probe->second;
            const auto received = Clock::now();
            const auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            if (state.lastReply == Clock::time_point{} || received - state.lastReply >= probeTimeout) {
                state.activeSince = time;
            }
            state.lastReply = received;
            state.lastProbeId = id;
            sightings[sender] = time;
        } else if (kind == 'I') {
            if (!inLobby || completed.count(id) || !validRoomKey(offer) ||
                offer.compare(0, 7, "DIRECT-") == 0)
                continue;
            if (!call) {
                call = Call{peer, id, Clock::now() + invitationTimeout, true};
                call->roomCode = offer;
                feedback.clear();
            } else if (!sameCall || !call->incoming || call->roomCode != offer) {
                continue;
            }
            sendPacket(socket, from, packet('K', peer.invite, id));
        } else if (sameCall && kind == 'Y' && !call->incoming && !call->roomCode.empty()) {
            feedback = "Room invitation accepted.";
            call.reset();
        } else if (kind == 'J') {
            if (approved && approved->id == id && approved->peer.invite.fingerprint == sender) {
                sendPacket(socket, from, packet('B', peer.invite, id, approved->offer));
                continue;
            }
            if (!inLobby || completed.count(id))
                continue;
            if (sameCall && call->incoming) {
                call->peer = peer;
            } else if (!call || (!call->incoming && call->peer.invite.fingerprint == sender &&
                                 sender < transport->fingerprint)) {
                auto candidate = parseOffer(offer, sender);
                if (!candidate)
                    continue;
                call = Call{peer, id, Clock::now() + invitationTimeout, true};
                call->modern = true;
                call->localUser = guest;
                call->remoteUser = inviter;
                call->joinsExistingChat = group != 0;
                call->candidate = std::move(candidate);
                feedback.clear();
            } else {
                continue;
            }
            sendPacket(socket, from, packet('K', peer.invite, id));
        } else if (kind == 'C' && inLobby && !completed.count(id)) {
            if (dismissed && dismissed->id == id && dismissed->peer.invite.fingerprint == sender) {
                send('D', peer.invite, id);
            } else if (sameCall && call->incoming) {
                sendPacket(socket, from, packet('K', peer.invite, id));
            } else if (!call || (!call->incoming && call->peer.invite.fingerprint == sender &&
                                 sender < transport->fingerprint)) {
                call = Call{std::move(peer), id, Clock::now() + invitationTimeout, true};
                feedback.clear();
                sendPacket(socket, from, packet('K', call->peer.invite, id));
            }
        } else if (sameCall && kind == 'K' && !call->incoming) {
            call->delivered = true;
        } else if (sameCall && kind == 'B' && !call->incoming && call->punch) {
            auto candidate = parseOffer(offer, sender);
            if (!candidate)
                continue;
            call->candidate = std::move(candidate);
            call->modern = true;
            connect(std::move(*call), false);
            call.reset();
        } else if (sameCall && kind == 'A' && !call->incoming && !call->modern && call->roomCode.empty()) {
            connect(Call{std::move(peer), id, {}, false}, false);
            call.reset();
        } else if (sameCall && ((kind == 'D' && !call->incoming) || (kind == 'X' && call->incoming))) {
            feedback = kind == 'D' ? "Request declined." : "Request cancelled.";
            completed[id] = Clock::now() + 240s;
            if (kind == 'X') {
                dismissed = *call;
                dismissed->deadline = Clock::now() + 240s;
            }
            call.reset();
        }
    }
}

} // namespace pearsonal::quic
