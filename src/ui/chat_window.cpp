#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "ui/chat_window.hpp"
#include "chat/chat_attachment.hpp"
#include "chat/mentions.hpp"
#include "quic/room_http.hpp"
#include "quic/mesh_channel.hpp"
#include "quic/ring_messages.hpp"
#include "ui/profile_image.hpp"
#include "voice/audio_gain.hpp"

#include <algorithm>
#include <ctime>
#include <utility>
#include <windows.h>

namespace pearsonal {

ChatWindow::ChatWindow(bool roomMode)
    : roomMode(roomMode), preferences(std::make_shared<const AppSettings>(loadSettings())) {
    if (roomMode) {
        view.history = loadLobbyHistory();
        ++view.revision;
    }
}

std::shared_ptr<const AppSettings> ChatWindow::settings() const {
    return std::atomic_load(&preferences);
}

void ChatWindow::setPushToTalkPressed(bool pressed) {
    if (!pressed) {
        pushToTalkSince = 0;
    } else if (!pushToTalkSince) {
        static const auto frequency = [] {
            LARGE_INTEGER value{};
            QueryPerformanceFrequency(&value);
            return value.QuadPart;
        }();
        LARGE_INTEGER counter{};
        if (frequency <= 0 || !QueryPerformanceCounter(&counter))
            return;
        // WASAPI capture positions use this counter scaled to 100-nanosecond units.
        const auto ticks = counter.QuadPart / frequency * 10'000'000 +
                           (counter.QuadPart % frequency) * 10'000'000 / frequency;
        std::uint64_t expected = 0;
        pushToTalkSince.compare_exchange_strong(expected, static_cast<std::uint64_t>(ticks));
    }
}

bool ChatWindow::applySettings(AppSettings settings) {
    if (!saveSettings(settings))
        return false;
    setPushToTalkPressed(false);
    std::atomic_store(&preferences, std::make_shared<const AppSettings>(std::move(settings)));
    return true;
}

bool ChatWindow::applyRoomChatSettings(const std::unordered_map<std::string, bool>& changes) {
    if (changes.empty())
        return true;
    const std::lock_guard lock(viewMutex);
    if (!updateLobbyHistory(view.history, [&](LobbyHistory& history) {
            for (auto& room : history.rooms) {
                const auto change = changes.find(room.code);
                if (change != changes.end())
                    room.saveChatHistory = change->second;
            }
        }))
        return false;
    ++view.revision;
    return true;
}

void ChatWindow::setLobbyStatus(std::string status) {
    const std::lock_guard lock(viewMutex);
    view.lobbyStatus = std::move(status);
    ++view.revision;
}

void ChatWindow::enableLobby() {
    const std::lock_guard lock(viewMutex);
    view.ready = true;
    ++view.revision;
}

void ChatWindow::showLobby(std::string status, std::string code) {
    const std::lock_guard lock(viewMutex);
    view.ready = true;
    view.joining = pendingRoom.has_value();
    view.direct = false;
    view.directInvitations = false;
    view.localUser = 0;
    pendingDirectLinks.clear();
    incomingContactCodes.clear();
    outgoingContactCodes.clear();
    view.connected = false;
    view.roomConnection = RoomConnection::Searching;
    view.roomConnectedSince.reset();
    view.unreadChannels.clear();
    visibleChatChannel.clear();
    view.muted = false;
    view.context.clear();
    view.roomCode = std::move(code);
    if (!pendingRoom)
        view.lobbyStatus = std::move(status);
    view.status.clear();
    static_cast<Transcript&>(view) = {};
    view.channels.clear();
    view.activeChannel.clear();
    view.mainChannel.clear();
    inactiveTranscripts.clear();
    view.participants.clear();
    view.linkQuality.clear();
    view.files.clear();
    view.fileStatus.clear();
    view.screen = {};
    participantIds.clear();
    participantAvatars.clear();
    historyAvatars.clear();
    audioByParticipant.clear();
    lastSpeech.clear();
    ++view.revision;
}

void ChatWindow::enterRoom(std::string code, const std::string& username,
                           std::optional<std::string_view> passwordToRemember, bool forgetPassword) {
    auto savedCode = roomCodeKey(code);
    auto protectedPassword =
        passwordToRemember ? protectRoomPassword(savedCode, *passwordToRemember) : std::nullopt;
    const bool protectionFailed = passwordToRemember && !protectedPassword;
    const std::lock_guard lock(viewMutex);
    const bool saved = updateLobbyHistory(view.history, [&](LobbyHistory& history) {
        const auto room = std::find_if(history.rooms.begin(), history.rooms.end(),
                                       [&](const SavedRoom& item) { return item.code == savedCode; });
        if (room == history.rooms.end())
            history.rooms.insert(history.rooms.begin(), {savedCode, {}, {}});
        else
            std::rotate(history.rooms.begin(), room, room + 1);
        if (protectedPassword)
            history.rooms.front().protectedPassword = std::move(*protectedPassword);
        else if (forgetPassword)
            history.rooms.front().protectedPassword.clear();
        history.username = username;
    });
    if (protectionFailed || (passwordToRemember && !saved))
        view.status = "Could not save the room password.";
    else if (!saved)
        view.status = "Could not save your room list.";
    view.direct = false;
    const auto title = "Room " + quic::trackerRoomCode(code);
    prepareRoomLocked(std::move(code), title);
}

void ChatWindow::enterDirectRoom(std::string key, std::string title) {
    const std::lock_guard lock(viewMutex);
    view.direct = true;
    prepareRoomLocked(roomCodeKey(key), std::move(title));
}

void ChatWindow::setDirectInvitations(int localUser, bool enabled) {
    const std::lock_guard lock(viewMutex);
    view.localUser = localUser;
    view.directInvitations = enabled;
    ++view.revision;
}

bool ChatWindow::queueDirectLink(std::string_view room, quic::DirectContact contact) {
    const std::lock_guard lock(viewMutex);
    if (!view.directInvitations || !view.connected || view.roomCode != room ||
        view.localUser != contact.localUser || pendingDirectLinks.size() >= 4)
        return false;
    pendingDirectLinks.push_back(std::move(contact));
    return true;
}

std::vector<quic::DirectContact> ChatWindow::takeDirectLinks() {
    const std::lock_guard lock(viewMutex);
    return std::exchange(pendingDirectLinks, {});
}

bool ChatWindow::shareContactCode(ContactExchange exchange) {
    const std::lock_guard lock(viewMutex);
    if (!view.connected || view.context.empty() || outgoingContactCodes.size() >= 8)
        return false;
    outgoingContactCodes.push_back(std::move(exchange));
    return true;
}

void ChatWindow::receiveContactCode(ContactExchange exchange) {
    const std::lock_guard lock(viewMutex);
    if (!view.context.empty() && incomingContactCodes.size() < 8)
        incomingContactCodes.push_back(std::move(exchange));
}

std::vector<ChatWindow::ContactExchange> ChatWindow::takeContactCodes(bool incoming) {
    const std::lock_guard lock(viewMutex);
    auto& codes = incoming ? incomingContactCodes : outgoingContactCodes;
    return std::exchange(codes, {});
}

void ChatWindow::prepareRoomLocked(std::string code, std::string title) {
    view.joining = false;
    auto channels = loadRoomChannels(code);
    if (!channels)
        view.status = "Could not load the room channels.";
    roomChannels = std::move(channels).value_or(RoomChannels{});
    view.context = std::move(title);
    view.roomCode = std::move(code);
    view.activeChannel.clear();
    followsMainChannel = true;
    inactiveTranscripts.clear();
    view.unreadChannels.clear();
    visibleChatChannel.clear();
    view.roomConnection = RoomConnection::Searching;
    view.roomConnectedSince.reset();
    view.linkQuality.clear();
    publishChannelsLocked();
    ++view.revision;
}

bool ChatWindow::editSavedRoom(std::string_view code, std::optional<std::string> name) {
    if (name) {
        const auto first = name->find_first_not_of(" \t");
        *name = first == std::string::npos ? std::string{}
                                           : name->substr(first, name->find_last_not_of(" \t") - first + 1);
        if (name->size() > 240 || name->find_first_of("\r\n\0", 0, 3) != std::string::npos)
            return false;
    }
    const std::lock_guard lock(viewMutex);
    if (!updateLobbyHistory(view.history, [&](LobbyHistory& history) {
            const auto room = std::find_if(history.rooms.begin(), history.rooms.end(),
                                           [&](const SavedRoom& item) { return item.code == code; });
            if (room == history.rooms.end())
                return;
            if (name)
                room->name = *name;
            else
                history.rooms.erase(room);
        }))
        return false;
    ++view.revision;
    return true;
}

bool ChatWindow::submitRoom(RoomRequest request) {
    std::unique_lock lock(viewMutex);
    if (!view.ready || view.joining || closed) {
        SecureZeroMemory(request.password.data(), request.password.size());
        return false;
    }
    view.joining = true;
    request.roomSettings = settings();
    view.lobbyStatus = request.contact        ? "Opening direct chat..."
                       : request.code.empty() ? "Creating room..."
                                              : "Joining room...";
    pendingRoom = std::move(request);
    const bool switching = !view.context.empty();
    ++view.revision;
    lock.unlock();
    roomSubmitted.notify_one();
    if (switching)
        leaveRoom();
    return true;
}

std::optional<ChatWindow::RoomRequest> ChatWindow::waitForRoom() {
    std::unique_lock lock(viewMutex);
    roomSubmitted.wait(lock, [this] { return closed || pendingRoom.has_value(); });
    if (closed)
        return std::nullopt;
    auto request = std::move(pendingRoom);
    pendingRoom.reset();
    return request;
}

void ChatWindow::leaveRoom() {
    const std::lock_guard lock(senderMutex);
    if (sender)
        sender("/quit", {});
}

bool ChatWindow::confirmUpdate(std::string version) {
    std::unique_lock lock(viewMutex);
    if (closed)
        return false;
    updateAnswer.reset();
    view.updateVersion = std::move(version);
    ++view.revision;
    updateAnswered.wait(lock, [this] { return closed || updateAnswer.has_value(); });
    view.updateVersion.clear();
    ++view.revision;
    return !closed && updateAnswer.value_or(false);
}

void ChatWindow::answerUpdate(bool install) {
    const std::lock_guard lock(viewMutex);
    if (view.updateVersion.empty() || updateAnswer)
        return;
    updateAnswer = install;
    updateAnswered.notify_one();
}

void ChatWindow::close() {
    {
        const std::lock_guard lock(viewMutex);
        closed = true;
        if (pendingRoom)
            SecureZeroMemory(pendingRoom->password.data(), pendingRoom->password.size());
    }
    roomSubmitted.notify_one();
    updateAnswered.notify_one();
    leaveRoom();
}

bool ChatWindow::isClosing() const {
    const std::lock_guard lock(viewMutex);
    return closed;
}

void ChatWindow::setContext(std::string context) {
    const std::lock_guard lock(viewMutex);
    view.context = std::move(context);
    ++view.revision;
}

void ChatWindow::setStatus(std::string_view status) {
    const auto last = status.find_last_not_of("\r\n");
    if (last == std::string_view::npos)
        status = {};
    else {
        const auto lineBreak = status.find_last_of("\r\n", last);
        const auto start = lineBreak == std::string_view::npos ? 0 : lineBreak + 1;
        status = status.substr(start, last - start + 1);
    }
    const std::lock_guard lock(viewMutex);
    if (view.status == status)
        return;
    view.status.assign(status);
    ++view.revision;
}

void ChatWindow::setConnected(bool connected) {
    const std::lock_guard lock(viewMutex);
    if (view.connected == connected)
        return;
    view.connected = connected;
    ++view.revision;
}

void ChatWindow::setRoomConnection(RoomConnection state) {
    const std::lock_guard lock(viewMutex);
    const bool connected = state == RoomConnection::Connected;
    if (view.roomConnection == state && view.connected == connected)
        return;
    view.roomConnection = state;
    view.connected = connected;
    ++view.revision;
}

void ChatWindow::setRoomConnectedSince(std::chrono::steady_clock::time_point start) {
    const std::lock_guard lock(viewMutex);
    view.roomConnectedSince = start;
    ++view.revision;
}

void ChatWindow::setLinkQuality(std::vector<std::pair<int, LinkQuality>> samples) {
    const std::lock_guard lock(viewMutex);
    if (view.linkQuality == samples)
        return;
    view.linkQuality = std::move(samples);
    ++view.revision;
}

void ChatWindow::setParticipants(std::vector<Participant> participants) {
    const std::lock_guard lock(viewMutex);
    if (view.participants == participants)
        return;
    view.participants = std::move(participants);
    participantIds.clear();
    for (const auto& participant : view.participants) {
        if (!participant.origin.empty())
            participantIds.emplace(participant.origin, participant.id);
    }
    for (auto it = lastSpeech.begin(); it != lastSpeech.end();) {
        if (participantIds.find(it->first) == participantIds.end())
            it = lastSpeech.erase(it);
        else
            ++it;
    }
    ++view.revision;
}

bool ChatWindow::rememberAvatar(std::string origin, std::string jpeg) {
    if (!quic::validOrigin(origin) || !validProfileThumbnail(jpeg))
        return false;
    auto image = std::make_shared<const std::string>(std::move(jpeg));
    std::string room;
    {
        const std::lock_guard lock(viewMutex);
        if (view.context.empty() || participantAvatars.find(origin) != participantAvatars.end())
            return false;
        if (participantAvatars.size() >= 256) {
            const auto stale =
                std::find_if(participantAvatars.begin(), participantAvatars.end(), [&](const auto& entry) {
                    return participantIds.find(entry.first) == participantIds.end();
                });
            if (stale == participantAvatars.end())
                return false;
            participantAvatars.erase(stale);
        }
        room = view.roomCode;
        historyAvatars.erase(origin);
        participantAvatars.emplace(origin, image);
    }
    saveRoomAvatar(room, origin, *image);
    return true;
}

std::shared_ptr<const std::string> ChatWindow::avatarForOrigin(std::string_view origin,
                                                               bool includeHistory) const {
    if (!quic::validOrigin(origin))
        return {};
    const std::string author(origin);
    std::string room;
    {
        const std::lock_guard lock(viewMutex);
        if (const auto live = participantAvatars.find(author); live != participantAvatars.end())
            return live->second;
        if (!includeHistory || view.context.empty())
            return {};
        if (const auto saved = historyAvatars.find(author); saved != historyAvatars.end())
            return saved->second;
        room = view.roomCode;
    }
    auto jpeg = loadRoomAvatar(room, origin);
    auto image = jpeg ? std::make_shared<const std::string>(std::move(*jpeg)) : nullptr;
    const std::lock_guard lock(viewMutex);
    if (view.context.empty() || view.roomCode != room)
        return {};
    if (const auto live = participantAvatars.find(author); live != participantAvatars.end())
        return live->second;
    if (historyAvatars.size() >= 512)
        historyAvatars.erase(historyAvatars.begin());
    return historyAvatars.try_emplace(author, std::move(image)).first->second;
}

ChatWindow::ParticipantAudio ChatWindow::participantAudio(int id) const {
    const std::lock_guard lock(viewMutex);
    const auto audio = audioByParticipant.find(id);
    return audio == audioByParticipant.end() ? ParticipantAudio{} : audio->second;
}

ChatWindow::ParticipantAudio ChatWindow::participantAudioForOrigin(const std::string& origin) const {
    const std::lock_guard lock(viewMutex);
    const auto participant = participantIds.find(origin);
    // Wait for the owner's profile before mixing a stream so a rejoin cannot bypass local mute.
    if (participant == participantIds.end())
        return {0, true};
    const auto audio = audioByParticipant.find(participant->second);
    return audio == audioByParticipant.end() ? ParticipantAudio{} : audio->second;
}

void ChatWindow::setParticipantAudio(int id, ParticipantAudio audio) {
    const std::lock_guard lock(viewMutex);
    const auto participant =
        std::find_if(view.participants.begin(), view.participants.end(),
                     [id](const Participant& item) { return item.id == id && !item.self; });
    if (participant == view.participants.end())
        return;
    audio.volumeDb = std::clamp(audio.volumeDb, mutedGainDb, maxGainDb);
    audio.soundboardVolumeDb = std::clamp(audio.soundboardVolumeDb, mutedGainDb, maxGainDb);
    audioByParticipant[id] = audio;
}

void ChatWindow::noteSpeech(const std::string& origin) {
    const std::lock_guard lock(viewMutex);
    if (participantIds.find(origin) != participantIds.end())
        lastSpeech[origin] = std::chrono::steady_clock::now();
}

bool ChatWindow::isSpeaking(const std::string& origin) const {
    return spokeWithin(origin, std::chrono::milliseconds(300));
}

bool ChatWindow::spokeWithin(const std::string& origin, std::chrono::milliseconds age) const {
    const std::lock_guard lock(viewMutex);
    const auto speech = lastSpeech.find(origin);
    return speech != lastSpeech.end() && std::chrono::steady_clock::now() - speech->second < age;
}

void ChatWindow::setMicrophoneMuted(bool muted) {
    const std::lock_guard lock(viewMutex);
    if (view.muted == muted)
        return;
    view.muted = muted;
    ++view.revision;
}

void ChatWindow::requestMicrophoneMuted(bool muted) {
    const std::lock_guard lock(senderMutex);
    if (sender)
        sender(muted ? "/mute" : "/unmute", {});
}

void ChatWindow::setSharedFiles(std::vector<SharedFileView> files, std::string status) {
    const std::lock_guard lock(viewMutex);
    if (view.context.empty() || (view.files == files && view.fileStatus == status))
        return;
    view.files = std::move(files);
    view.fileStatus = std::move(status);
    ++view.revision;
}

void ChatWindow::setFileActions(std::function<void(FileAction, std::string, std::wstring)> actions) {
    const std::lock_guard lock(fileActionMutex);
    fileActions = std::move(actions);
}

bool ChatWindow::requestFileAction(std::string_view room, FileAction action, std::string hash,
                                   std::wstring path) {
    const std::lock_guard actionLock(fileActionMutex);
    {
        const std::lock_guard viewLock(viewMutex);
        if (view.context.empty() || room != view.roomCode ||
            (action == FileAction::Attach && (hash.empty() || hash != view.activeChannel)))
            return false;
    }
    if (!fileActions)
        return false;
    fileActions(action, std::move(hash), std::move(path));
    return true;
}

void ChatWindow::setRoomScreen(ScreenView screen) {
    const std::lock_guard lock(viewMutex);
    if (!view.context.empty() && !(view.screen == screen))
        view.screen = std::move(screen);
}

std::optional<std::shared_ptr<const ScreenFrame>>
ChatWindow::pictureInPictureFrame(std::string_view room, std::string_view source, bool preview) const {
    const std::lock_guard lock(viewMutex);
    if (view.context.empty() || room != view.roomCode)
        return std::nullopt;
    if (preview ? !view.screen.sharing : source.empty() || view.screen.watching != source)
        return std::nullopt;
    return preview ? view.screen.preview : view.screen.frame;
}

void ChatWindow::setScreenActions(std::function<void(ScreenCommand)> actions) {
    const std::lock_guard lock(screenActionMutex);
    screenActions = std::move(actions);
}

void ChatWindow::requestScreenAction(std::string_view room, ScreenCommand command) {
    const std::lock_guard actionLock(screenActionMutex);
    {
        const std::lock_guard lock(viewMutex);
        if (view.context.empty() || room != view.roomCode)
            return;
    }
    if (screenActions)
        screenActions(std::move(command));
}

void ChatWindow::addMessage(std::string_view sender, std::string_view text, std::string_view channel,
                            bool localOnly, bool own, std::string_view senderOrigin) {
    const auto now = std::time(nullptr);
    const std::lock_guard lock(viewMutex);
    if (roomMode && (view.context.empty() || !roomChannels.contains(channel)))
        return;
    bool mentioned = false;
    if (!own && !localOnly && text.find('@') != std::string_view::npos &&
        text.substr(0, attachmentPrefix.size()) != attachmentPrefix) {
        std::vector<std::string_view> names;
        std::string_view localName;
        for (const auto& participant : view.participants) {
            names.push_back(participant.name);
            if (participant.self)
                localName = participant.name;
        }
        const auto reply = parseChatReply(text);
        mentioned = hasMention(reply ? reply->text : text, localName, names);
        if (mentioned)
            ++view.mentionNotifications;
    }
    ChatMessage message{"<" + std::string(sender) + "> " + std::string(text), std::nullopt, localOnly};
    message.sender = sender;
    message.senderOrigin = senderOrigin;
    if (now >= 0)
        message.recordedAt = now;
    Transcript* transcript = &view;
    if (roomMode) {
        if (channel != view.activeChannel) {
            const auto [cached, inserted] = inactiveTranscripts.try_emplace(std::string(channel));
            if (inserted)
                cached->second = readTranscript(channel);
            transcript = &cached->second;
        }
        if (!appendRoomMessage(view.roomCode, message.text, message.recordedAt, channel, localOnly,
                               senderOrigin)) {
            transcript->historyWriteFailed = true;
        }
    } else {
        constexpr size_t maxMessages = 300;
        if (view.messages.size() == maxMessages)
            view.messages.erase(view.messages.begin());
    }
    const bool unread = roomMode && !own && channel != visibleChatChannel;
    if (unread) {
        auto& count = view.unreadChannels[std::string(channel)];
        if (count++ == 0)
            transcript->firstUnread = transcript->messages.size();
    }
    transcript->messages.push_back(std::move(message));
    if (transcript == &view || unread || mentioned)
        ++view.revision;
}

void ChatWindow::setVisibleChatChannel(std::string_view channel) {
    const std::lock_guard lock(viewMutex);
    if (!roomMode)
        return;
    if (channel != view.activeChannel)
        channel = {};
    visibleChatChannel.assign(channel);
    if (!channel.empty() && view.unreadChannels.erase(std::string(channel)))
        ++view.revision;
}

void ChatWindow::loadOlderMessages() {
    const std::lock_guard lock(viewMutex);
    if (!view.olderMessageIndex)
        return;
    auto messages = loadRoomMessages(view.roomCode, view.olderMessageIndex, view.activeChannel);
    if (messages) {
        if (view.firstUnread)
            *view.firstUnread += messages->messages.size();
        view.messages.insert(view.messages.begin(), std::make_move_iterator(messages->messages.begin()),
                             std::make_move_iterator(messages->messages.end()));
        view.olderMessageIndex = messages->olderMessageIndex;
        if (messages->skippedMessages)
            view.historyReadFailed = true;
    } else {
        view.historyReadFailed = true;
    }
    ++view.revision;
}

bool ChatWindow::deleteRoomChatHistory(std::string_view code) {
    const auto key = roomCodeKey(code);
    const std::lock_guard lock(viewMutex);
    if (!deleteRoomMessages(key))
        return false;
    if (roomMode && !view.context.empty() && roomCodeKey(view.roomCode) == key) {
        static_cast<Transcript&>(view) = {};
        inactiveTranscripts.clear();
        view.unreadChannels.clear();
        ++view.revision;
    }
    return true;
}

bool ChatWindow::deleteChannelChatHistory(std::string_view roomCode, std::string_view id) {
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || roomCodeKey(view.roomCode) != roomCodeKey(roomCode) ||
        !roomChannels.contains(id) || !deleteChannelMessages(roomCode, id))
        return false;
    if (view.activeChannel == id) {
        static_cast<Transcript&>(view) = {};
        ++view.revision;
    } else {
        inactiveTranscripts.erase(std::string(id));
        if (view.unreadChannels.count(std::string(id)))
            ++view.revision;
    }
    view.unreadChannels.erase(std::string(id));
    return true;
}

