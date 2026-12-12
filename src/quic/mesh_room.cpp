#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "quic/punch_link.hpp"
#include "quic/lan.hpp"
#include "quic/chat_console.hpp"
#include "contacts/contact_calls.hpp"
#include "quic/mesh_channel.hpp"
#include "quic/mesh_room.hpp"
#include "quic/ring_messages.hpp"
#include "quic/room_http.hpp"
#include "quic/stun.hpp"
#include "voice/voice_chat.hpp"
#include "chat/file_sharing.hpp"
#include "chat/file_store.hpp"
#include "ui/profile_image.hpp"
#include "ui/chat_window.hpp"

#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

namespace pearsonal::quic {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr auto presenceInterval = 10s;
constexpr auto heartbeatInterval = 3s;
constexpr auto heartbeatTimeout = 12s;
constexpr auto legacyPresenceTimeout = 30s;

std::int64_t unixTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string foregroundGame() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (!pid)
        return {};
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return {};
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    const bool found = QueryFullProcessImageNameW(process, 0, path.data(), &length);
    CloseHandle(process);
    if (!found)
        return {};
    path.resize(length);
    auto normalized = path;
    std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                   [](wchar_t ch) { return std::towlower(ch); });
    for (const std::wstring_view root :
         {L"\\steamapps\\common\\", L"\\epic games\\", L"\\xboxgames\\", L"\\gog games\\"}) {
        const auto start = normalized.find(root);
        if (start == std::wstring::npos)
            continue;
        const auto first = start + root.size();
        const auto name =
            std::filesystem::path(path.substr(first, path.find(L'\\', first) - first)).u8string();
        if (validUsername(name))
            return name;
        break;
    }
    return {};
}

struct Peer {
    std::string key;
    std::string fingerprint;
    std::optional<std::vector<RoomEndpoint>> candidates;
};

std::optional<RoomEndpoint> parseAddress(const std::string& host, const std::string& portText,
                                         int family = AF_INET) {
    std::uint16_t port = 0;
    const auto end = portText.data() + portText.size();
    const auto parsed = std::from_chars(portText.data(), end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port == 0)
        return std::nullopt;
    RoomEndpoint endpoint;
    if (family == AF_INET6) {
        auto& address = reinterpret_cast<sockaddr_in6&>(endpoint.storage);
        address.sin6_family = AF_INET6;
        address.sin6_port = htons(port);
        if (InetPtonA(AF_INET6, host.c_str(), &address.sin6_addr) != 1)
            return std::nullopt;
    } else {
        auto& address = reinterpret_cast<sockaddr_in&>(endpoint.storage);
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        if (InetPtonA(AF_INET, host.c_str(), &address.sin_addr) != 1)
            return std::nullopt;
    }
    return endpoint;
}

/// @brief Validates the tracker response and extracts the current ring neighbors.
std::optional<std::map<int, Peer>> parsePeers(const std::string& roster, int localUser) {
    std::map<int, Peer> result;
    std::istringstream records(roster);
    for (std::string line; std::getline(records, line);) {
        std::istringstream fields(line);
        std::string host, extra;
        int id = 0;
        Peer peer;
        if (!(fields >> id >> peer.key >> peer.fingerprint >> host) || id <= 0 || id == localUser ||
            peer.key.size() != 32 || peer.key.find_first_not_of("0123456789abcdef") != std::string::npos ||
            !isCertificateThumbprint(peer.fingerprint)) {
            return std::nullopt;
        }
        std::string port;
        if (fields >> port) {
            std::vector<RoomEndpoint> addresses;
            std::string next, nextPort;
            if ((fields >> next) && next != "v6") {
                if (!(fields >> nextPort))
                    return std::nullopt;
                const auto lan = parseAddress(next, nextPort);
                if (!lan)
                    return std::nullopt;
                addresses.push_back(*lan);
                next.clear();
                fields >> next;
            }
            if (!next.empty()) {
                std::string ipv6Host, ipv6Port;
                if (next != "v6" || !(fields >> ipv6Host >> ipv6Port))
                    return std::nullopt;
                const auto ipv6 = parseAddress(ipv6Host, ipv6Port, AF_INET6);
                if (!ipv6)
                    return std::nullopt;
                addresses.push_back(*ipv6);
            }
            if (host != "-" || port != "0") {
                const auto mapped = parseAddress(host, port);
                if (!mapped)
                    return std::nullopt;
                addresses.push_back(*mapped);
            }
            peer.candidates = std::move(addresses);
        } else if (host != "-") {
            return std::nullopt;
        }
        if ((fields >> extra) || !result.emplace(id, std::move(peer)).second) {
            return std::nullopt;
        }
    }
    return result;
}

std::string endpointText(const sockaddr_in& endpoint) {
    std::array<char, INET_ADDRSTRLEN> host{};
    InetNtopA(AF_INET, &endpoint.sin_addr, host.data(), host.size());
    return std::string(host.data()) + ' ' + std::to_string(ntohs(endpoint.sin_port));
}

std::string endpointText(const sockaddr_in6& endpoint) {
    std::array<char, INET6_ADDRSTRLEN> host{};
    InetNtopA(AF_INET6, &endpoint.sin6_addr, host.data(), host.size());
    return std::string(host.data()) + ' ' + std::to_string(ntohs(endpoint.sin6_port));
}

class Link {
public:
    Link(const QUIC_API_TABLE& api, ChatConsole& console, ChatRole role, int user, std::string key,
         std::string fingerprint, std::string peerFingerprint, ReceiveMessage receive,
         ReceiveMessage receiveVoice, ReceiveScreen receiveScreen, std::function<void(bool)> stateChanged,
         HANDLE updates, std::shared_ptr<const DirectContact> direct = {})
        : key(std::move(key)), fingerprint(std::move(peerFingerprint)), contact(direct),
          worker([this, &api, &console, role, user, fingerprint = std::move(fingerprint),
                  receive = std::move(receive), receiveVoice = std::move(receiveVoice),
                  receiveScreen = std::move(receiveScreen), stateChanged = std::move(stateChanged), updates,
                  direct] {
              if (channel.valid()) {
                  if (direct)
                      runDirect(api, console, role, user, *direct, receive, receiveVoice, receiveScreen,
                                stateChanged);
                  else
                      run(api, console, role, user, fingerprint, receive, receiveVoice, receiveScreen,
                          stateChanged, updates);
              }
              if (!channel.cancelled) {
                  const std::lock_guard lock(mutex);
                  retryAfter = Clock::now() + 10s;
              }
              if (direct) {
                  finished = true;
                  SetEvent(updates);
              }
          }) {}

    ~Link() {
        cancel();
        worker.join();
    }

