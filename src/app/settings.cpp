#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "app/settings.hpp"
#include "voice/audio_gain.hpp"
#include "chat/chat_attachment.hpp"
#include "chat/file_store.hpp"
#include "ui/profile_image.hpp"
#include "ui/push_to_talk.hpp"
#include "quic/lan.hpp"
#include "quic/mesh_channel.hpp"
#include "quic/ring_messages.hpp"

#include <windows.h>
#include <shlobj.h>
#include <wincrypt.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string_view>

namespace pearsonal {
namespace {

/// @brief Resolves a Pearsonal file beneath the current user's local app data.
std::filesystem::path localDataPath(const wchar_t* file) {
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)))
        return {};
    const std::filesystem::path directory(localAppData);
    CoTaskMemFree(localAppData);
    return directory / L"Pearsonal" / file;
}

/// @brief Writes a temporary file before atomically replacing the saved copy.
template <typename Write>
bool replaceLocalFile(const std::filesystem::path& path, std::ios::openmode mode, Write write) {
    if (path.empty())
        return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;

    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream output(temporary, mode | std::ios::trunc);
    if (!output)
        return false;
    const bool written = write(output);
    output.close();
    if (written && output &&
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::filesystem::remove(temporary, error);
    return false;
}

/// @brief Writes a temporary file before atomically replacing the saved copy.
bool replaceLocalFile(const std::filesystem::path& path, std::string_view contents) {
    return replaceLocalFile(path, std::ios::out,
                            [&](std::ofstream& output) { return static_cast<bool>(output << contents); });
}

} // namespace