ChatWindow::Transcript ChatWindow::readTranscript(std::string_view channel) const {
    auto page = loadRoomMessages(view.roomCode, 0, channel);
    if (!page)
        return {{}, 0, true};
    return {std::move(page->messages), page->olderMessageIndex, page->skippedMessages};
}

void ChatWindow::switchChannelLocked(std::string id) {
    if (id == view.activeChannel)
        return;
    auto& transcript = static_cast<Transcript&>(view);
    if (!view.activeChannel.empty()) {
        if (!view.unreadChannels.count(view.activeChannel))
            transcript.firstUnread.reset();
        inactiveTranscripts.insert_or_assign(view.activeChannel, std::move(transcript));
    }
    visibleChatChannel.clear();
    const auto cached = inactiveTranscripts.find(id);
    if (cached == inactiveTranscripts.end()) {
        transcript = readTranscript(id);
    } else {
        transcript = std::move(cached->second);
        inactiveTranscripts.erase(cached);
    }
    view.activeChannel = std::move(id);
}

void ChatWindow::publishChannelsLocked() {
    view.channels = roomChannels.visible();
    view.mainChannel = roomChannels.mainId();
    for (auto it = view.unreadChannels.begin(); it != view.unreadChannels.end();) {
        if (!roomChannels.contains(it->first))
            it = view.unreadChannels.erase(it);
        else
            ++it;
    }
    if (followsMainChannel || !roomChannels.contains(view.activeChannel))
        switchChannelLocked(view.mainChannel);
}