    void cancel() {
        {
            const std::lock_guard lock(mutex);
            channel.cancel();
        }
        wake.notify_one();
    }

    void setPeer(const std::vector<RoomEndpoint>& candidates) {
        {
            const std::lock_guard lock(mutex);
            remote = candidates;
        }
        wake.notify_one();
    }

    std::string update() const {
        const std::lock_guard lock(mutex);
        if (retryAfter != Clock::time_point{}) {
            return Clock::now() >= retryAfter ? "retry" : "";
        }
        if (channel.connected)
            return "ready";
        return remote ? "" : advertised;
    }

    bool negotiating() const {
        const std::lock_guard lock(mutex);
        return !channel.connected && retryAfter == Clock::time_point{};
    }

    const std::string key;
    MeshChannel channel;
    std::atomic<bool> finished{false};
    std::atomic<bool> connectedOnce{false};
    std::atomic<bool> udpReady{false};
    DirectRoomResult directResult = DirectRoomResult::UdpUnavailable;
    std::string pendingProfile;
    bool channelsReady = false;
    bool filesReady = false;
    bool screenReady = false;
    std::string sentChannels;
    std::string username;
    std::string origin;
    const std::string fingerprint;
    const std::shared_ptr<const DirectContact> contact;

private:
    /// @brief Establishes an accepted contact path and retries it after a disconnect.
    void runDirect(const QUIC_API_TABLE& api, ChatConsole& console, ChatRole role, int user,
                   const DirectContact& direct, const ReceiveMessage& receive,
                   const ReceiveMessage& receiveVoice, const ReceiveScreen& receiveScreen,
                   const std::function<void(bool)>& stateChanged) {
        const auto targets = contactEndpoints(direct.peer.invite);
        if (targets.empty())
            return;
        auto& link = *direct.link;
        for (bool retrying = false; !channel.cancelled;) {
            udpReady = false;
            stateChanged(true);
            const auto prelude = retrying ? std::string_view{} : std::string_view(direct.acceptPacket);
            if (!link.punchRoom(role, targets, direct.punchKey, channel.cancelled, prelude)) {
                directResult =
                    retrying ? DirectRoomResult::ReconnectFailed : DirectRoomResult::UdpUnavailable;
                break;
            }
            udpReady = true;
            stateChanged(true);
            bool established = false;
            const auto failed = runMeshPeer(
                api, role, direct.peer.invite.fingerprint, link, console, user, channel, receive,
                receiveVoice, receiveScreen,
                [&](bool connectionChanged) {
                    if (connectionChanged && channel.connected) {
                        established = true;
                        connectedOnce = true;
                    }
                    stateChanged(connectionChanged);
                },
                direct.localFingerprint);
            link.resetRoom();
            if (!failed || channel.cancelled) {
                directResult = DirectRoomResult::Ended;
                break;
            }
            if (!established) {
                directResult = retrying ? DirectRoomResult::ReconnectFailed : DirectRoomResult::QuicFailed;
                break;
            }
            channel.resetForReconnect();
            retrying = true;
        }
        link.resetRoom();
    }

    /// @brief Discovers and punches a UDP route to a tracker-assigned neighbor.
    void run(const QUIC_API_TABLE& api, ChatConsole& console, ChatRole role, int user,
             const std::string& fingerprint, const ReceiveMessage& receive,
             const ReceiveMessage& receiveVoice, const ReceiveScreen& receiveScreen,
             const std::function<void(bool)>& stateChanged, HANDLE updates) {
        PunchLink link;
        if (!link.openLocal(0)) {
            console.printStatus("Could not open a local UDP socket for the direct connection.");
            return;
        }
        const auto ipv6 = link.openIpv6();
        StunClient stun(link.udpSocket());
        std::unique_lock lock(mutex);
        while (!remote && !channel.cancelled) {
            lock.unlock();
            const auto local = stun.localAddress();
            const auto mapped = stun.mappedAddress();
            lock.lock();
            if (!mapped && !local && !ipv6) {
                console.printStatus("Could not determine the UDP address for a participant.");
                return;
            }
            auto address = mapped ? endpointText(*mapped) : "- 0";
            if (local || ipv6)
                address += ' ' + (local ? endpointText(*local) : "- 0");
            if (ipv6)
                address += " v6 " + endpointText(*ipv6);
            if (advertised != address) {
                advertised = std::move(address);
                SetEvent(updates);
            }
            wake.wait_for(lock, 12s, [this] { return remote.has_value() || channel.cancelled; });
        }
        if (channel.cancelled)
            return;
        const auto target = *remote;
        lock.unlock();

        console.printStatus("Connecting directly to a participant.");
        if (link.punchRoom(role, target, key, channel.cancelled)) {
            console.printStatus(link.usesIpv6() ? "Received a UDP response over IPv6. Starting QUIC."
                                                : "Received a UDP response over IPv4. Starting QUIC.");
            runMeshPeer(api, role, fingerprint, link, console, user, channel, receive, receiveVoice,
                        receiveScreen, stateChanged);
        } else if (!channel.cancelled) {
            console.printStatus("No UDP response from the participant. Retrying.");
        }
    }

    mutable std::mutex mutex;
    std::condition_variable wake;
    std::optional<std::vector<RoomEndpoint>> remote;
    std::string advertised;
    Clock::time_point retryAfter{};
    std::thread worker;
};

class RoomChat {
public:
    RoomChat(const QUIC_API_TABLE& api, const std::wstring& path, const std::string& roomKey,
             const std::string& token, int localUser, const std::string& fingerprint,
             const std::string& username, ChatWindow& window, const DirectContact* direct = nullptr,
             const Tracker* tracker = nullptr)
        : api(api), path(path), roomKey(roomKey), token(token), localUser(localUser),
          fingerprint(fingerprint), username(username), window(window), direct(direct), tracker(tracker),
          console(username, true, &window), voice(window, origin) {}

    ~RoomChat() {
        if (stop)
            CloseHandle(stop);
        if (updates)
            CloseHandle(updates);
    }