AppSettings loadSettings() {
    const auto path = localDataPath(L"settings.txt");
    if (path.empty())
        return {};
    std::ifstream input(path);
    AppSettings settings;
    static_cast<AppPalette&>(settings) = classicPalette;
    bool hasAppearancePresets = false;
    int format = 0;
    int oldMicrophone = 100, oldPlayback = 100;
    if (!(input >> format) || (format != 1 && format != 2) ||
        !(input >> std::quoted(settings.microphone) >> std::quoted(settings.speakers) >> oldMicrophone >>
          oldPlayback >> settings.voiceBitrate >> settings.noiseReduction)) {
        return {};
    }
    if (format == 1) {
        bool oldVoiceProcessing = false, oldBackground = false;
        int functionKey = 0;
        if (!(input >> oldVoiceProcessing >> settings.pushToTalk >> oldBackground >> functionKey >>
              settings.textSize))
            return {};
        if (functionKey >= 1 && functionKey <= 12)
            settings.pushToTalkKey = VK_F1 + functionKey - 1;
    } else if (!(input >> settings.pushToTalk >> settings.pushToTalkKey >> settings.textSize))
        return {};
    settings.voicePacketLoss = 0;
    const auto legacyGainDb = [](int percent) {
        return percent <= 0 ? mutedGainDb
                            : std::clamp(static_cast<int>(std::lround(20.0 * std::log10(percent / 100.0))),
                                         mutedGainDb, maxGainDb);
    };
    settings.microphoneGainDb = legacyGainDb(oldMicrophone);
    settings.playbackGainDb = legacyGainDb(oldPlayback);
    std::string opusSection;
    int packetLoss = 0, complexity = 0;
    bool dtx = true;
    if (format == 2 && input >> opusSection && opusSection == "opus" &&
        input >> packetLoss >> complexity >> dtx) {
        settings.voicePacketLoss = std::clamp(packetLoss, 0, 20);
        settings.voiceComplexity = std::clamp(complexity, 0, 10);
        settings.voiceDtx = dtx;
        std::string section;
        while (input >> section) {
            if (section == "voice-auto-loss") {
                input >> settings.automaticVoicePacketLoss;
            } else if (section == "bypass-microphone-effects") {
                input >> settings.bypassMicrophoneEffects;
            } else if (section == "confirm-lobby-removal") {
                input >> settings.confirmLobbyRemoval;
            } else if (section == "tracker") {
                bool enabled = false;
                input >> enabled >> std::quoted(settings.customTrackerUrl);
                if (!enabled)
                    settings.customTrackerUrl.clear();
            } else if (section == "appearance-presets") {
                settings.appearancePresets.clear();
                hasAppearancePresets = true;
            } else if (section == "appearance-preset" && hasAppearancePresets) {
                std::string line;
                std::getline(input, line);
                std::istringstream row(line);
                AppearancePreset preset;
                auto& p = preset.palette;
                if (row >> std::quoted(preset.name) >> p.backgroundColor >> p.panelColor >> p.accentColor >>
                        p.controlHoverColor >> p.primaryHoverColor >> p.rowHoverColor &&
                    quic::validUsername(preset.name)) {
                    const auto colors = p.colors();
                    if (std::all_of(colors.begin(), colors.end(),
                                    [](auto color) { return color <= 0xffffff; }))
                        settings.appearancePresets.push_back(std::move(preset));
                }
            } else if (section == "colors") {
                std::uint32_t background, panel, accent;
                if (input >> background >> panel >> accent && background <= 0xffffff && panel <= 0xffffff &&
                    accent <= 0xffffff) {
                    settings.backgroundColor = background;
                    settings.panelColor = panel;
                    settings.accentColor = accent;
                }
            } else if (section == "hover-colors") {
                std::uint32_t control, primary, row;
                if (input >> control >> primary >> row && control <= 0xffffff && primary <= 0xffffff &&
                    row <= 0xffffff) {
                    settings.controlHoverColor = control;
                    settings.primaryHoverColor = primary;
                    settings.rowHoverColor = row;
                }
            } else if (section == "profile") {
                input >> std::quoted(settings.profileImage);
            } else if (section == "profile-name") {
                std::string name;
                if (input >> std::quoted(name) && quic::validUsername(name))
                    settings.profileName = std::move(name);
            } else if (section == "profile-crop") {
                ProfileCrop crop;
                if (input >> crop.zoom >> crop.x >> crop.y && std::isfinite(crop.zoom) &&
                    std::isfinite(crop.x) && std::isfinite(crop.y)) {
                    settings.profileCrop = {std::clamp(crop.zoom, 1.0f, 4.0f), std::clamp(crop.x, 0.0f, 1.0f),
                                            std::clamp(crop.y, 0.0f, 1.0f)};
                }
            } else if (section == "activity") {
                input >> settings.shareGameActivity;
            } else if (section == "gain-db") {
                int microphone, playback;
                if (input >> microphone >> playback) {
                    settings.microphoneGainDb = std::clamp(microphone, mutedGainDb, maxGainDb);
                    settings.playbackGainDb = std::clamp(playback, mutedGainDb, maxGainDb);
                }
            } else if (section == "mention-sound" || section == "invitation-sound" ||
                       section == "join-sound") {
                auto& sound = section == "mention-sound"      ? settings.mentionSound
                              : section == "invitation-sound" ? settings.invitationSound
                                                              : settings.joinSound;
                bool enabled = true;
                int volume = 100;
                if (input >> enabled >> volume)
                    sound = {enabled, std::clamp(volume, 0, 100)};
            } else if (section == "auto-images") {
                bool enabled = true;
                int limit = 10;
                if (input >> enabled >> limit) {
                    settings.autoDownloadChatImages = enabled;
                    settings.autoDownloadImageLimitMb = std::clamp(limit, 1, 100);
                }
            } else if (section == "sound-gain") {
                std::string hash;
                int gain;
                if (input >> hash >> gain && validFileHex(hash, 64)) {
                    settings.soundboardGainsDb.insert_or_assign(std::move(hash),
                                                                std::clamp(gain, mutedGainDb, maxGainDb));
                }
            } else {
                input.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            }
        }
    }
    constexpr AppPalette previousDefault{0x141619, 0x202328, 0x8ba9d5, 0x373d46, 0xa2bce0, 0x303b4b};
    if (settings.colors() == previousDefault.colors() ||
        (!hasAppearancePresets && settings.colors() == classicPalette.colors()))
        static_cast<AppPalette&>(settings) = AppPalette{};
    settings.voiceBitrate = std::clamp(settings.voiceBitrate, 16, 64);
    settings.noiseReduction = std::clamp(settings.noiseReduction, 0, 100);
    if ((settings.pushToTalkKey < VK_BACK || settings.pushToTalkKey > 0xFE) &&
        !pushToTalkMouseBinding(settings.pushToTalkKey))
        settings.pushToTalkKey = VK_F8;
    settings.textSize = std::clamp(settings.textSize, 14, 22);
    return settings;
}