bool ChatWindow::selectChannel(std::string_view id) {
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || !roomChannels.contains(id))
        return false;
    followsMainChannel = false;
    if (id != view.activeChannel) {
        switchChannelLocked(std::string(id));
        ++view.revision;
    }
    return true;
}

bool ChatWindow::saveChannelChangeLocked(const ChannelChange& change) {
    auto updated = roomChannels;
    updated.apply(change);
    return saveChannelsLocked(std::move(updated));
}

bool ChatWindow::saveChannelsLocked(RoomChannels updated) {
    auto saved = updateRoomChannels(view.roomCode, updated);
    if (!saved)
        return false;
    roomChannels = std::move(*saved);
    publishChannelsLocked();
    ++view.revision;
    return true;
}

bool ChatWindow::createChannel(std::string_view name) {
    const auto first = name.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return false;
    name = name.substr(first, name.find_last_not_of(" \t") - first + 1);
    if (!quic::validUsername(name))
        return false;
    const auto id = quic::makeMessageOrigin();
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || id.empty() ||
        std::any_of(view.channels.begin(), view.channels.end(),
                    [&](const auto& channel) { return channel.name == name; })) {
        return false;
    }
    if (roomChannels.lastPosition() == std::numeric_limits<std::uint64_t>::max() ||
        roomChannels.orderRevision() == std::numeric_limits<std::uint64_t>::max())
        return false;
    auto updated = roomChannels;
    updated.apply({ChannelChange::Kind::Create, id, std::string(name)});
    updated.apply({ChannelChange::Kind::Position,
                   id,
                   {},
                   roomChannels.orderRevision() + 1,
                   id,
                   roomChannels.lastPosition() + 1});
    return saveChannelsLocked(std::move(updated));
}