    /// @brief Starts the room workers and joins them when the session ends.
    int run() {
        if (!stop || !updates || origin.empty()) {
            console.printStatus("Could not initialize the chat session.");
            if (tracker)
                tracker->post(path + L"/ring-leave", {}, token);
            return 1;
        }
        console.printStatus("You are " + username + ". Waiting for a direct connection.");
        if (direct)
            window.setDirectInvitations(localUser, direct->localUser != 0);
        window.setParticipants({{localUser, username, origin, true}});
        if (auto thumbnail = makeProfileThumbnail(*window.settings()); !thumbnail.empty()) {
            window.rememberAvatar(origin, std::move(thumbnail));
        }
        window.setRoomSender(
            [this](const std::string& line, std::string_view channel) { return submitLine(line, channel); });
        files.start();
        screen.start();
        window.setScreenActions([this](ScreenCommand command) { screen.command(std::move(command)); });
        window.setFileActions([this](FileAction action, std::string hash, std::wstring path) {
            files.command(action, std::move(hash), std::move(path));
        });
        std::thread audio([this] {
            voice.run(
                stop, [this](std::string_view opus, bool soundboard) { sendVoice(opus, soundboard); },
                [this](std::string_view message) { console.printStatus(message); },
                [this](bool held) {
                    const std::lock_guard lock(mutex);
                    if (!running())
                        return;
                    localTalkHeld = held && !microphoneMuted;
                    forward(talkPresenceLocked());
                });
        });
        if (window.isClosing())
            SetEvent(stop);
        std::thread network([this] {
            if (direct)
                syncDirect();
            else
                sync();
        });
        maintainRoom();
        window.setConnected(false);
        window.setSender({});
        window.setFileActions({});
        window.setScreenActions({});
        screen.stop();
        files.stop();
        audio.join();
        network.join();
        return status;
    }

private:
    /// @brief Handles local chat commands and forwards a new message around the ring.
    bool submitLine(const std::string& line, std::string_view channel) {
        if (line.empty() || !running())
            return false;
        if (line == "/quit") {
            const std::lock_guard lock(mutex);
            if (!leaveDeadline && running()) {
                if (forward(livenessFrame(true)))
                    leaveDeadline = Clock::now() + 250ms;
                else
                    SetEvent(stop);
            }
            return true;
        }
        if (line.size() > maxChatMessageBytes) {
            console.printStatus("Messages must be at most 4096 UTF-8 bytes long.");
            return false;
        }
        size_t sent = 0;
        size_t connected = 0;
        {
            const std::lock_guard lock(mutex);
            if (!running() || leaveDeadline)
                return false;
            if (line == "/mute" || line == "/unmute") {
                const bool muted = line == "/mute";
                if (microphoneMuted == muted)
                    return true;
                microphoneMuted = muted;
                voice.setMuted(muted);
                window.setMicrophoneMuted(muted);
                forward(microphonePresenceLocked());
                console.printStatus(muted ? "Microphone muted." : "Microphone unmuted.");
                return true;
            }
            const auto header = window.channelMessageHeader(channel);
            if (!header)
                return false;
            const bool channelMessage = channel != generalChannel;
            for (const auto& [id, link] : links) {
                if (link->channel.connected && !link->channel.cancelled &&
                    (!channelMessage || link->channelsReady)) {
                    ++connected;
                }
            }
            if (connected) {
                const auto number = ++sequence;
                auto frame = std::string(channelMessage ? "r2 " : "r1 ") + std::to_string(localUser) + ' ' +
                             origin + ' ' + std::to_string(number) + ' ';
                if (channelMessage)
                    frame += std::string(channel) + ' ';
                frame += line;
                history.accept(origin, number);
                // Queue the name and message together. Older peers can still relay the r1 line.
                sent = forward(*header + profile + '\n' + frame, 0, channelMessage);
            }
        }
        if (!connected || sent)
            window.addMessage(username, line, channel, !connected, true, origin);
        if (connected && sent < connected)
            console.printStatus("Some neighbors could not accept the message.");
        return !connected || sent != 0;
    }

    /// @brief Queues a control or chat frame to all eligible neighbors except the sender.
    size_t forward(const std::string& frame, int via = 0, bool channelsOnly = false) {
        size_t sent = 0;
        for (const auto& [id, link] : links) {
            if (id != via && (!channelsOnly || link->channelsReady) && link->channel.enqueue(frame))
                ++sent;
        }
        return sent;
    }

    std::string livenessFrame(bool leaving) {
        auto frame = std::string(leaving ? "h2 " : "h1 ") + std::to_string(localUser) + ' ' + origin + ' ' +
                     std::to_string(++heartbeatSequence);
        if (!leaving)
            frame += ' ' + username;
        return frame;
    }

    /// @brief Refreshes direct or relayed presence without a tracker round trip.
    void receiveLiveness(int via, std::string_view frame) {
        const auto heartbeat = parseRingLiveness(frame);
        if (!heartbeat)
            return;
        const auto& profile = heartbeat->profile;
        if (profile.user == localUser || profile.origin == origin || departed.count(profile.origin) ||
            (direct && !direct->localUser && profile.user != via))
            return;
        const auto neighbor = links.find(profile.user);
        if (neighbor != links.end() && neighbor->second->channel.connected &&
            !neighbor->second->origin.empty() && neighbor->second->origin != profile.origin)
            return;
        if (!livenessHistory.accept(profile.origin, heartbeat->sequence))
            return;

        auto member = activeParticipants.find(profile.user);
        const auto now = Clock::now();
        if (heartbeat->leaving) {
            departed.emplace(profile.origin, now + 90s);
            if (member != activeParticipants.end() && member->second.origin == profile.origin)
                activeParticipants.erase(member);
            forward(std::string(frame), via);
            updateParticipantsLocked();
            return;
        }

        auto& participant = activeParticipants[profile.user];
        if (participant.origin != profile.origin) {
            participant = {};
            participant.origin = profile.origin;
        }
        if (heartbeat->sequence <= participant.heartbeatSequence)
            return;
        const bool changed = participant.name != profile.name;
        participant.name = profile.name;
        participant.heartbeatSequence = heartbeat->sequence;
        participant.lastSeen = now;
        participant.via = via;
        forward(std::string(frame), via);
        if (changed)
            updateParticipantsLocked();
    }

    /// @brief Routes a contact code toward its recipient without broadcasting it to neighbors.
    int contactHop(std::string_view target, int incoming) {
        for (const auto& [id, link] : links) {
            if (id != incoming && link->origin == target && link->channel.connected)
                return id;
        }
        for (const auto& [id, participant] : activeParticipants) {
            if (participant.origin != target || participant.via == incoming)
                continue;
            const auto next = links.find(participant.via);
            if (next != links.end() && next->second->channel.connected)
                return next->first;
        }
        return 0;
    }

    bool sendContactFrame(int hop, const std::string& frame) {
        const auto link = links.find(hop);
        return link != links.end() && link->second->channel.enqueue(frame);
    }

    bool routeContactReply(std::string_view id, std::string_view responder, std::string_view requester,
                           const std::string& frame, int incoming = 0) {
        const auto route = contactRoutes.find(id);
        if (route != contactRoutes.end() && route->second.requester == requester &&
            route->second.responder == responder && route->second.previous != incoming &&
            route->second.expires > Clock::now() && sendContactFrame(route->second.previous, frame))
            return true;
        return sendContactFrame(contactHop(requester, incoming), frame);
    }

