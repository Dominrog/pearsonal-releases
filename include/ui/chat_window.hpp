#pragma once

#include "chat/file_sharing.hpp"
#include "media/screen_share.hpp"
#include "app/settings.hpp"
#include "contacts/contact_calls.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pearsonal {

/// @brief Synchronizes room state between the desktop UI and background workers.
class ChatWindow {
public:
    enum class RoomConnection { Searching, Connecting, Securing, Connected, Reconnecting, LocalOnly };
    enum class ParticipantLink { Unknown, Direct, Relayed, Connecting, Retrying };

    struct Participant {
        int id;
        std::string name;
        std::string origin;
        bool self = false;
        bool microphoneMuted = false;
        bool inactive = false;
        std::string activity;
        bool pushToTalkHeld = false;
        ParticipantLink link = ParticipantLink::Unknown;
        std::string fingerprint;

        bool operator==(const Participant& other) const {
            return id == other.id && name == other.name && origin == other.origin && self == other.self &&
                   microphoneMuted == other.microphoneMuted && inactive == other.inactive &&
                   activity == other.activity && pushToTalkHeld == other.pushToTalkHeld &&
                   link == other.link && fingerprint == other.fingerprint;
        }
    };

    struct ParticipantAudio {
        int volumeDb = 0;
        bool muted = false;
        int soundboardVolumeDb = 0;
    };

    struct RoomRequest {
        std::string code;
        std::string username;
        std::string password;
        bool rememberPassword = false;
        std::optional<quic::DirectContact> contact;
        std::shared_ptr<const AppSettings> roomSettings;
    };

    struct ContactExchange {
        bool response = false;
        std::string id;
        std::string peerOrigin;
        ContactInvite invite;
    };

    struct Transcript {
        std::vector<ChatMessage> messages;
        std::uint64_t olderMessageIndex = 0;
        bool historyReadFailed = false;
        bool historyWriteFailed = false;
        std::optional<std::size_t> firstUnread;
    };

    struct View : Transcript {
        size_t revision = 0;
        std::uint64_t mentionNotifications = 0;
        bool connected = false;
        RoomConnection roomConnection = RoomConnection::Searching;
        std::optional<std::chrono::steady_clock::time_point> roomConnectedSince;
        bool ready = false;
        bool joining = false;
        bool direct = false;
        bool directInvitations = false;
        int localUser = 0;
        bool muted = false;
        std::string context;
        std::string roomCode;
        std::string lobbyStatus;
        std::string updateVersion;
        std::string status;
        std::vector<RoomChannel> channels;
        std::string activeChannel;
        std::string mainChannel;
        std::unordered_map<std::string, std::size_t> unreadChannels;
        std::vector<Participant> participants;
        std::vector<std::pair<int, LinkQuality>> linkQuality;
        std::vector<SharedFileView> files;
        std::string fileStatus;
        ScreenView screen;
        LobbyHistory history;
    };

    explicit ChatWindow(bool roomMode = false);

    /// @brief Reports whether the app was started in room mode.
    bool hasRoomForm() const {
        return roomMode;
    }