bool ChatWindow::removeChannel(std::string_view id) {
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || view.channels.size() <= 1 || !roomChannels.contains(id))
        return false;
    return saveChannelChangeLocked({ChannelChange::Kind::Remove, std::string(id), {}});
}

bool ChatWindow::setMainChannel(std::string_view id) {
    const auto author = quic::makeMessageOrigin();
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || author.empty() || !roomChannels.contains(id) ||
        roomChannels.mainRevision() == std::numeric_limits<std::uint64_t>::max())
        return false;
    return saveChannelChangeLocked(
        {ChannelChange::Kind::Main, std::string(id), {}, roomChannels.mainRevision() + 1, author});
}

bool ChatWindow::moveChannel(std::string_view id, std::string_view target, bool afterTarget) {
    const auto author = quic::makeMessageOrigin();
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || author.empty() || id == target ||
        roomChannels.orderRevision() == std::numeric_limits<std::uint64_t>::max())
        return false;
    auto ordered = roomChannels.visible();
    const auto from =
        std::find_if(ordered.begin(), ordered.end(), [&](const auto& channel) { return channel.id == id; });
    const auto anchor = std::find_if(ordered.begin(), ordered.end(),
                                     [&](const auto& channel) { return channel.id == target; });
    if (from == ordered.end() || anchor == ordered.end())
        return false;
    const auto before = anchor + static_cast<int>(afterTarget);
    if (before == from || before == from + 1)
        return true;
    if (from < before)
        std::rotate(from, from + 1, before);
    else
        std::rotate(before, from, from + 1);
    const auto revision = roomChannels.orderRevision() + 1;
    auto updated = roomChannels;
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        updated.apply({ChannelChange::Kind::Position, ordered[i].id, {}, revision, author, i + 1});
    }
    return saveChannelsLocked(std::move(updated));
}