    /// @brief Accepts contact-code exchanges from known participants and suppresses duplicate frames.
    void receiveContactFrame(int via, std::string_view frame) {
        if (frame.size() > 400)
            return;
        std::istringstream input{std::string(frame.substr(3))};
        std::string sender, target, id, code, extra;
        std::uint64_t number = 0;
        char kind = 0;
        if (!(input >> kind >> sender >> target >> number >> id >> code) || (input >> extra) ||
            (kind != 'Q' && kind != 'A') || !validOrigin(sender) || !validOrigin(target) ||
            !validOrigin(id) || sender == origin || sender == target || number == 0)
            return;
        auto invite = parseContactInvite(code);
        if (!invite)
            return;
        const auto known = std::find_if(links.begin(), links.end(), [&](const auto& entry) {
            return entry.second->origin == sender && entry.second->channel.connected;
        });
        if (known != links.end()) {
            if (known->second->fingerprint != invite->fingerprint)
                return;
        } else if (std::none_of(activeParticipants.begin(), activeParticipants.end(),
                                [&](const auto& entry) { return entry.second.origin == sender; })) {
            return;
        }
        if (!history.accept(sender, number))
            return;
        if (kind == 'Q' && contactRoutes.size() < 128) {
            contactRoutes.try_emplace(id, ContactRoute{sender, target, via, Clock::now() + 90s});
        }
        if (target == origin)
            window.receiveContactCode({kind == 'A', std::move(id), std::move(sender), std::move(*invite)});
        else if (kind == 'A')
            routeContactReply(id, sender, target, std::string(frame), via);
        else
            sendContactFrame(contactHop(target, via), std::string(frame));
    }

    /// @brief Sends contact codes explicitly shared by the local user.
    void sendContactCodesLocked() {
        for (const auto& exchange : window.takeContactCodes(false)) {
            const auto number = ++sequence;
            history.accept(origin, number);
            const auto frame = std::string(exchange.response ? "i1 A " : "i1 Q ") + origin + ' ' +
                               exchange.peerOrigin + ' ' + std::to_string(number) + ' ' + exchange.id + ' ' +
                               contactInviteCode(exchange.invite);
            const bool sent = exchange.response
                                  ? routeContactReply(exchange.id, origin, exchange.peerOrigin, frame)
                                  : sendContactFrame(contactHop(exchange.peerOrigin, 0), frame);
            if (!sent)
                window.setStatus("Could not reach that participant to share your contact code.");
        }
    }

    /// @brief Validates, deduplicates, and routes an incoming ring frame.
    void receive(int via, std::string_view frame) {
        const auto message = parseRingMessage(frame);
        std::string sender;
        {
            const std::lock_guard lock(mutex);
            const auto link = links.find(via);
            if (link == links.end())
                return;
            auto& peer = *link->second;
            if (frame.substr(0, 3) == "h1 " || frame.substr(0, 3) == "h2 ") {
                if (running() && !leaveDeadline && peer.channel.connected && !peer.channel.cancelled)
                    receiveLiveness(via, frame);
                return;
            }
            if (frame.substr(0, 3) == "i1 ") {
                if (running() && peer.channel.connected && !peer.channel.cancelled)
                    receiveContactFrame(via, frame);
                return;
            }
            if (frame.substr(0, 3) == "t1 ") {
                if (!running() || !peer.channel.connected || peer.channel.cancelled)
                    return;
                const auto nowMs = unixTimeMs();
                if (const auto start = parseRoomStart(frame, nowMs);
                    start && mergeRoomStartLocked(*start, nowMs)) {
                    forward(std::string(frame), via);
                }
                return;
            }
            if (direct && !direct->localUser && message && message->user != via)
                return;
            if (frame == "s1 hello") {
                peer.screenReady = true;
                screen.announce();
                return;
            }
            if (frame.substr(0, 3) == "s1 ") {
                if (peer.screenReady)
                    screen.receive(via, frame);
                return;
            }
            if (frame == "f1 hello") {
                peer.filesReady = true;
                files.announce();
                return;
            }
            if (frame.substr(0, 3) == "f1 ") {
                if (peer.filesReady)
                    files.receive(via, frame);
                return;
            }
            if (frame == "c1 hello") {
                peer.channelsReady = true;
                syncChannelsLocked();
                return;
            }
            if (peer.channelsReady && frame.substr(0, 3) == "c1 ") {
                const auto change = parseChannelFrame(frame);
                if (change)
                    window.applyRemoteChannelChange(*change);
                return;
            }
            if (frame.substr(0, 3) == "p5 ") {
                const auto payload = frame.substr(3);
                if (payload.size() <= 33 || payload.size() > 33 + 2 * maxProfileThumbnailBytes ||
                    payload[32] != ' ')
                    return;
                const auto author = payload.substr(0, 32);
                if (author == origin || !validFileHex(author, 32) ||
                    (direct && !direct->localUser && author != peer.origin))
                    return;
                if (auto jpeg = decodeFileBytes(payload.substr(33));
                    jpeg && window.rememberAvatar(std::string(author), std::move(*jpeg))) {
                    forward(std::string(frame), via);
                }
                return;
            }
            if (!message) {
                if (const auto presence = parseRingPresence(frame)) {
                    if ((!direct || direct->localUser || presence->profile.user == via) &&
                        presence->profile.user != localUser && presence->profile.origin != origin &&
                        !departed.count(presence->profile.origin) &&
                        history.accept(presence->profile.origin, presence->sequence)) {
                        recordPresenceLocked(*presence, via);
                        forward(std::string(frame), via);
                        updateParticipantsLocked();
                    }
                    return;
                }
                peer.pendingProfile.clear();
                if (const auto receivedProfile = parseRingProfile(frame)) {
                    peer.pendingProfile = frame;
                    if (receivedProfile->user == via &&
                        (peer.username != receivedProfile->name || peer.origin != receivedProfile->origin)) {
                        peer.username = receivedProfile->name;
                        peer.origin = receivedProfile->origin;
                        console.printStatus("Connected to " + peer.username + ".");
                        updateParticipantsLocked();
                    }
                }
                return;
            }
            const auto preceding = std::exchange(peer.pendingProfile, {});
            const bool channelMessage = message->channel != generalChannel;
            std::string header;
            if (channelMessage) {
                if (!peer.channelsReady)
                    return;
                auto known = window.channelMessageHeader(message->channel);
                if (!known)
                    return;
                header = std::move(*known);
            }
            if (!history.accept(message->origin, message->sequence))
                return;
            const auto receivedProfile = parseRingProfile(preceding);
            if (receivedProfile && receivedProfile->origin == message->origin &&
                receivedProfile->user == message->user) {
                sender = receivedProfile->name;
                forward(header + preceding + '\n' + std::string(frame), via, channelMessage);
            } else {
                forward(header + std::string(frame), via, channelMessage);
                if (message->user == via)
                    sender = peer.username;
            }
        }
        if (sender.empty())
            console.printMessage(message->user, message->text, message->channel, message->origin);
        else
            console.printMessage(sender, message->text, message->channel, message->origin);
        files.considerChatImage(message->text, message->origin);
    }