bool saveSettings(const AppSettings& settings) {
    std::ostringstream output;
    output << "2\n"
           << std::quoted(settings.microphone) << '\n'
           << std::quoted(settings.speakers) << '\n'
           << std::lround(100.0f * amplitudeFromDb(settings.microphoneGainDb)) << ' '
           << std::lround(100.0f * amplitudeFromDb(settings.playbackGainDb)) << ' ' << settings.voiceBitrate
           << ' ' << settings.noiseReduction << ' ' << settings.pushToTalk << ' ' << settings.pushToTalkKey
           << ' ' << settings.textSize << '\n'
           << "opus " << settings.voicePacketLoss << ' ' << settings.voiceComplexity << ' '
           << settings.voiceDtx << '\n'
           << "voice-auto-loss " << settings.automaticVoicePacketLoss << '\n'
           << "bypass-microphone-effects " << settings.bypassMicrophoneEffects << '\n'
           << "confirm-lobby-removal " << settings.confirmLobbyRemoval << '\n'
           << "tracker " << !settings.customTrackerUrl.empty() << ' ' << std::quoted(settings.customTrackerUrl)
           << '\n'
           << "colors " << settings.backgroundColor << ' ' << settings.panelColor << ' '
           << settings.accentColor << '\n'
           << "hover-colors " << settings.controlHoverColor << ' ' << settings.primaryHoverColor << ' '
           << settings.rowHoverColor << '\n'
           << "profile " << std::quoted(settings.profileImage) << '\n'
           << "profile-name " << std::quoted(settings.profileName) << '\n'
           << "profile-crop " << settings.profileCrop.zoom << ' ' << settings.profileCrop.x << ' '
           << settings.profileCrop.y << '\n'
           << "activity " << settings.shareGameActivity << '\n'
           << "gain-db " << settings.microphoneGainDb << ' ' << settings.playbackGainDb << '\n'
           << "auto-images " << settings.autoDownloadChatImages << ' ' << settings.autoDownloadImageLimitMb
           << '\n';
    output << "mention-sound " << settings.mentionSound.enabled << ' ' << settings.mentionSound.volume << '\n'
           << "invitation-sound " << settings.invitationSound.enabled << ' '
           << settings.invitationSound.volume << '\n'
           << "join-sound " << settings.joinSound.enabled << ' ' << settings.joinSound.volume << '\n';
    output << "appearance-presets\n";
    for (const auto& preset : settings.appearancePresets) {
        output << "appearance-preset " << std::quoted(preset.name);
        for (const auto color : preset.palette.colors())
            output << ' ' << color;
        output << '\n';
    }
    for (const auto& [hash, gain] : settings.soundboardGainsDb) {
        if (gain != 0 && validFileHex(hash, 64))
            output << "sound-gain " << hash << ' ' << gain << '\n';
    }
    return output && replaceLocalFile(localDataPath(L"settings.txt"), output.str());
}

namespace {

struct LocalFileLock {
    explicit LocalFileLock(const wchar_t* name) : mutex(CreateMutexW(nullptr, FALSE, name)) {}

    HANDLE mutex;
    DWORD state = mutex ? WaitForSingleObject(mutex, 1000) : WAIT_FAILED;

    bool acquired() const {
        return state == WAIT_OBJECT_0 || state == WAIT_ABANDONED;
    }

    ~LocalFileLock() {
        if (acquired())
            ReleaseMutex(mutex);
        if (mutex)
            CloseHandle(mutex);
    }
};

constexpr std::string_view hex = "0123456789abcdef";
constexpr wchar_t lobbyHistoryMutex[] = L"Local\\Pearsonal.LobbyHistory";
constexpr size_t maxProtectedPasswordSize = 4096;
constexpr size_t roomMessagePageSize = 300;
constexpr size_t maxRoomMessageSize = quic::maxChatMessageBytes + 4 * quic::maxUsernameCharacters + 3;
constexpr std::string_view timestampPrefix = "T1 ";
constexpr std::string_view localTimestampPrefix = "L1 ";
constexpr std::string_view avatarPrefix = "A1 ";
constexpr size_t maxRoomRecordSize = maxRoomMessageSize + timestampPrefix.size() +
                                     std::numeric_limits<std::time_t>::digits10 + 3 + avatarPrefix.size() +
                                     33;
constexpr size_t maxProtectedMessageSize = 2 * (maxRoomRecordSize + 1024);
constexpr size_t maxProtectedAvatarSize = 2 * (maxProfileThumbnailBytes + 1024);

DATA_BLOB dataBlob(std::string_view bytes) {
    return {static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()))};
}

