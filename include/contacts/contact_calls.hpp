#pragma once

#include "contacts/contact_invite.hpp"

#include <chrono>
#include <future>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pearsonal::quic {

class PunchLink;
struct RoomEndpoint;

/// @brief Converts a contact's advertised addresses into UDP connection candidates.
std::vector<RoomEndpoint> contactEndpoints(const ContactInvite& invite);

struct DirectContact {
    SavedContact peer;
    std::shared_ptr<PunchLink> link;
    std::string localFingerprint;
    std::string punchKey;
    std::string acceptPacket;
    int localUser = 0;
    int remoteUser = 0;
    bool joinsExistingChat = false;
    bool incoming = false;
};

struct ContactPresence {
    bool active = false;
    std::optional<std::time_t> activeSince;
    std::optional<std::time_t> lastSeen;
};

class ContactCalls {
public:
    /// @brief Processes contact presence, pending calls, and background lookup results.
    void tick(const std::vector<SavedContact>& contacts, bool inLobby, bool inDirectChat = false);
    /// @brief Requests an invite code using the current UDP endpoints.
    void requestInvite();
    /// @brief Discovers a contact address without copying a code to the clipboard.
    void ensurePublicInvite();
    /// @brief Returns a completed invite code and clears the pending result.
    std::optional<std::string> takeInviteCode();
    /// @brief Starts an outgoing call to a saved contact.
    void dial(const SavedContact& peer, int localUser = 0, std::string roomCode = {});

    std::string_view invitedRoom() const {
        return call ? std::string_view(call->roomCode) : std::string_view{};
    }

    std::optional<std::string> takeRoomInvitation() {
        return std::exchange(roomInvitation, std::nullopt);
    }

    /// @brief Accepts the current incoming contact request.
    void accept();
    /// @brief Declines an incoming request or cancels an outgoing call.
    void dismiss();

    /// @brief Returns the contact associated with the current request, if any.
    const SavedContact* currentPeer() const {
        return call ? &call->peer : nullptr;
    }

    /// @brief Reports whether the current request came from another contact.
    bool incoming() const {
        return call && call->incoming;
    }

    /// @brief Reports whether the contact acknowledged the outgoing request.
    bool delivered() const {
        return call && call->delivered;
    }

    std::string_view callId() const {
        return call ? std::string_view(call->id) : std::string_view{};
    }

    int remainingSeconds() const;

    bool accepting() const {
        return call && call->accepting;
    }

    bool groupInvitation() const {
        return call && call->joinsExistingChat;
    }

    /// @brief Reports whether local endpoint discovery is still running.
    bool lookingUp() const {
        return lookup.valid();
    }

    /// @brief Returns the most recent presence information for a contact.
    ContactPresence presence(const SavedContact& contact) const;

    /// @brief Returns contact timestamps waiting to be saved.
    const std::unordered_map<std::string, std::time_t>& pendingSightings() const {
        return sightings;
    }

    /// @brief Clears timestamps after the contact list has been updated.
    void clearSightings() {
        sightings.clear();
    }

    /// @brief Removes a pending timestamp for a deleted contact.
    void discardSighting(const std::string& fingerprint) {
        sightings.erase(fingerprint);
    }

    /// @brief Clears cached presence so the contact can be checked again.
    void resetPresence(const std::string& fingerprint);

    /// @brief Returns the latest contact or invitation status for the lobby.
    const std::string& status() const {
        return feedback;
    }

    /// @brief Hands an accepted call over to the room connection code.
    std::optional<DirectContact> takeConnection();

    const std::optional<ContactInvite>& publicInvite() const {
        return ownInvite;
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Transport;

    struct Lookup {
        std::shared_ptr<Transport> transport;
        std::optional<ContactInvite> invite;
    };

    struct Call {
        SavedContact peer;
        std::string id;
        Clock::time_point deadline;
        bool incoming;
        bool delivered = false;
        bool modern = false;
        bool accepting = false;
        bool joinsExistingChat = false;
        Clock::time_point legacyAfter{};
        int localUser = 0;
        int remoteUser = 0;
        std::optional<ContactInvite> candidate;
        std::shared_ptr<PunchLink> punch;
        std::string offer;
        std::string roomCode;
    };

    struct Probe {
        std::time_t activeSince = 0;
        Clock::time_point lastReply{};
        std::string lastProbeId;
    };

    /// @brief Starts asynchronous discovery of reachable UDP endpoints.
    void startLookup();
    void prepareCall();
    /// @brief Sends a signed contact message to the selected peer.
    void send(char kind, const ContactInvite& peer, std::string_view id);
    /// @brief Builds and authenticates a contact protocol message.
    std::string packet(char kind, const ContactInvite& peer, std::string_view id,
                       std::string_view payload = {}) const;
    /// @brief Verifies and handles a contact protocol datagram.
    void receive(const std::vector<SavedContact>& contacts, std::uintptr_t socket, bool inLobby);
    /// @brief Prepares the direct connection parameters for an accepted call.
    void connect(Call active, bool accepting);

    std::shared_ptr<Transport> transport;
    std::optional<ContactInvite> ownInvite;
    std::optional<std::string> clipboardCode;
    std::optional<Call> call;
    std::optional<Call> dismissed;
    std::optional<Call> approved;
    std::unordered_map<std::string, Clock::time_point> completed;
    std::optional<DirectContact> ready;
    std::optional<std::string> roomInvitation;
    std::unordered_map<std::string, Probe> probes;
    std::unordered_map<std::string, std::time_t> sightings;
    std::string probeId;
    std::string feedback;
    Clock::time_point nextLookup{};
    Clock::time_point nextProbe{};
    Clock::time_point nextCall{};
    bool copyRequested = false;
    std::future<Lookup> lookup;
    std::future<std::pair<std::shared_ptr<PunchLink>, std::optional<ContactInvite>>> callLookup;
    std::string lookupCallId;
};

} // namespace pearsonal::quic