    /// @brief Relays a voice packet to the other available neighbors.
    void forwardVoice(std::string_view packet, int via = 0) {
        for (const auto& [id, link] : links) {
            if (id != via)
                link->channel.enqueueVoice(packet);
        }
    }

    /// @brief Tags a local Opus frame and sends it around the ring.
    void sendVoice(std::string_view opus, bool soundboard) {
        const std::lock_guard lock(mutex);
        if (!running() || !voice.canTransmit(soundboard))
            return;
        // DTX frames distinguish intentional silence from a lost datagram at the receiver.
        auto& sequence = soundboard ? soundSequence : voiceSequence;
        forwardVoice(makeVoicePacket(origin, ++sequence, opus, soundboard));
    }

    /// @brief Deduplicates a received voice packet before relaying and playing it.
    void receiveVoice(int via, std::string_view packet) {
        const auto frame = parseVoicePacket(packet);
        if (!frame || frame->origin == origin)
            return;
        const std::lock_guard lock(mutex);
        auto& history = frame->soundboard ? soundHistory : voiceHistory;
        if (!running() || !history.accept(frame->origin, frame->sequence))
            return;
        forwardVoice(packet, via);
        voice.receive(*frame);
    }

    bool running() const {
        return WaitForSingleObject(stop, 0) == WAIT_TIMEOUT;
    }

    /// @brief Refreshes room state when a neighboring QUIC connection changes.
    void updateInput(int user, bool connectionChanged) {
        const std::lock_guard lock(mutex);
        if (!connectionChanged) {
            updateVoiceLocked();
            return;
        }
        const auto link = links.find(user);
        if (link != links.end()) {
            if (!link->second->channel.connected) {
                link->second->channelsReady = false;
                link->second->filesReady = false;
                link->second->screenReady = false;
                link->second->sentChannels.clear();
            } else if (link->second->channel.enqueue(profile + "\nc1 hello\nf1 hello\ns1 hello")) {
                if (!leaveDeadline) {
                    link->second->channel.enqueue(livenessFrame(false));
                }
                announcePresenceLocked(Clock::now());
                std::string avatars;
                const auto sendAvatar = [&](const std::string& author) {
                    if (const auto jpeg = window.avatarForOrigin(author)) {
                        if (avatars.size() >= 12 * 1024) {
                            link->second->channel.enqueue(avatars);
                            avatars.clear();
                        }
                        avatars += "p5 " + author + ' ' + encodeFileBytes(*jpeg) + '\n';
                    }
                };
                sendAvatar(origin);
                for (const auto& entry : activeParticipants)
                    sendAvatar(entry.second.origin);
                if (!avatars.empty())
                    link->second->channel.enqueue(avatars);
                syncChannelsLocked();
                files.announce();
            }
        }
        updateInputLocked();
    }

    bool sendScreenControl(int via, const std::string& frame) {
        const std::lock_guard lock(mutex);
        const auto link = links.find(via);
        return running() && link != links.end() && link->second->screenReady &&
               link->second->channel.enqueue(frame);
    }

    void broadcastScreen(int via, const std::string& frame) {
        const std::lock_guard lock(mutex);
        if (!running())
            return;
        for (const auto& [id, link] : links) {
            if (id != via && link->screenReady)
                link->channel.enqueue(frame);
        }
    }

    void sendScreenFrame(int via, std::string_view viewer, std::string frame) {
        const std::lock_guard lock(mutex);
        const auto link = links.find(via);
        if (running() && link != links.end() && link->second->screenReady) {
            link->second->channel.enqueueScreen(viewer, std::move(frame));
        }
    }

    void receiveScreenFrame(int via, std::string frame) {
        const std::lock_guard lock(mutex);
        const auto link = links.find(via);
        if (running() && link != links.end() && link->second->screenReady) {
            screen.receiveFrame(via, std::move(frame));
        }
    }

    /// @brief Looks up metrics for the direct hop carrying a screen stream.
    std::optional<LinkQuality> screenLinkQuality(int via) {
        const std::lock_guard lock(mutex);
        const auto link = links.find(via);
        return link == links.end() ? std::nullopt : link->second->channel.connectionQuality();
    }

    /// @brief Publishes recent direct link measurements to the chat window.
    void publishLinkQualityLocked() {
        std::vector<std::pair<int, LinkQuality>> samples;
        for (const auto& [id, link] : links) {
            if (const auto quality = link->channel.connectionQuality())
                samples.emplace_back(id, *quality);
        }
        window.setLinkQuality(std::move(samples));
    }

    bool sendFileFrame(int via, const std::string& frame) {
        const std::lock_guard lock(mutex);
        const auto link = links.find(via);
        return running() && link != links.end() && link->second->filesReady &&
               link->second->channel.enqueue(frame);
    }

    void broadcastFileFrame(int via, const std::string& frame) {
        const std::lock_guard lock(mutex);
        if (!running())
            return;
        for (auto& [id, link] : links) {
            if (id != via && link->filesReady)
                link->channel.enqueue(frame);
        }
    }

    /// @brief Sends changed channel state to neighbors that support it.
    void syncChannelsLocked() {
        const auto frames = window.channelFrames();
        if (frames.empty())
            return;
        for (auto& [id, link] : links) {
            if (link->channelsReady && link->sentChannels != frames && link->channel.enqueue(frames)) {
                link->sentChannels = frames;
            }
        }
    }