/// @brief Uses Windows DPAPI to protect text with a storage-specific purpose.
std::optional<std::string> protectText(std::string_view text, std::string_view key,
                                       const wchar_t* description, size_t maxEncodedSize) {
    auto entropy = dataBlob(key);
    auto input = dataBlob(text);
    DATA_BLOB encrypted{};
    if (!CryptProtectData(&input, description, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                          &encrypted))
        return std::nullopt;
    std::string encoded;
    if (encrypted.cbData <= maxEncodedSize / 2) {
        encoded.reserve(2 * encrypted.cbData);
        for (DWORD i = 0; i < encrypted.cbData; ++i) {
            encoded += hex[encrypted.pbData[i] >> 4];
            encoded += hex[encrypted.pbData[i] & 15];
        }
    }
    LocalFree(encrypted.pbData);
    if (encoded.empty())
        return std::nullopt;
    return encoded;
}

/// @brief Validates and decrypts a saved value with Windows DPAPI.
bool unprotectText(std::string_view encoded, std::string_view key, size_t maxTextSize, std::string& text) {
    if (encoded.empty() || encoded.size() % 2 || encoded.find_first_not_of(hex) != std::string_view::npos) {
        return false;
    }
    std::vector<BYTE> encrypted(encoded.size() / 2);
    for (size_t i = 0; i < encrypted.size(); ++i) {
        encrypted[i] = static_cast<BYTE>((hex.find(encoded[i * 2]) << 4) | hex.find(encoded[i * 2 + 1]));
    }
    auto entropy = dataBlob(key);
    DATA_BLOB input{static_cast<DWORD>(encrypted.size()), encrypted.data()};
    DATA_BLOB decrypted{};
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                            &decrypted))
        return false;
    const bool valid = decrypted.cbData > 0 && decrypted.cbData <= maxTextSize;
    if (valid)
        text.assign(reinterpret_cast<const char*>(decrypted.pbData), decrypted.cbData);
    SecureZeroMemory(decrypted.pbData, decrypted.cbData);
    LocalFree(decrypted.pbData);
    return valid;
}

std::filesystem::path roomAvatarPath(std::string_view key, std::string_view origin) {
    if (!validRoomKey(key) || !quic::validOrigin(origin))
        return {};
    const auto relative = L"avatars\\" + std::wstring(key.begin(), key.end()) + L"\\" +
                          std::wstring(origin.begin(), origin.end()) + L".txt";
    return localDataPath(relative.c_str());
}

std::string roomAvatarKey(std::string_view key, std::string_view origin) {
    return "avatar:" + std::string(key) + ":" + std::string(origin);
}

std::filesystem::path roomMessagePath(std::string_view key) {
    if (!validRoomKey(key))
        return {};
    const auto relative = L"chats\\" + std::wstring(key.begin(), key.end()) + L".log";
    return localDataPath(relative.c_str());
}

std::wstring roomMessageMutexName(std::string_view key) {
    return L"Local\\Pearsonal.Chat." + std::wstring(key.begin(), key.end());
}

std::string roomMessageKey(std::string_view roomCode, std::string_view channel) {
    // Keep chat records separate from saved passwords even when they use the same room code.
    auto key = "Pearsonal room messages v1 " + std::string(roomCode);
    if (channel != generalChannel)
        key += ' ' + std::string(channel);
    return key;
}

std::string_view takeMessageChannel(std::string_view& record) {
    const auto separator = record.find(' ');
    if (separator == std::string_view::npos)
        return generalChannel;
    const auto channel = record.substr(0, separator);
    record.remove_prefix(separator + 1);
    return channel;
}

std::filesystem::path roomChannelsPath(std::string_view key) {
    if (!validRoomKey(key))
        return {};
    return localDataPath((L"channels\\" + std::wstring(key.begin(), key.end()) + L".txt").c_str());
}

std::optional<RoomChannels> readRoomChannels(const std::filesystem::path& path) {
    if (path.empty())
        return std::nullopt;
    std::ifstream input(path);
    if (!input) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error)
            return RoomChannels{};
        return std::nullopt;
    }

    RoomChannels channels;
    for (std::string line; std::getline(input, line);) {
        const auto change = parseChannelFrame(line);
        if (!change)
            return std::nullopt;
        channels.apply(*change);
    }
    if (input.bad())
        return std::nullopt;
    return channels;
}