    /// @brief Updates the status displayed on the start screen.
    void setLobbyStatus(std::string status);
    bool confirmUpdate(std::string version);
    void answerUpdate(bool install);
    /// @brief Enables room requests after startup completes.
    void enableLobby();
    /// @brief Clears room state and returns to the start screen.
    void showLobby(std::string status = {}, std::string code = {});
    /// @brief Loads a room and records the successful join in local room history.
    void enterRoom(std::string code, const std::string& username,
                   std::optional<std::string_view> passwordToRemember = std::nullopt,
                   bool forgetPassword = false);
    /// @brief Initializes local state for an accepted direct call.
    void enterDirectRoom(std::string key, std::string title);
    /// @brief Publishes the local participant ID and availability of guest invitations.
    void setDirectInvitations(int localUser, bool enabled);
    /// @brief Schedules attachment of an accepted guest to the active chat.
    bool queueDirectLink(std::string_view room, quic::DirectContact contact);
    /// @brief Hands pending guest links to the room network thread.
    std::vector<quic::DirectContact> takeDirectLinks();
    /// @brief Queues a contact code the user has chosen to share.
    bool shareContactCode(ContactExchange exchange);
    /// @brief Delivers a contact code received for this participant.
    void receiveContactCode(ContactExchange exchange);
    /// @brief Takes the pending contact codes in the requested direction.
    std::vector<ContactExchange> takeContactCodes(bool incoming);
    /// @brief Changes a saved room's local name or removes its saved entry.
    bool editSavedRoom(std::string_view code, std::optional<std::string> name);
    /// @brief Queues a validated lobby request for the networking thread.
    bool submitRoom(RoomRequest request);
    /// @brief Waits for the next lobby request or application shutdown.
    std::optional<RoomRequest> waitForRoom();
    /// @brief Asks the active room connection to close.
    void leaveRoom();
    /// @brief Marks the window closed and wakes the lobby and connection workers.
    void close();
    /// @brief Reports whether shutdown has been requested.
    bool isClosing() const;
    /// @brief Updates the title of a direct chat.
    void setContext(std::string context);
    /// @brief Displays the last nonempty line of a status update.
    void setStatus(std::string_view status);
    /// @brief Updates the connected flag for a direct chat.
    void setConnected(bool connected);
    /// @brief Updates the room connection state and its connected flag.
    void setRoomConnection(RoomConnection state);
    /// @brief Stores the shared start time for the connection timer.
    void setRoomConnectedSince(std::chrono::steady_clock::time_point start);
    /// @brief Replaces the participant snapshot and rebuilds the lookup by session identity.
    void setParticipants(std::vector<Participant> participants);
    /// @brief Publishes measurements for the current direct neighbors.
    void setLinkQuality(std::vector<std::pair<int, LinkQuality>> samples);
    /// @brief Caches a validated participant thumbnail and saves it for chat history.
    bool rememberAvatar(std::string origin, std::string jpeg);
    /// @brief Looks up a participant thumbnail in live state or saved history.
    std::shared_ptr<const std::string> avatarForOrigin(std::string_view origin,
                                                       bool includeHistory = false) const;
    /// @brief Returns the local audio preferences for a participant.
    ParticipantAudio participantAudio(int id) const;
    /// @brief Looks up playback preferences by the sender's session identity.
    ParticipantAudio participantAudioForOrigin(const std::string& origin) const;
    /// @brief Stores local mute and volume values for the active room session.
    void setParticipantAudio(int id, ParticipantAudio audio);
    /// @brief Records when the participant's last audible speech was heard.
    void noteSpeech(const std::string& origin);
    /// @brief Reports whether the participant recently produced audible speech.
    bool isSpeaking(const std::string& origin) const;
    /// @brief Checks whether speech was heard during the given time window.
    bool spokeWithin(const std::string& origin, std::chrono::milliseconds age) const;
    /// @brief Updates the room's local mute state.
    void setMicrophoneMuted(bool muted);
    /// @brief Sends a mute or unmute request to the active chat session.
    void requestMicrophoneMuted(bool muted);
    /// @brief Publishes shared file rows and transfer feedback to the UI.
    void setSharedFiles(std::vector<SharedFileView> files, std::string status);
    /// @brief Registers the handler for room file and soundboard actions.
    void setFileActions(std::function<void(FileAction, std::string, std::wstring)> actions);
    /// @brief Dispatches an action if the displayed room is still active.
    bool requestFileAction(std::string_view room, FileAction action, std::string hash = {},
                           std::wstring path = {});
    /// @brief Publishes the latest screen-sharing and playback state.
    void setRoomScreen(ScreenView screen);
    /// @brief Returns the frame for the picture-in-picture window's room and source.
    std::optional<std::shared_ptr<const ScreenFrame>>
    pictureInPictureFrame(std::string_view room, std::string_view source, bool preview) const;

    /// @brief Tells the capture worker whether the local preview is visible.
    void setScreenPreviewVisible(bool visible) {
        screenPreviewVisible = visible;
    }

    /// @brief Reports whether a local screen preview is currently visible.
    bool isScreenPreviewVisible() const {
        return screenPreviewVisible;
    }