    /// @brief Applies recent presence data to the matching participant identity.
    void recordPresenceLocked(const RingPresence& presence, int via) {
        const auto& profile = presence.profile;
        const auto direct = links.find(profile.user);
        if (direct != links.end() && direct->second->channel.connected && !direct->second->origin.empty() &&
            direct->second->origin != profile.origin)
            return;

        auto& participant = activeParticipants[profile.user];
        if (participant.origin != profile.origin) {
            participant = {};
            participant.origin = profile.origin;
        }
        if (presence.sequence > participant.presenceSequence) {
            participant.name = profile.name;
            participant.lastSeen = Clock::now();
            participant.presenceSequence = presence.sequence;
            participant.via = via;
        }
        if (presence.microphoneMuted && presence.sequence > participant.microphoneSequence) {
            participant.microphoneMuted = *presence.microphoneMuted;
            participant.microphoneSequence = presence.sequence;
        }
        if (presence.inactive && presence.sequence > participant.activitySequence) {
            participant.inactive = *presence.inactive;
            participant.activity = presence.activity;
            participant.activitySequence = presence.sequence;
        }
        if (presence.pushToTalkHeld && presence.sequence > participant.talkSequence) {
            participant.pushToTalkHeld = *presence.pushToTalkHeld;
            participant.talkSequence = presence.sequence;
        }
    }

    std::string microphonePresenceLocked() {
        const auto number = ++sequence;
        history.accept(origin, number);
        return "p3 " + std::to_string(localUser) + ' ' + origin + ' ' + std::to_string(number) +
               (microphoneMuted ? " 1 " : " 0 ") + username;
    }

    std::string talkPresenceLocked() {
        const auto number = ++sequence;
        history.accept(origin, number);
        return "p6 " + std::to_string(localUser) + ' ' + origin + ' ' + std::to_string(number) +
               (localTalkHeld ? " 1 " : " 0 ") + username;
    }

    /// @brief Adopts an older room start timestamp and updates the local timer.
    bool mergeRoomStartLocked(std::int64_t startMs, std::int64_t nowMs) {
        if (roomStartMs && *roomStartMs <= startMs)
            return false;
        roomStartMs = startMs;
        const auto elapsed = std::chrono::milliseconds(std::max<std::int64_t>(0, nowMs - startMs));
        window.setRoomConnectedSince(Clock::now() - elapsed);
        return true;
    }

    /// @brief Starts the room timer when the first link comes up.
    void startRoomTimerLocked() {
        if (roomStartMs)
            return;
        const auto nowMs = unixTimeMs();
        mergeRoomStartLocked(nowMs, nowMs);
    }

    /// @brief Broadcasts local presence, activity, and the shared timer value.
    void announcePresenceLocked(Clock::time_point now) {
        startRoomTimerLocked();
        const auto number = ++sequence;
        history.accept(origin, number);
        const auto legacy =
            "p2 " + std::to_string(localUser) + ' ' + origin + ' ' + std::to_string(number) + ' ' + username;
        const auto microphone = microphonePresenceLocked();
        LASTINPUTINFO input{sizeof(input)};
        localInactive = GetLastInputInfo(&input) && GetTickCount() - input.dwTime >= 180000 &&
                        !window.spokeWithin(origin, 180s);
        localActivity = window.settings()->shareGameActivity ? foregroundGame() : std::string{};
        const auto activitySequence = ++sequence;
        history.accept(origin, activitySequence);
        forward(legacy + '\n' + microphone + "\np4 " + std::to_string(localUser) + ' ' + origin + ' ' +
                std::to_string(activitySequence) + (localInactive ? " 1 " : " 0 ") + localActivity + '\t' +
                username + '\n' + talkPresenceLocked() + "\nt1 " + std::to_string(*roomStartMs));
        nextPresence = now + presenceInterval;
        updateParticipantsLocked();
    }

    /// @brief Combines direct neighbors and relayed presence into one participant list.
    void updateParticipantsLocked() {
        using State = ChatWindow::ParticipantLink;
        std::map<int, ChatWindow::Participant> names;
        for (const auto& [id, participant] : activeParticipants) {
            names.emplace(id, ChatWindow::Participant{id, participant.name, participant.origin, false,
                                                      participant.microphoneMuted, participant.inactive,
                                                      participant.activity, participant.pushToTalkHeld,
                                                      State::Relayed});
        }
        for (const auto& [id, link] : links) {
            if (link->channel.cancelled || departed.count(link->origin))
                continue;
            const bool connected = link->channel.connected;
            const auto participant = activeParticipants.find(id);
            if (connected && !link->username.empty()) {
                const bool same =
                    participant != activeParticipants.end() && participant->second.origin == link->origin;
                names[id] = {id,
                             link->username,
                             link->origin,
                             false,
                             same && participant->second.microphoneMuted,
                             same && participant->second.inactive,
                             same ? participant->second.activity : std::string{},
                             same && participant->second.pushToTalkHeld,
                             State::Direct,
                             link->fingerprint};
            } else {
                const auto name = link->contact && !link->contact->peer.name.empty()
                                      ? link->contact->peer.name
                                      : "User-" + std::to_string(id);
                const auto member = names.try_emplace(id, ChatWindow::Participant{id, name, {}}).first;
                if (connected)
                    member->second.link = State::Direct;
                else if (direct || participant == activeParticipants.end() || participant->second.via == id) {
                    member->second.link =
                        !link->connectedOnce && link->negotiating() ? State::Connecting : State::Retrying;
                }
            }
        }
        std::vector<ChatWindow::Participant> participants{
            {localUser, username, origin, true, false, localInactive, localActivity}};
        for (auto& entry : names)
            participants.push_back(std::move(entry.second));
        window.setParticipants(std::move(participants));
    }

    /// @brief Maintains peer status independently of the tracker request loop.
    void maintainRoom() {
        do {
            const auto now = Clock::now();
            {
                const std::lock_guard lock(mutex);
                if (leaveDeadline) {
                    if (now >= *leaveDeadline) {
                        SetEvent(stop);
                        break;
                    }
                    continue;
                }
                const auto connected = std::any_of(links.begin(), links.end(), [](const auto& entry) {
                    return entry.second->channel.connected && !entry.second->channel.cancelled;
                });
                const bool refreshLinks = now >= nextVoiceLossSample;
                if (refreshLinks) {
                    std::optional<int> loss;
                    for (const auto& [id, link] : links) {
                        if (link->channel.voiceReady())
                            loss = std::max(loss, link->channel.sampleVoiceLoss());
                    }
                    voice.setPacketLossEstimate(loss);
                    publishLinkQualityLocked();
                    nextVoiceLossSample = now + 2s;
                }
                if (connected && now >= nextPresence)
                    announcePresenceLocked(now);
                if (connected) {
                    if (now >= nextHeartbeat) {
                        forward(livenessFrame(false));
                        nextHeartbeat = now + heartbeatInterval;
                    }
                    if (refreshLinks)
                        syncChannelsLocked();
                    sendContactCodesLocked();
                }
                bool expired = false;
                for (auto it = activeParticipants.begin(); it != activeParticipants.end();) {
                    const auto timeout =
                        it->second.heartbeatSequence ? heartbeatTimeout : legacyPresenceTimeout;
                    if (now - it->second.lastSeen >= timeout) {
                        it = activeParticipants.erase(it);
                        expired = true;
                    } else {
                        ++it;
                    }
                }
                if (expired)
                    updateParticipantsLocked();
                for (auto it = departed.begin(); it != departed.end();) {
                    if (now >= it->second)
                        it = departed.erase(it);
                    else
                        ++it;
                }
                for (auto it = contactRoutes.begin(); it != contactRoutes.end();) {
                    if (now >= it->second.expires)
                        it = contactRoutes.erase(it);
                    else
                        ++it;
                }
            }
        } while (WaitForSingleObject(stop, 250) == WAIT_TIMEOUT);
    }