bool ChatWindow::applyRemoteChannelChange(const ChannelChange& change) {
    const std::lock_guard lock(viewMutex);
    if (!roomMode || view.context.empty() || !roomChannels.apply(change))
        return false;
    auto saved = updateRoomChannels(view.roomCode, roomChannels);
    if (saved)
        roomChannels = std::move(*saved);
    else
        view.status = "Could not save the room channels locally.";
    publishChannelsLocked();
    ++view.revision;
    return true;
}

std::string ChatWindow::channelFrames() const {
    const std::lock_guard lock(viewMutex);
    return roomChannels.frames();
}

std::optional<std::string> ChatWindow::channelMessageHeader(std::string_view id) const {
    const std::lock_guard lock(viewMutex);
    const auto channel = std::find_if(view.channels.begin(), view.channels.end(),
                                      [&](const auto& item) { return item.id == id; });
    if (channel == view.channels.end())
        return std::nullopt;
    if (id == generalChannel)
        return std::string{};
    return channelFrame({ChannelChange::Kind::Create, channel->id, channel->name}) + '\n';
}

bool ChatWindow::refresh(View& output) const {
    const std::lock_guard lock(viewMutex);
    if (output.revision == view.revision) {
        if (!(output.screen == view.screen))
            output.screen = view.screen;
        return false;
    }
    output = view;
    return true;
}