    /// @brief Registers the handler for screen-sharing commands.
    void setScreenActions(std::function<void(ScreenCommand)> actions);
    /// @brief Dispatches a screen command if its room is still active.
    void requestScreenAction(std::string_view room, ScreenCommand command);
    /// @brief Adds a message to its channel and updates saved history and unread state.
    void addMessage(std::string_view sender, std::string_view text, std::string_view channel = generalChannel,
                    bool localOnly = false, bool own = false, std::string_view senderOrigin = {});
    /// @brief Tracks the visible transcript and clears its unread marker.
    void setVisibleChatChannel(std::string_view channel);
    /// @brief Prepends an older page to the current transcript.
    void loadOlderMessages();
    /// @brief Deletes the locally stored transcript of a saved room.
    bool deleteRoomChatHistory(std::string_view code);
    /// @brief Deletes local history for a channel and clears its cached transcript.
    bool deleteChannelChatHistory(std::string_view roomCode, std::string_view id);
    /// @brief Switches the visible transcript to an existing channel.
    bool selectChannel(std::string_view id);
    /// @brief Creates an unused channel and appends it to the room order.
    bool createChannel(std::string_view name);
    /// @brief Marks a channel as deleted when the room has another channel.
    bool removeChannel(std::string_view id);
    /// @brief Makes the selected channel the room's default.
    bool setMainChannel(std::string_view id);
    /// @brief Moves a channel before or after a target in the room order.
    bool moveChannel(std::string_view id, std::string_view target, bool afterTarget);
    /// @brief Applies and stores a channel change received from another participant.
    bool applyRemoteChannelChange(const ChannelChange& change);
    /// @brief Serializes the current channel state for synchronization.
    std::string channelFrames() const;
    /// @brief Returns the channel announcement needed before a message can be forwarded.
    std::optional<std::string> channelMessageHeader(std::string_view id) const;
    /// @brief Copies changed room state into the render thread's snapshot.
    bool refresh(View& output) const;
    /// @brief Registers a message handler for a channel-free chat.
    void setSender(std::function<bool(const std::string&)> send);
    /// @brief Registers a channel-aware sender for the active room.
    void setRoomSender(std::function<bool(const std::string&, std::string_view)> send);
    /// @brief Dispatches a valid message to the selected channel or direct chat.
    bool send(const std::string& message, std::string_view expectedChannel = {});
    /// @brief Returns an immutable snapshot of the current application preferences.
    std::shared_ptr<const AppSettings> settings() const;
    /// @brief Persists new preferences and publishes them to the application.
    bool applySettings(AppSettings settings);
    /// @brief Writes changes to the saved-room history preferences.
    bool applyRoomChatSettings(const std::unordered_map<std::string, bool>& changes);
    /// @brief Records press time on the same clock used by audio capture.
    void setPushToTalkPressed(bool pressed);

    /// @brief Reports whether the push-to-talk key is held.
    bool isPushToTalkPressed() const {
        return pushToTalkPressTime() != 0;
    }

    /// @brief Returns the press timestamp on the Windows audio clock.
    std::uint64_t pushToTalkPressTime() const {
        return pushToTalkSince;
    }

    /// @brief Updates whether microphone monitoring is running.
    void setMicrophoneTesting(bool testing) {
        microphoneTesting = testing;
    }

    /// @brief Reports whether the microphone is reserved for its local test.
    bool isMicrophoneTesting() const {
        return microphoneTesting;
    }

private:
    /// @brief Loads channel state and prepares a fresh room view.
    void prepareRoomLocked(std::string code, std::string title);
    /// @brief Loads the latest saved messages for a channel.
    Transcript readTranscript(std::string_view channel) const;
    /// @brief Moves the current transcript into the cache and opens another.
    void switchChannelLocked(std::string id);
    /// @brief Refreshes visible channels and selects a valid transcript.
    void publishChannelsLocked();
    /// @brief Applies and persists a proposed local channel change.
    bool saveChannelChangeLocked(const ChannelChange& change);
    /// @brief Persists a channel snapshot and refreshes the room view.
    bool saveChannelsLocked(RoomChannels updated);

    const bool roomMode;
    std::shared_ptr<const AppSettings> preferences;
    std::atomic<std::uint64_t> pushToTalkSince{0};
    std::atomic<bool> microphoneTesting{false};
    std::atomic<bool> screenPreviewVisible{false};
    mutable std::mutex viewMutex;
    std::condition_variable roomSubmitted;
    std::condition_variable updateAnswered;
    std::optional<bool> updateAnswer;
    bool closed = false;
    std::optional<RoomRequest> pendingRoom;
    std::vector<quic::DirectContact> pendingDirectLinks;
    std::vector<ContactExchange> incomingContactCodes;
    std::vector<ContactExchange> outgoingContactCodes;
    View view;
    RoomChannels roomChannels;
    bool followsMainChannel = true;
    std::string visibleChatChannel;
    std::unordered_map<std::string, Transcript> inactiveTranscripts;
    std::unordered_map<std::string, int> participantIds;
    std::unordered_map<std::string, std::shared_ptr<const std::string>> participantAvatars;
    mutable std::unordered_map<std::string, std::shared_ptr<const std::string>> historyAvatars;
    std::unordered_map<int, ParticipantAudio> audioByParticipant;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> lastSpeech;
    std::mutex senderMutex;
    std::function<bool(const std::string&, std::string_view)> sender;
    std::mutex fileActionMutex;
    std::function<void(FileAction, std::string, std::wstring)> fileActions;
    std::mutex screenActionMutex;
    std::function<void(ScreenCommand)> screenActions;
};

} // namespace pearsonal