    /// @brief Waits until the next network refresh or a link signals a topology update.
    void waitForSync(DWORD interval) {
        const HANDLE events[]{stop, updates};
        WaitForMultipleObjects(2, events, FALSE, interval);
    }

    /// @brief Derives room status from the current connected and negotiating links.
    void updateInputLocked() {
        const auto connected = std::any_of(links.begin(), links.end(), [](const auto& entry) {
            return entry.second->channel.connected && !entry.second->channel.cancelled;
        });
        const auto connecting = std::any_of(links.begin(), links.end(),
                                            [](const auto& entry) { return entry.second->negotiating(); });
        using Connection = ChatWindow::RoomConnection;
        if (running() && connected)
            startRoomTimerLocked();
        auto state = !running()                          ? Connection::LocalOnly
                     : connected                         ? Connection::Connected
                     : connecting                        ? Connection::Connecting
                     : slowWaiting || serviceUnreachable ? Connection::LocalOnly
                                                         : Connection::Searching;
        if (direct && running() && !connected && !links.empty()) {
            const auto& link = *links.begin()->second;
            if (link.connectedOnce)
                state = Connection::Reconnecting;
            else if (link.udpReady)
                state = Connection::Securing;
        }
        window.setRoomConnection(state);
        publishLinkQualityLocked();
        updateParticipantsLocked();
        updateVoiceLocked();
    }

    /// @brief Enables voice when at least one link can send voice datagrams.
    void updateVoiceLocked() {
        const auto voiceConnected = std::any_of(
            links.begin(), links.end(), [](const auto& entry) { return entry.second->channel.voiceReady(); });
        voice.setConnected(running() && voiceConnected);
    }

    /// @brief Collects link endpoint and retry changes to report to the tracker.
    std::string collectUpdates() {
        const std::lock_guard lock(mutex);
        std::string updates;
        for (const auto& [id, link] : links) {
            const auto endpoint = link->update();
            if (endpoint.empty())
                continue;
            if (!updates.empty())
                updates += '\n';
            updates += std::to_string(id) + ' ' + link->key + ' ' + endpoint;
        }
        return updates;
    }

    /// @brief Applies a new neighbor list and selects the next polling interval.
    DWORD reconcile(const std::map<int, Peer>& peers) {
        std::vector<std::unique_ptr<Link>> retired;
        bool negotiating = false;
        bool connected = false;
        bool newNeighbor = false;

        {
            const std::lock_guard lock(mutex);
            for (const auto& entry : peers) {
                if (links.find(entry.first) == links.end())
                    newNeighbor = true;
            }

            for (auto it = links.begin(); it != links.end();) {
                const auto peer = peers.find(it->first);
                if (peer != peers.end() && it->second->key == peer->second.key) {
                    ++it;
                    continue;
                }
                it->second->cancel();
                retired.push_back(std::move(it->second));
                it = links.erase(it);
            }

            for (const auto& [id, peer] : peers) {
                auto& link = links[id];
                if (!link) {
                    console.printStatus("Found a participant in the room.");
                    const auto role = localUser < id ? ChatRole::Listen : ChatRole::Connect;
                    link = std::make_unique<Link>(
                        api, console, role, id, peer.key,
                        role == ChatRole::Listen ? fingerprint : peer.fingerprint, peer.fingerprint,
                        [this](int via, std::string_view frame) { receive(via, frame); },
                        [this](int via, std::string_view frame) { receiveVoice(via, frame); },
                        [this](int via, std::string frame) { receiveScreenFrame(via, std::move(frame)); },
                        [this, id](bool connectionChanged) { updateInput(id, connectionChanged); }, updates);
                }
                if (peer.candidates)
                    link->setPeer(*peer.candidates);
                negotiating = negotiating || link->negotiating();
                connected = connected || link->channel.connected;
            }
            updateInputLocked();
        }

        if (connected) {
            waitingSince.reset();
            slowWaiting = false;
            return negotiating ? 5000 : 15000;
        }

        const auto now = Clock::now();
        if (!waitingSince || newNeighbor) {
            waitingSince = now;
            slowWaiting = false;
        }
        if (now - *waitingSince < 60s)
            return 5000;
        if (!slowWaiting.exchange(true)) {
            console.printStatus(
                "No direct connection yet. Staying in the room and checking every 15 seconds.");
            const std::lock_guard lock(mutex);
            updateInputLocked();
        }
        return 15000;
    }

    /// @brief Refreshes the tracker state and reconciles the ring until the room closes.
    void sync() {
        unsigned int failures = 0;
        while (running()) {
            const auto response = tracker->post(path + L"/ring-sync", collectUpdates(), token);
            DWORD interval = 5000;
            if (response.status == 200) {
                const auto peers = parsePeers(response.body, localUser);
                if (!peers) {
                    console.printStatus("The room service returned invalid participant data.");
                    status = 1;
                    break;
                }
                failures = 0;
                serviceUnreachable = false;
                if (running())
                    interval = reconcile(*peers);
            } else if (response.status >= 400 && response.status < 500 && response.status != 429) {
                console.printStatus(response.status == 410 ? "The room session expired."
                                                           : "Could not refresh the participant list.");
                status = 1;
                break;
            } else if (++failures >= 3) {
                if (failures == 3) {
                    console.printStatus("Cannot reach the room service. Retrying in 10 seconds.");
                    serviceUnreachable = true;
                    const std::lock_guard lock(mutex);
                    updateInputLocked();
                }
                interval = 10000;
            }
            waitForSync(interval);
        }
        disconnect();
        tracker->post(path + L"/ring-leave", {}, token);
    }