/// @brief Reads the current history format and accepts older entries.
bool decodeRoomMessage(std::string_view encoded, std::string_view key, ChatMessage& message) {
    if (!unprotectText(encoded, key, maxRoomRecordSize, message.text))
        return false;
    // Older records contain the display text alone.
    message.localOnly = message.text.compare(0, localTimestampPrefix.size(), localTimestampPrefix) == 0;
    if (message.localOnly || message.text.compare(0, timestampPrefix.size(), timestampPrefix) == 0) {
        const auto headerEnd = message.text.find('\n', timestampPrefix.size());
        if (headerEnd == std::string::npos)
            return false;
        const auto end = message.text.data() + headerEnd;
        std::time_t recordedAt{};
        if (!(message.localOnly && std::string_view(message.text).substr(timestampPrefix.size(), 1) == "-" &&
              headerEnd == timestampPrefix.size() + 1)) {
            const auto parsed =
                std::from_chars(message.text.data() + timestampPrefix.size(), end, recordedAt);
            if (parsed.ec != std::errc{} || parsed.ptr != end || recordedAt < 0)
                return false;
            message.recordedAt = recordedAt;
        }
        message.text.erase(0, headerEnd + 1);
    }
    if (message.text.compare(0, avatarPrefix.size(), avatarPrefix) == 0) {
        const auto headerEnd = message.text.find('\n', avatarPrefix.size());
        if (headerEnd == std::string::npos)
            return false;
        const auto origin =
            std::string_view(message.text).substr(avatarPrefix.size(), headerEnd - avatarPrefix.size());
        if (!quic::validOrigin(origin))
            return false;
        message.senderOrigin = origin;
        message.text.erase(0, headerEnd + 1);
    }
    return !message.text.empty() && message.text.size() <= maxRoomMessageSize;
}

/// @brief Parses saved rooms and the profile name from the local history file.
std::optional<LobbyHistory> readLobbyHistory() {
    const auto path = localDataPath(L"rooms.txt");
    if (path.empty())
        return std::nullopt;
    std::ifstream input(path);
    if (!input) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error)
            return LobbyHistory{};
        return std::nullopt;
    }
    LobbyHistory history;
    int format = 0;
    if (!(input >> format) || format < 1 || format > 3 || !(input >> std::quoted(history.username))) {
        return std::nullopt;
    }
    if (history.username.size() > 120 ||
        history.username.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
        history.username.clear();
    }
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        SavedRoom room;
        if (row >> std::quoted(room.code) >> std::quoted(room.name) && validRoomKey(room.code) &&
            room.code.compare(0, 7, "DIRECT-") != 0 && room.name.size() <= 240 &&
            room.name.find('\0') == std::string::npos) {
            if (format >= 2) {
                std::string protectedPassword;
                if (row >> std::quoted(protectedPassword) &&
                    protectedPassword.size() <= maxProtectedPasswordSize &&
                    protectedPassword.size() % 2 == 0 &&
                    protectedPassword.find_first_not_of(hex) == std::string::npos) {
                    room.protectedPassword = std::move(protectedPassword);
                }
            }
            if (format == 3) {
                int saveChatHistory = 0;
                room.saveChatHistory = (row >> saveChatHistory) && saveChatHistory == 1;
            }
            history.rooms.push_back(std::move(room));
        }
    }
    if (input.bad())
        return std::nullopt;
    return history;
}

constexpr wchar_t contactsMutex[] = L"Local\\Pearsonal.Contacts";

/// @brief Reads the stored contact entries and their last-seen timestamps.
std::optional<std::vector<SavedContact>> readContacts() {
    const auto path = localDataPath(L"contacts.txt");
    if (path.empty())
        return std::nullopt;
    std::ifstream input(path);
    if (!input) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error)
            return std::vector<SavedContact>{};
        return std::nullopt;
    }
    std::string line;
    if (!std::getline(input, line) || (line != "1" && line != "2"))
        return std::nullopt;
    const bool storesLastSeen = line == "2";
    std::vector<SavedContact> contacts;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string code, name, extra;
        if (!(row >> code >> std::quoted(name)) || (!name.empty() && !quic::validUsername(name)))
            return std::nullopt;
        std::time_t lastSeen = 0;
        if ((storesLastSeen && !(row >> lastSeen)) || (row >> extra))
            return std::nullopt;
        auto invite = parseContactInvite(code);
        if (!invite)
            return std::nullopt;
        contacts.push_back(
            {std::move(*invite), std::move(name), lastSeen > 0 ? std::optional{lastSeen} : std::nullopt});
    }
    if (input.bad())
        return std::nullopt;
    return contacts;
}

} // namespace

