#pragma once

#include "chat/room_channels.hpp"
#include "contacts/contact_invite.hpp"

#include <cstdint>
#include <array>
#include <atomic>
#include <ctime>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pearsonal {

struct ProfileCrop {
    float zoom = 1.0f;
    float x = 0.5f;
    float y = 0.5f;
};

struct AppPalette {
    std::uint32_t backgroundColor = 0x141619;
    std::uint32_t panelColor = 0x202328;
    std::uint32_t accentColor = 0x8eb5a0;
    std::uint32_t controlHoverColor = 0x373d46;
    std::uint32_t primaryHoverColor = 0xa5c6b3;
    std::uint32_t rowHoverColor = 0x303b37;

    auto colors() const {
        return std::array{backgroundColor,   panelColor,        accentColor,
                          controlHoverColor, primaryHoverColor, rowHoverColor};
    }
};

inline constexpr AppPalette classicPalette{0x101314, 0x1a1f1f, 0x8fd1b0, 0x343939, 0x9fd7bb, 0x304540};

struct AppearancePreset {
    std::string name;
    AppPalette palette;
};

struct NotificationSoundSettings {
    bool enabled = true;
    int volume = 100;
};

struct AppSettings : AppPalette {
    NotificationSoundSettings mentionSound;
    NotificationSoundSettings invitationSound;
    NotificationSoundSettings joinSound;
    std::string microphone;
    std::string speakers;
    bool bypassMicrophoneEffects = true;
    int microphoneGainDb = 0;
    int playbackGainDb = 0;
    int voiceBitrate = 32;
    int noiseReduction = 70;
    bool pushToTalk = false;
    int pushToTalkKey = 0x77; // Windows virtual-key code for F8.
    int textSize = 17;
    int voicePacketLoss = 5;
    bool automaticVoicePacketLoss = true;
    int voiceComplexity = 10;
    bool voiceDtx = true;
    std::vector<AppearancePreset> appearancePresets{{"Classic Green", classicPalette}};
    bool shareGameActivity = false;
    std::string profileImage;
    std::string profileName;
    ProfileCrop profileCrop;
    bool autoDownloadChatImages = true;
    int autoDownloadImageLimitMb = 10;
    bool confirmLobbyRemoval = true;
    std::string customTrackerUrl;
    std::map<std::string, int, std::less<>> soundboardGainsDb;

    /// @brief Returns the saved gain for a clip, defaulting to unity.
    int soundboardGainDb(std::string_view hash) const {
        const auto gain = soundboardGainsDb.find(hash);
        return gain == soundboardGainsDb.end() ? 0 : gain->second;
    }
};

struct AudioEndpoint {
    std::string id;
    std::string name;
};

struct AudioEndpoints {
    std::vector<AudioEndpoint> microphones;
    std::vector<AudioEndpoint> speakers;
};

struct SavedRoom {
    std::string code;
    std::string name;
    std::string protectedPassword;
    bool saveChatHistory = true;
};

struct LobbyHistory {
    std::string username;
    std::vector<SavedRoom> rooms;
};

struct ChatMessage {
    std::string text;
    std::optional<std::time_t> recordedAt;
    bool localOnly = false;
    std::optional<std::uint64_t> historyIndex;
    std::string sender;
    std::string senderOrigin;
};

struct ChatSearchResult {
    std::string channel;
    std::uint64_t index;
    std::string excerpt;
};

struct RoomMessagePage {
    std::vector<ChatMessage> messages;
    std::uint64_t olderMessageIndex = 0;
    bool skippedMessages = false;
};

/// @brief Reads local preferences and fills in defaults for missing values.
AppSettings loadSettings();
/// @brief Replaces the local settings file with the supplied preferences.
bool saveSettings(const AppSettings& settings);
/// @brief Loads saved rooms and the last profile name.
LobbyHistory loadLobbyHistory();
/// @brief Updates the latest room list under the history file lock.
bool updateLobbyHistory(LobbyHistory& history, const std::function<void(LobbyHistory&)>& edit);
/// @brief Loads the saved contact list from local storage.
std::vector<SavedContact> loadContacts();
/// @brief Edits the latest contact list and updates the caller's copy after saving.
bool updateContacts(std::vector<SavedContact>& contacts,
                    const std::function<void(std::vector<SavedContact>&)>& edit);
/// @brief Normalizes a room code for use as a storage key.
std::string roomCodeKey(std::string_view code);
/// @brief Checks whether a key identifies a room or a direct chat.
bool validRoomKey(std::string_view key);
/// @brief Protects a room password for the current Windows user.
std::optional<std::string> protectRoomPassword(std::string_view code, std::string_view password);
/// @brief Recovers the saved password for a room from local storage.
bool readRoomPassword(std::string_view code, std::string& password);
/// @brief Reads the channel snapshot for a room.
std::optional<RoomChannels> loadRoomChannels(std::string_view code);
/// @brief Merges incoming channel records with the saved snapshot.
std::optional<RoomChannels> updateRoomChannels(std::string_view code, const RoomChannels& incoming);
/// @brief Loads a page of messages before the requested history index.
std::optional<RoomMessagePage> loadRoomMessages(std::string_view code, std::uint64_t before = 0,
                                                std::string_view channel = generalChannel);
/// @brief Appends a message to disk when local history is enabled.
bool appendRoomMessage(std::string_view code, std::string_view message,
                       std::optional<std::time_t> recordedAt = std::nullopt,
                       std::string_view channel = generalChannel, bool localOnly = false,
                       std::string_view senderOrigin = {});
/// @brief Stores a participant thumbnail for later use in chat history.
bool saveRoomAvatar(std::string_view code, std::string_view origin, std::string_view jpeg);
/// @brief Loads the saved thumbnail for a participant in a room.
std::optional<std::string> loadRoomAvatar(std::string_view code, std::string_view origin);
/// @brief Searches saved room messages and attachment names.
std::vector<ChatSearchResult> searchRoomMessages(std::string_view code,
                                                 const std::vector<RoomChannel>& channels,
                                                 std::string_view query, const std::atomic<bool>& cancelled);
/// @brief Removes local messages saved for a room.
bool deleteRoomMessages(std::string_view code);
/// @brief Removes a channel's messages from local history.
bool deleteChannelMessages(std::string_view code, std::string_view channel);
/// @brief Lists capture and playback devices reported by Windows.
AudioEndpoints listAudioEndpoints();

} // namespace pearsonal