void ChatWindow::setSender(std::function<bool(const std::string&)> send) {
    if (send) {
        setRoomSender(
            [send = std::move(send)](const std::string& message, std::string_view) { return send(message); });
    } else {
        setRoomSender({});
    }
}

void ChatWindow::setRoomSender(std::function<bool(const std::string&, std::string_view)> send) {
    const std::lock_guard lock(senderMutex);
    sender = std::move(send);
    bool stop;
    {
        const std::lock_guard viewLock(viewMutex);
        stop = closed || pendingRoom.has_value();
    }
    if (sender && stop)
        sender("/quit", {});
}

bool ChatWindow::send(const std::string& message, std::string_view expectedChannel) {
    if (message.empty() || message.size() > quic::maxChatMessageBytes ||
        message.find_first_of("\r\n") != std::string::npos)
        return false;
    std::string channel;
    {
        const std::lock_guard lock(viewMutex);
        if ((roomMode ? view.context.empty() || view.activeChannel.empty() : !view.connected) ||
            (!expectedChannel.empty() && expectedChannel != view.activeChannel))
            return false;
        channel = view.activeChannel;
        if (roomMode)
            followsMainChannel = false;
    }
    const std::lock_guard lock(senderMutex);
    return sender && sender(message, channel);
}

} // namespace pearsonal