    /// @brief Adds an authenticated contact with a dedicated UDP and QUIC link.
    void addDirectLink(std::shared_ptr<const DirectContact> contact, int user) {
        const auto role = localUser < user ? ChatRole::Listen : ChatRole::Connect;
        links.emplace(user,
                      std::make_unique<Link>(
                          api, console, role, user, contact->punchKey, contact->peer.invite.fingerprint,
                          contact->peer.invite.fingerprint,
                          [this](int via, std::string_view frame) { receive(via, frame); },
                          [this](int via, std::string_view frame) { receiveVoice(via, frame); },
                          [this](int via, std::string frame) { receiveScreenFrame(via, std::move(frame)); },
                          [this, user](bool changed) { updateInput(user, changed); }, updates, contact));
    }

    /// @brief Maintains direct links and attaches accepted guests without a tracker.
    void syncDirect() {
        if (running()) {
            {
                const std::lock_guard lock(mutex);
                addDirectLink(std::make_shared<const DirectContact>(*direct),
                              direct->remoteUser ? direct->remoteUser : 3 - localUser);
                updateInputLocked();
            }
            while (running()) {
                auto invitations = window.takeDirectLinks();
                std::vector<std::unique_ptr<Link>> retired;
                {
                    const std::lock_guard lock(mutex);
                    for (auto it = links.begin(); it != links.end();) {
                        if (!it->second->finished) {
                            ++it;
                            continue;
                        }
                        status = static_cast<int>(it->second->directResult);
                        activeParticipants.erase(it->first);
                        retired.push_back(std::move(it->second));
                        it = links.erase(it);
                    }
                    for (auto& invitation : invitations) {
                        const int user = invitation.remoteUser;
                        if (!invitation.joinsExistingChat || user <= 0 || user == localUser ||
                            links.count(user) || activeParticipants.count(user) ||
                            std::any_of(links.begin(), links.end(), [&](const auto& entry) {
                                return entry.second->fingerprint == invitation.peer.invite.fingerprint;
                            }))
                            continue;
                        addDirectLink(std::make_shared<const DirectContact>(std::move(invitation)), user);
                    }
                    if (links.empty())
                        break;
                    if (!retired.empty() || !invitations.empty())
                        updateInputLocked();
                }
                retired.clear();
                waitForSync(500);
            }
        }
        disconnect();
    }

    /// @brief Cancels all links and publishes the disconnected room state.
    void disconnect() {
        SetEvent(stop);
        std::map<int, std::unique_ptr<Link>> retired;
        {
            const std::lock_guard lock(mutex);
            for (auto& entry : links)
                entry.second->cancel();
            retired.swap(links);
            updateInputLocked();
        }
        retired.clear();
    }

    const QUIC_API_TABLE& api;
    const std::wstring& path;
    const std::string& roomKey;
    const std::string& token;
    const int localUser;
    const std::string& fingerprint;
    const std::string& username;
    ChatWindow& window;
    const DirectContact* direct;
    const Tracker* tracker;
    ChatConsole console;
    const HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE updates = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::mutex mutex;
    std::map<int, std::unique_ptr<Link>> links;
    const std::string origin = makeMessageOrigin();
    RoomFiles files{window,
                    roomKey,
                    origin,
                    [this](int via, const std::string& frame) { return sendFileFrame(via, frame); },
                    [this](int via, const std::string& frame) { broadcastFileFrame(via, frame); },
                    [this](const std::string& message, std::string_view channel) {
                        if (!submitLine(message, channel) && running())
                            window.setStatus("Could not post the attachment to that channel.");
                    },
                    [this](const std::wstring& path, int gainDb) {
                        if (running() && !voice.playSound(path, gainDb)) {
                            window.setStatus(
                                "Sound could not play. Check the audio file and microphone mute.");
                        }
                    }};
    RoomScreen screen{window,
                      origin,
                      [this](int via, const std::string& frame) { return sendScreenControl(via, frame); },
                      [this](int via, const std::string& frame) { broadcastScreen(via, frame); },
                      [this](int via, std::string_view viewer, std::string frame) {
                          sendScreenFrame(via, viewer, std::move(frame));
                      },
                      [this](int via) { return screenLinkQuality(via); }};
    const std::string profile = "p1 " + std::to_string(localUser) + ' ' + origin + ' ' + username;
    RingHistory history;
    RingHistory livenessHistory;
    VoiceHistory voiceHistory;
    VoiceHistory soundHistory;
    VoiceChat voice;
    std::uint64_t sequence = 0;
    std::uint64_t heartbeatSequence = 0;
    std::uint64_t voiceSequence = 0;
    std::uint64_t soundSequence = 0;
    bool microphoneMuted = false;
    bool localTalkHeld = false;

    struct ActiveParticipant {
        std::string name;
        std::string origin;
        Clock::time_point lastSeen;
        int via = 0;
        std::uint64_t presenceSequence = 0;
        std::uint64_t heartbeatSequence = 0;
        std::uint64_t microphoneSequence = 0;
        bool microphoneMuted = false;
        std::uint64_t activitySequence = 0;
        bool inactive = false;
        std::string activity;
        std::uint64_t talkSequence = 0;
        bool pushToTalkHeld = false;
    };

    std::map<int, ActiveParticipant> activeParticipants;

    struct ContactRoute {
        std::string requester;
        std::string responder;
        int previous;
        Clock::time_point expires;
    };

    std::map<std::string, ContactRoute, std::less<>> contactRoutes;
    std::map<std::string, Clock::time_point, std::less<>> departed;
    bool localInactive = false;
    std::string localActivity;
    Clock::time_point nextPresence{};
    Clock::time_point nextHeartbeat{};
    std::optional<Clock::time_point> leaveDeadline;
    Clock::time_point nextVoiceLossSample{};
    std::optional<std::int64_t> roomStartMs;
    std::optional<Clock::time_point> waitingSince;
    std::atomic<bool> slowWaiting{false};
    std::atomic<bool> serviceUnreachable{false};
    int status = 0;
};

} // namespace

int runMeshRoom(const QUIC_API_TABLE& api, const Tracker& tracker, const std::wstring& path,
                const std::string& roomKey, const std::string& token, int localUser,
                const std::string& fingerprint, const std::string& username, ChatWindow& window) {
    RoomChat room(api, path, roomKey, token, localUser, fingerprint, username, window, nullptr, &tracker);
    return room.run();
}

DirectRoomResult runDirectRoom(const QUIC_API_TABLE& api, const DirectContact& contact,
                               const std::string& username, ChatWindow& window) {
    const int localUser = contact.localUser ? contact.localUser : contact.acceptPacket.empty() ? 2 : 1;
    const auto key = roomCodeKey("DIRECT-" + contact.peer.invite.fingerprint);
    const std::wstring path(key.begin(), key.end());
    const std::string noToken;
    RoomChat room(api, path, key, noToken, localUser, contact.localFingerprint, username, window, &contact);
    return static_cast<DirectRoomResult>(room.run());
}

} // namespace pearsonal::quic