LobbyHistory loadLobbyHistory() {
    const LocalFileLock lock(lobbyHistoryMutex);
    return lock.acquired() ? readLobbyHistory().value_or(LobbyHistory{}) : LobbyHistory{};
}

bool updateLobbyHistory(LobbyHistory& history, const std::function<void(LobbyHistory&)>& edit) {
    const LocalFileLock lock(lobbyHistoryMutex);
    if (!lock.acquired())
        return false;
    auto latest = readLobbyHistory();
    if (!latest)
        return false;
    edit(*latest);
    std::ostringstream output;
    output << "3\n" << std::quoted(latest->username) << '\n';
    for (const auto& room : latest->rooms) {
        output << std::quoted(room.code) << ' ' << std::quoted(room.name) << ' '
               << std::quoted(room.protectedPassword) << ' ' << room.saveChatHistory << '\n';
    }
    if (!output || !replaceLocalFile(localDataPath(L"rooms.txt"), output.str()))
        return false;
    history = std::move(*latest);
    return true;
}

std::vector<SavedContact> loadContacts() {
    const LocalFileLock lock(contactsMutex);
    return lock.acquired() ? readContacts().value_or(std::vector<SavedContact>{})
                           : std::vector<SavedContact>{};
}

bool updateContacts(std::vector<SavedContact>& contacts,
                    const std::function<void(std::vector<SavedContact>&)>& edit) {
    const LocalFileLock lock(contactsMutex);
    if (!lock.acquired())
        return false;
    auto latest = readContacts();
    if (!latest)
        return false;
    edit(*latest);
    std::ostringstream output;
    output << "2\n";
    for (const auto& contact : *latest) {
        output << contactInviteCode(contact.invite) << ' ' << std::quoted(contact.name) << ' '
               << contact.lastSeen.value_or(0) << '\n';
    }
    if (!output || !replaceLocalFile(localDataPath(L"contacts.txt"), output.str()))
        return false;
    contacts = std::move(*latest);
    return true;
}

bool validRoomKey(std::string_view key) {
    if (key.substr(0, 7) == "DIRECT-")
        return quic::isCertificateThumbprint(key.substr(7));
    if (key.size() == 85 && key.substr(0, 8) == "TRACKER-" && key[72] == '-' &&
        key.substr(8, 64).find_first_not_of("0123456789ABCDEF") == std::string_view::npos)
        key.remove_prefix(73);
    return key.size() == 12 && key.find_first_not_of("0123456789ABCDEF") == std::string_view::npos;
}

std::string roomCodeKey(std::string_view code) {
    std::string key(code);
    for (auto& ch : key) {
        if (ch >= 'a' && ch <= 'f')
            ch -= 'a' - 'A';
    }
    return key;
}

std::optional<std::string> protectRoomPassword(std::string_view code, std::string_view password) {
    if (password.empty() || password.size() > 256)
        return std::nullopt;
    return protectText(password, roomCodeKey(code), L"Pearsonal room password", maxProtectedPasswordSize);
}

bool readRoomPassword(std::string_view code, std::string& password) {
    const auto key = roomCodeKey(code);
    const auto history = loadLobbyHistory();
    const auto room = std::find_if(history.rooms.begin(), history.rooms.end(),
                                   [&](const SavedRoom& item) { return item.code == key; });
    return room != history.rooms.end() && unprotectText(room->protectedPassword, key, 256, password);
}

std::optional<RoomChannels> loadRoomChannels(std::string_view code) {
    const auto key = roomCodeKey(code);
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return std::nullopt;
    return readRoomChannels(roomChannelsPath(key));
}

std::optional<RoomChannels> updateRoomChannels(std::string_view code, const RoomChannels& incoming) {
    const auto key = roomCodeKey(code);
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return std::nullopt;
    const auto path = roomChannelsPath(key);
    auto channels = readRoomChannels(path);
    if (channels && channels->merge(incoming) && !replaceLocalFile(path, channels->frames()))
        return std::nullopt;
    return channels;
}

bool saveRoomAvatar(std::string_view code, std::string_view origin, std::string_view jpeg) {
    const auto key = roomCodeKey(code);
    const auto path = roomAvatarPath(key, origin);
    if (path.empty() || !validProfileThumbnail(jpeg))
        return false;
    const LocalFileLock preferencesLock(lobbyHistoryMutex);
    if (!preferencesLock.acquired())
        return false;
    const auto history = readLobbyHistory();
    if (!history)
        return false;
    const auto room = std::find_if(history->rooms.begin(), history->rooms.end(),
                                   [&](const SavedRoom& item) { return item.code == key; });
    if (room != history->rooms.end() && !room->saveChatHistory)
        return true;
    const auto encrypted =
        protectText(jpeg, roomAvatarKey(key, origin), L"Pearsonal profile picture", maxProtectedAvatarSize);
    return encrypted && replaceLocalFile(path, *encrypted);
}

std::optional<std::string> loadRoomAvatar(std::string_view code, std::string_view origin) {
    const auto key = roomCodeKey(code);
    const auto path = roomAvatarPath(key, origin);
    if (path.empty())
        return std::nullopt;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(maxProtectedAvatarSize))
        return std::nullopt;
    std::string encoded(static_cast<size_t>(size), '\0');
    input.seekg(0);
    std::string jpeg;
    if (!input.read(encoded.data(), static_cast<std::streamsize>(encoded.size())) ||
        !unprotectText(encoded, roomAvatarKey(key, origin), maxProfileThumbnailBytes, jpeg) ||
        !validProfileThumbnail(jpeg))
        return std::nullopt;
    return jpeg;
}

bool appendRoomMessage(std::string_view code, std::string_view message, std::optional<std::time_t> recordedAt,
                       std::string_view channel, bool localOnly, std::string_view senderOrigin) {
    const auto key = roomCodeKey(code);
    const auto path = roomMessagePath(key);
    if (path.empty() || !validChannelId(channel) || message.empty() || message.size() > maxRoomMessageSize)
        return false;
    // Serialize the preference check and the write across Pearsonal instances.
    const LocalFileLock preferencesLock(lobbyHistoryMutex);
    if (!preferencesLock.acquired())
        return false;
    const auto history = readLobbyHistory();
    if (!history)
        return false;
    const auto room = std::find_if(history->rooms.begin(), history->rooms.end(),
                                   [&](const SavedRoom& item) { return item.code == key; });
    if (room != history->rooms.end() && !room->saveChatHistory)
        return true;

    std::string contents;
    if (localOnly || (recordedAt && *recordedAt >= 0)) {
        contents = localOnly ? localTimestampPrefix : timestampPrefix;
        contents += recordedAt && *recordedAt >= 0 ? std::to_string(*recordedAt) : "-";
        contents += '\n';
    }
    if (quic::validOrigin(senderOrigin)) {
        contents += avatarPrefix;
        contents += senderOrigin;
        contents += '\n';
    }
    contents += message;
    const auto encrypted = protectText(contents, roomMessageKey(key, channel), L"Pearsonal room message",
                                       maxProtectedMessageSize);
    if (!encrypted)
        return false;

    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return false;
    const auto file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                  FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    // A leading newline lets a later append start a fresh record after an interrupted write.
    std::string record = "\n";
    if (channel != generalChannel)
        record += std::string(channel) + ' ';
    record += *encrypted + '\n';
    DWORD written = 0;
    const bool saved = WriteFile(file, record.data(), static_cast<DWORD>(record.size()), &written, nullptr) &&
                       written == record.size();
    CloseHandle(file);
    return saved;
}

std::optional<RoomMessagePage> loadRoomMessages(std::string_view code, std::uint64_t before,
                                                std::string_view channel) {
    const auto key = roomCodeKey(code);
    const auto path = roomMessagePath(key);
    if (path.empty() || !validChannelId(channel))
        return std::nullopt;
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return std::nullopt;

    RoomMessagePage page;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error)
            return page;
        return std::nullopt;
    }

    // Keep just the requested page of ciphertext and decrypt only the records we will display.
    struct Record {
        std::uint64_t index;
        std::string encoded;
    };

    std::deque<Record> records;
    bool hasEarlierRecords = false;
    // Index records within this channel so deleting another channel does not invalidate this cursor.
    std::uint64_t index = 0;
    for (std::string line; (!before || index < before) && std::getline(input, line);) {
        if (line.empty())
            continue;
        std::string_view encoded = line;
        if (takeMessageChannel(encoded) != channel)
            continue;
        if (input.eof()) {
            page.skippedMessages = true;
            break;
        }
        if (records.size() == roomMessagePageSize) {
            records.pop_front();
            hasEarlierRecords = true;
        }
        line.erase(0, line.size() - encoded.size());
        if (line.size() > maxProtectedMessageSize)
            line.clear();
        records.push_back({index++, std::move(line)});
    }
    if (input.bad())
        return std::nullopt;

    if (hasEarlierRecords)
        page.olderMessageIndex = records.front().index;
    const auto entropy = roomMessageKey(key, channel);
    for (const auto& record : records) {
        ChatMessage message;
        if (decodeRoomMessage(record.encoded, entropy, message)) {
            message.historyIndex = record.index;
            page.messages.push_back(std::move(message));
        } else {
            page.skippedMessages = true;
        }
    }
    return page;
}

std::vector<ChatSearchResult> searchRoomMessages(std::string_view code,
                                                 const std::vector<RoomChannel>& channels,
                                                 std::string_view query, const std::atomic<bool>& cancelled) {
    const auto wideText = [](std::string_view value) {
        const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                                static_cast<int>(value.size()), nullptr, 0);
        std::wstring result(length, L'\0');
        if (length)
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                                result.data(), length);
        return result;
    };
    const auto needle = wideText(query);
    const auto key = roomCodeKey(code);
    const auto path = roomMessagePath(key);
    if (needle.empty() || path.empty())
        return {};
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return {};

    struct ChannelScan {
        std::string entropy;
        std::uint64_t index = 0;
    };

    std::map<std::string, ChannelScan, std::less<>> scans;
    for (const auto& channel : channels)
        scans.emplace(channel.id, ChannelScan{roomMessageKey(key, channel.id)});
    std::deque<ChatSearchResult> matches;
    for (std::string line; !cancelled && std::getline(input, line) && !input.eof();) {
        if (line.empty())
            continue;
        std::string_view encoded = line;
        const auto scan = scans.find(takeMessageChannel(encoded));
        if (scan == scans.end())
            continue;
        const auto index = scan->second.index++;
        ChatMessage message;
        if (!decodeRoomMessage(encoded, scan->second.entropy, message))
            continue;
        auto excerpt = describeChatMessage(message.text);
        const auto haystack = wideText(excerpt);
        if (haystack.empty() ||
            FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE, haystack.data(),
                            static_cast<int>(haystack.size()), needle.data(), static_cast<int>(needle.size()),
                            nullptr, nullptr, nullptr, 0) < 0)
            continue;
        if (matches.size() == 100)
            matches.pop_front();
        matches.push_back({scan->first, index, std::move(excerpt)});
    }
    return {std::make_move_iterator(matches.rbegin()), std::make_move_iterator(matches.rend())};
}

bool deleteRoomMessages(std::string_view code) {
    const auto key = roomCodeKey(code);
    const auto path = roomMessagePath(key);
    if (path.empty())
        return false;
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return false;
    if (DeleteFileW(path.c_str()))
        return true;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool deleteChannelMessages(std::string_view code, std::string_view channel) {
    const auto key = roomCodeKey(code);
    const auto path = roomMessagePath(key);
    if (path.empty() || !validChannelId(channel))
        return false;
    const LocalFileLock lock(roomMessageMutexName(key).c_str());
    if (!lock.acquired())
        return false;

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::error_code error;
        return !std::filesystem::exists(path, error) && !error;
    }

    return replaceLocalFile(path, std::ios::binary, [&](std::ofstream& output) {
        for (std::string line; output && std::getline(input, line);) {
            std::string_view record = line;
            if (!line.empty() && takeMessageChannel(record) == channel)
                continue;
            output << line;
            if (!input.eof())
                output.put('\n');
        }
        const bool read = input.eof() && !input.bad();
        input.close();
        return read && output;
    });
}

} // namespace pearsonal
