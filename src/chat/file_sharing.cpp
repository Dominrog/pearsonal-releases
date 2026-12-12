#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "chat/file_sharing.hpp"
#include "chat/chat_attachment.hpp"
#include "chat/file_store.hpp"
#include "quic/ring_messages.hpp"
#include "voice/voice_chat.hpp"
#include "ui/chat_window.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace pearsonal::quic {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr size_t chunkBytes = 1800;
constexpr size_t blockBytes = 32768;
constexpr auto offerInterval = 10s;
constexpr auto offerLifetime = 35s;
constexpr auto requestTimeout = 5s;
constexpr auto routeLifetime = 20s;
constexpr unsigned maxAttempts = 4;
constexpr std::size_t maxPendingAutoImages = 128;
constexpr std::size_t maxConcurrentAutoImages = 2;

/// @brief Returns the active byte limit for automatic image downloads.
std::uint64_t imageLimit(const AppSettings& settings) {
    return static_cast<std::uint64_t>(settings.autoDownloadImageLimitMb) * 1'000'000;
}

bool decodableImage(const std::filesystem::path& path) {
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE)
        return false;
    const bool valid = static_cast<bool>(loadAttachmentImage(path.wstring(), 64));
    if (SUCCEEDED(apartment))
        CoUninitialize();
    return valid;
}

std::string_view field(std::string_view& text) {
    const auto space = text.find(' ');
    const auto result = text.substr(0, space);
    text.remove_prefix(space == std::string_view::npos ? text.size() : space + 1);
    return result;
}

bool readNumber(std::string_view text, std::uint64_t& value) {
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

void removeTemporary(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::remove(path, error);
}

} // namespace

class RoomFiles::State {
public:
    State(ChatWindow& window, std::string room, std::string origin, Send send, Broadcast broadcast,
          Attach attach, ClipPlayback playSound)
        : window(window), room(std::move(room)), origin(std::move(origin)), send(std::move(send)),
          broadcast(std::move(broadcast)), attach(std::move(attach)), playSound(std::move(playSound)) {}

    void start() {
        stopped = false;
        worker = std::thread([this] { run(); });
    }

    void stop() {
        stopped = true;
        wake.notify_one();
        if (worker.joinable())
            worker.join();
    }

    struct AutoImage {
        std::string author;
        std::uint64_t size;
        Clock::time_point expires;
    };
    enum class EventKind { Packet, Announce, Action, ChatImage };

    struct Event {
        EventKind kind;
        int peer = 0;
        FileAction action = FileAction::Share;
        std::string text;
        std::wstring path;
        std::optional<AutoImage> image;
    };

    /// @brief Queues work and wakes the file-transfer thread.
    void enqueue(Event event) {
        const std::lock_guard lock(mutex);
        if (stopped)
            return;
        if ((event.kind == EventKind::Packet || event.kind == EventKind::ChatImage) && events.size() >= 4096)
            return;
        events.push_back(std::move(event));
        wake.notify_one();
    }

    void considerChatImage(std::string_view text, std::string_view author) {
        if (const auto reply = parseChatReply(text))
            text = reply->text;
        if (text.substr(0, attachmentPrefix.size()) != attachmentPrefix)
            return;
        const auto preferences = window.settings();
        if (!preferences->autoDownloadChatImages || !validFileHex(author, 32))
            return;
        const auto attachment = parseChatAttachment(text);
        if (!attachment || !attachment->size || attachment->size > imageLimit(*preferences) ||
            attachmentMedia(attachment->name) != AttachmentMedia::Image)
            return;
        enqueue({EventKind::ChatImage,
                 0,
                 FileAction::Share,
                 attachment->hash,
                 {},
                 AutoImage{std::string(author), attachment->size, Clock::now() + offerLifetime}});
    }

private:
    struct Source {
        int via;
        std::uint64_t sequence;
        Clock::time_point expires;
    };

    struct Offer {
        SharedFile file;
        std::map<std::string, Source, std::less<>> sources;
    };

    struct Route {
        int previous;
        int next = 0;
        Clock::time_point expires;
    };

    struct Download {
        SharedFile file;
        std::filesystem::path temporary;
        winrt::handle output;
        std::string request;
        std::uint64_t received = 0;
        std::uint64_t blockEnd = 0;
        unsigned attempts = 0;
        int via = 0;
        Clock::time_point expires{};
        bool autoImage = false;
    };

    /// @brief Processes file protocol events and advances active transfers.
    void run() {
        installed = loadFileIndex(room);
        soundboard = loadSoundboardCatalog(room);
        refreshLocalFiles();
        nextOffer = Clock::now();
        while (!stopped) {
            std::deque<Event> batch;
            {
                std::unique_lock lock(mutex);
                wake.wait_for(lock, 150ms, [this] { return stopped || !events.empty(); });
                batch.swap(events);
            }
            for (const auto& event : batch) {
                if (stopped)
                    break;
                if (event.kind == EventKind::Packet)
                    receivePacket(event.peer, event.text);
                else if (event.kind == EventKind::Announce)
                    nextOffer = Clock::now();
                else if (event.kind == EventKind::ChatImage) {
                    if (autoImages.size() < maxPendingAutoImages && !availableLocally.count(event.text) &&
                        !downloads.count(event.text) && !retryDownloads.count(event.text)) {
                        autoImages.try_emplace(event.text, *event.image);
                    }
                } else if (event.action == FileAction::Download)
                    beginDownload(event.text);
                else if (event.action == FileAction::CancelDownload) {
                    if (const auto download = downloads.find(event.text); download != downloads.end()) {
                        failDownload(download, "Download cancelled.");
                    }
                } else if (event.action == FileAction::Open)
                    openLocalFile(event.text);
                else if (event.action == FileAction::PlayClip)
                    playBoardSound(event.text);
                else if (event.action == FileAction::AddSound) {
                    if (validSoundName(event.text))
                        addLocalFile(event.path, {}, {}, event.text);
                    else
                        status = "Enter a sound name.";
                } else if (event.action == FileAction::RenameClip) {
                    std::string_view change = event.text;
                    const auto hash = field(change);
                    if (isBoardSound(hash) && validSoundName(change))
                        editBoardSound(hash, change);
                } else if (event.action == FileAction::DeleteClip) {
                    if (isBoardSound(event.text))
                        editBoardSound(event.text, {});
                } else if (event.action == FileAction::Attach)
                    addLocalFile(event.path, {}, event.text);
                else
                    addLocalFile(event.path, event.action == FileAction::Locate ? event.text : std::string{});
            }
            if (stopped)
                break;
            tick();
            publish();
        }
        for (auto& entry : downloads) {
            entry.second.output.close();
            removeTemporary(entry.second.temporary);
        }
    }

    void openLocalFile(const std::string& hash) {
        const auto file = installed.find(hash);
        if (file != installed.end() && revealTrackedFile(file->second)) {
            status.clear();
        } else {
            refreshLocalFiles();
            status = "Could not open the file location in Explorer.";
        }
    }

    bool isBoardSound(std::string_view hash) const {
        if (const auto item = soundboard.find(hash); item != soundboard.end())
            return !item->second.name.empty();
        const auto local = installed.find(hash);
        const auto offer = offers.find(hash);
        return (local != installed.end() && local->second.file.soundboard) ||
               (offer != offers.end() && offer->second.file.soundboard);
    }

    std::string soundboardFrame(std::string_view hash, const SoundboardEntry& entry) const {
        auto frame =
            "f1 clip " + std::string(hash) + ' ' + std::to_string(entry.revision) + ' ' + entry.author;
        if (!entry.name.empty())
            frame += ' ' + encodeFileBytes(entry.name);
        return frame;
    }

    /// @brief Applies a soundboard edit after validating its revision.
    bool applyBoardSound(std::string_view hash, const SoundboardEntry& entry) {
        if (const auto current = soundboard.find(hash);
            current != soundboard.end() && !entry.newerThan(current->second)) {
            return false;
        }
        if (!saveSoundboardEntry(room, hash, entry))
            status = "Could not save the soundboard locally.";
        soundboard.insert_or_assign(std::string(hash), entry);
        if (entry.name.empty() && soundToPlay == hash)
            soundToPlay.clear();
        return true;
    }

    void editBoardSound(std::string_view hash, std::string_view name) {
        const auto prior = soundboard.find(hash);
        const auto revision = prior == soundboard.end() ? 0 : prior->second.revision;
        if (revision == std::numeric_limits<std::uint64_t>::max())
            return;
        const SoundboardEntry entry{revision + 1, origin, std::string(name)};
        status.clear();
        if (applyBoardSound(hash, entry))
            broadcast(0, soundboardFrame(hash, entry));
    }

    void receiveBoardSound(int via, std::string_view rest, std::string_view frame) {
        const auto hash = field(rest);
        std::uint64_t revision = 0;
        if (!validFileHex(hash, 64) || !readNumber(field(rest), revision) || !revision)
            return;
        const auto author = field(rest);
        if (!validFileHex(author, 32) || rest.size() > 2 * maxSoundNameBytes)
            return;
        const auto name = decodeFileBytes(rest);
        if (!name || (!rest.empty() && !validSoundName(*name)))
            return;
        if (applyBoardSound(hash, {revision, std::string(author), *name}))
            broadcast(via, std::string(frame));
    }

    void playBoardSound(const std::string& hash) {
        soundToPlay.clear();
        if (!playSound || !isBoardSound(hash))
            return;
        const auto local = installed.find(hash);
        const auto offer = offers.find(hash);
        const bool sharedSound = offer != offers.end() && offer->second.file.soundboard;
        if (local != installed.end() && local->second.file.size <= maxSoundboardFileBytes &&
            soundboardFileName(local->second.file.name)) {
            if (const auto handle = openTrackedFile(local->second)) {
                status.clear();
                playSound(trackedFilePath(handle.get()), window.settings()->soundboardGainDb(hash));
                return;
            }
            refreshLocalFiles();
        }
        if (!sharedSound) {
            status = "No peer with this sound is currently reachable.";
            return;
        }
        beginDownload(hash);
        if (downloads.count(hash))
            soundToPlay = hash;
    }

    void addLocalFile(const std::filesystem::path& path, const std::string& expected,
                      std::string_view channel = {}, std::string_view soundName = {}) {
        const bool addingSound = !soundName.empty();
        status = "Checking file...";
        publish();
        if (addingSound && loadSoundboardClip(path.wstring()).empty()) {
            status = "Choose a playable WAV or MP3 up to 10 seconds and 8 MB.";
            return;
        }
        auto file = inspectSharedFile(path, stopped);
        if (!file || (!expected.empty() && file->file.hash != expected)) {
            status =
                expected.empty() ? "Could not read the file." : "This file does not match the shared file.";
            if (!channel.empty())
                window.setStatus("Could not read the attachment.");
            return;
        }
        if (!expected.empty()) {
            const auto prior = offers.find(expected);
            if (prior != offers.end() && prior->second.file.size == file->file.size) {
                file->file.name = prior->second.file.name;
                file->file.soundboard = prior->second.file.soundboard;
            }
        }
        const auto attachmentName = file->file.name;
        const auto existing = installed.find(file->file.hash);
        if (!addingSound && existing != installed.end() && existing->second.file.soundboard) {
            file->file = existing->second.file;
        }
        file->file.soundboard |= addingSound;
        const bool saved = saveFileIndexEntry(room, *file);
        const auto hash = file->file.hash;
        availableLocally.insert(hash);
        localPaths[hash] = file->path.wstring();
        installed.insert_or_assign(hash, std::move(*file));
        nextOffer = Clock::now();
        if (addingSound)
            editBoardSound(hash, soundName);
        if (!addingSound || status.empty())
            status = saved ? (addingSound        ? "Sound added to the room."
                              : expected.empty() ? "File shared with the room."
                                                 : "File found.")
                           : "Available for this session. Could not save the file index.";
        if (!channel.empty() && attach) {
            const auto& tracked = installed.at(hash);
            auto attachment = tracked.file;
            attachment.name = attachmentName;
            const auto message = makeChatAttachment(attachment, tracked.path.wstring());
            if (!stopped)
                attach(message, channel);
        }
    }

    /// @brief Updates which tracked copies remain available on this device.
    void refreshLocalFiles() {
        availableLocally.clear();
        localPaths.clear();
        for (const auto& [hash, file] : installed) {
            if (const auto handle = openTrackedFile(file)) {
                availableLocally.insert(hash);
                localPaths.emplace(hash, trackedFilePath(handle.get()));
            }
        }
    }

    /// @brief Publishes the file hashes this device can serve.
    void announceFiles() {
        refreshLocalFiles();
        for (const auto& hash : availableLocally) {
            const auto& file = installed.at(hash).file;
            broadcast(0, std::string(file.soundboard ? "f1 sound " : "f1 offer ") + origin + ' ' +
                             std::to_string(++sequence) + ' ' + hash + ' ' + std::to_string(file.size) + ' ' +
                             encodeFileBytes(file.name));
        }
        for (const auto& [hash, entry] : soundboard)
            broadcast(0, soundboardFrame(hash, entry));
    }

    bool sourceAvailable(const Offer& offer) const {
        const auto now = Clock::now();
        return std::any_of(offer.sources.begin(), offer.sources.end(),
                           [&](const auto& entry) { return entry.second.expires > now; });
    }

    /// @brief Records a route to a peer that has an available file.
    void recordOffer(int via, std::string_view rest, std::string_view frame, bool soundboard) {
        const auto source = field(rest);
        std::uint64_t version = 0, size = 0;
        if (source == origin || !validFileHex(source, 32) || !readNumber(field(rest), version) || !version)
            return;
        const auto hash = field(rest);
        if (!validFileHex(hash, 64) || !readNumber(field(rest), size) ||
            size > static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max()) || rest.size() > 2040)
            return;
        const auto name = decodeFileBytes(rest);
        if (!name || !validSharedFileName(*name) ||
            (soundboard && (!size || size > maxSoundboardFileBytes || !soundboardFileName(*name))))
            return;

        auto [offer, inserted] =
            offers.try_emplace(std::string(hash), Offer{{std::string(hash), *name, size, soundboard}, {}});
        if (offer->second.file.size != size)
            return;
        auto& sources = offer->second.sources;
        const auto previous = sources.find(source);
        if (previous != sources.end() && previous->second.sequence >= version)
            return;
        if (soundboard && !offer->second.file.soundboard) {
            offer->second.file.soundboard = true;
            offer->second.file.name = *name;
        }
        sources.insert_or_assign(std::string(source), Source{via, version, Clock::now() + offerLifetime});
        broadcast(via, std::string(frame));
    }

    /// @brief Initializes or resumes a transfer for a known attachment.
    void beginDownload(const std::string& hash, bool autoImage = false) {
        const auto offer = offers.find(hash);
        if (availableLocally.count(hash) || downloads.count(hash))
            return;
        if (offer == offers.end() || !sourceAvailable(offer->second)) {
            status = "No peer with this file is currently reachable.";
            return;
        }
        const auto folder = sharedDownloadsPath();
        std::error_code error;
        if (!folder.empty())
            std::filesystem::create_directories(folder, error);
        const auto id = makeMessageOrigin();
        if (folder.empty() || error || id.empty()) {
            status = "Could not prepare the downloads folder.";
            return;
        }
        const auto path = folder / (".pearsonal-" + id + ".part");
        const auto handle =
            CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            status = "Could not create the local download.";
            return;
        }
        auto [download, inserted] = downloads.try_emplace(hash);
        download->second.file = offer->second.file;
        download->second.temporary = path;
        download->second.output.attach(handle);
        download->second.autoImage = autoImage;
        retryDownloads.erase(hash);
        status.clear();
        requestBlock(download->second);
    }

    /// @brief Starts eligible image downloads when a source becomes available.
    void startAutomaticDownloads(Clock::time_point now) {
        if (autoImages.empty())
            return;
        const auto preferences = window.settings();
        if (!preferences->autoDownloadChatImages) {
            autoImages.clear();
            return;
        }
        auto concurrent = static_cast<std::size_t>(std::count_if(
            downloads.begin(), downloads.end(), [](const auto& entry) { return entry.second.autoImage; }));
        for (auto it = autoImages.begin(); it != autoImages.end();) {
            const auto current = it++;
            const auto& [hash, image] = *current;
            if (now >= image.expires || image.size > imageLimit(*preferences) ||
                availableLocally.count(hash) || downloads.count(hash) || retryDownloads.count(hash)) {
                autoImages.erase(current);
                continue;
            }
            if (concurrent >= maxConcurrentAutoImages)
                continue;
            const auto offer = offers.find(hash);
            if (offer == offers.end() || offer->second.file.size != image.size ||
                offer->second.file.soundboard ||
                attachmentMedia(offer->second.file.name) != AttachmentMedia::Image)
                continue;
            const auto owner = offer->second.sources.find(image.author);
            if (owner == offer->second.sources.end() || owner->second.expires <= now)
                continue;
            beginDownload(hash, true);
            if (downloads.count(hash))
                ++concurrent;
            autoImages.erase(current);
        }
    }

    /// @brief Requests the next required block from an available source.
    void requestBlock(Download& download) {
        download.request.clear();
        download.expires = Clock::now() + requestTimeout;
        ++download.attempts;
        const auto offer = offers.find(download.file.hash);
        if (offer == offers.end())
            return;
        std::vector<std::pair<std::string_view, int>> sources;
        for (const auto& [id, source] : offer->second.sources) {
            if (source.expires > Clock::now())
                sources.emplace_back(id, source.via);
        }
        if (sources.empty())
            return;
        const auto& [source, via] = sources[(download.attempts - 1) % sources.size()];
        const auto id = makeMessageOrigin();
        if (id.empty())
            return;
        const auto frame = "f1 get " + id + ' ' + std::string(source) + ' ' + download.file.hash + ' ' +
                           std::to_string(download.received);
        if (!send(via, frame))
            return;
        download.request = id;
        download.via = via;
        download.blockEnd =
            download.received + std::min<std::uint64_t>(blockBytes, download.file.size - download.received);
    }

    /// @brief Reads and sends a requested block from a verified local copy.
    bool serveBlock(int via, std::string_view request, std::string_view hash, std::uint64_t offset) {
        const auto source = installed.find(hash);
        if (source == installed.end() || offset > source->second.file.size)
            return false;
        const auto file = openTrackedFile(source->second);
        if (!file)
            return false;
        LARGE_INTEGER start{};
        start.QuadPart = static_cast<LONGLONG>(offset);
        if (!SetFilePointerEx(file.get(), start, nullptr, FILE_BEGIN))
            return false;

        std::array<char, blockBytes> buffer{};
        const auto length =
            static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(), source->second.file.size - offset));
        DWORD read = 0;
        if (length && (!ReadFile(file.get(), buffer.data(), length, &read, nullptr) || read != length))
            return false;
        const auto prefix = "f1 data " + std::string(request) + ' ';
        if (!length)
            return send(via, prefix + std::to_string(offset) + " -");
        std::string response;
        for (size_t cursor = 0; cursor < length; cursor += chunkBytes) {
            if (!response.empty())
                response += '\n';
            const auto bytes = std::min<size_t>(chunkBytes, length - cursor);
            response += prefix + std::to_string(offset + cursor) + ' ' +
                        encodeFileBytes({buffer.data() + cursor, bytes});
        }
        return send(via, response);
    }

    /// @brief Serves a block locally or forwards the request toward another peer.
    void handleRequest(int via, std::string_view rest, std::string_view frame) {
        const auto request = field(rest);
        const auto source = field(rest);
        const auto hash = field(rest);
        std::uint64_t offset = 0;
        if (!validFileHex(request, 32) || !validFileHex(source, 32) || !validFileHex(hash, 64) ||
            !readNumber(rest, offset) || routes.find(request) != routes.end())
            return;

        auto [route, inserted] =
            routes.emplace(std::string(request), Route{via, 0, Clock::now() + routeLifetime});
        if (source == origin) {
            if (serveBlock(via, request, hash, offset))
                return;
        } else {
            const auto offer = offers.find(hash);
            if (offer != offers.end()) {
                const auto next = offer->second.sources.find(source);
                if (next != offer->second.sources.end() && next->second.expires > Clock::now() &&
                    next->second.via != via && send(next->second.via, std::string(frame))) {
                    route->second.next = next->second.via;
                    return;
                }
            }
        }
        send(via, "f1 fail " + std::string(request));
    }

    /// @brief Stops a failed transfer and reports its status to the room UI.
    void failDownload(std::map<std::string, Download>::iterator entry, const char* message) {
        if (soundToPlay == entry->first)
            soundToPlay.clear();
        retryDownloads.insert(entry->first);
        entry->second.output.close();
        removeTemporary(entry->second.temporary);
        downloads.erase(entry);
        status = message;
    }

    /// @brief Verifies the completed file before adding it to local storage.
    void finishDownload(std::map<std::string, Download>::iterator entry) {
        auto& download = entry->second;
        const bool flushed = FlushFileBuffers(download.output.get()) != 0;
        download.output.close();
        auto tracked = flushed ? inspectSharedFile(download.temporary, stopped) : std::nullopt;
        if (!tracked || tracked->file.hash != download.file.hash ||
            tracked->file.size != download.file.size) {
            failDownload(entry, "File verification failed. Please download it again.");
            return;
        }
        if (download.autoImage && !decodableImage(download.temporary)) {
            failDownload(entry, "Automatic download skipped a file Windows could not decode as an image.");
            return;
        }
        const auto saved = placeDownloadedFile(download.temporary, download.file.name);
        if (!saved) {
            failDownload(entry, "Could not place the verified file in Downloads.");
            return;
        }
        tracked->path = *saved;
        tracked->file = download.file;
        if (const auto offer = offers.find(entry->first);
            offer != offers.end() && offer->second.file.soundboard) {
            tracked->file = offer->second.file;
        }
        const bool indexed = saveFileIndexEntry(room, *tracked);
        availableLocally.insert(tracked->file.hash);
        localPaths[tracked->file.hash] = saved->wstring();
        installed.insert_or_assign(tracked->file.hash, std::move(*tracked));
        const bool play = soundToPlay == entry->first && isBoardSound(entry->first);
        const auto gain = play ? window.settings()->soundboardGainDb(entry->first) : 0;
        if (play)
            soundToPlay.clear();
        downloads.erase(entry);
        nextOffer = Clock::now();
        status =
            indexed ? "Saved to Downloads / Pearsonal." : "File downloaded. Could not save the file index.";
        if (play && playSound && !stopped)
            playSound(saved->wstring(), gain);
    }

    /// @brief Routes a returned file block to its requester or updates the local download.
    void handleReply(int via, bool failed, std::string_view rest, std::string_view frame) {
        const auto request = field(rest);
        if (!validFileHex(request, 32))
            return;
        const auto route = routes.find(request);
        if (route != routes.end()) {
            if (route->second.next == via && route->second.expires > Clock::now()) {
                send(route->second.previous, std::string(frame));
            }
            return;
        }
        const auto entry = std::find_if(downloads.begin(), downloads.end(), [&](const auto& item) {
            return item.second.request == request && item.second.via == via;
        });
        if (entry == downloads.end())
            return;
        auto& download = entry->second;
        if (failed) {
            download.request.clear();
            download.expires = Clock::now();
            return;
        }
        std::uint64_t offset = 0;
        if (!readNumber(field(rest), offset) || offset != download.received || rest.size() > 2 * chunkBytes)
            return;
        const auto bytes = rest == "-" ? std::optional<std::string>(std::in_place) : decodeFileBytes(rest);
        if (!bytes || bytes->size() > download.blockEnd - download.received ||
            (bytes->empty() && download.file.size != 0))
            return;
        if (!bytes->empty()) {
            DWORD written = 0;
            if (!WriteFile(download.output.get(), bytes->data(), static_cast<DWORD>(bytes->size()), &written,
                           nullptr) ||
                written != bytes->size()) {
                failDownload(entry, "Could not write the download.");
                return;
            }
            download.received += written;
        }
        download.expires = Clock::now() + requestTimeout;
        if (download.received == download.file.size) {
            finishDownload(entry);
        } else if (download.received == download.blockEnd) {
            download.attempts = 0;
            requestBlock(download);
        }
    }

    /// @brief Parses file protocol messages and dispatches their actions.
    void receivePacket(int via, std::string_view frame) {
        auto rest = frame;
        if (field(rest) != "f1")
            return;
        const auto kind = field(rest);
        if (kind == "offer" || kind == "sound")
            recordOffer(via, rest, frame, kind == "sound");
        else if (kind == "clip")
            receiveBoardSound(via, rest, frame);
        else if (kind == "get")
            handleRequest(via, rest, frame);
        else if (kind == "data" || kind == "fail")
            handleReply(via, kind == "fail", rest, frame);
    }

    /// @brief Expires stale routes and schedules the next transfer work.
    void tick() {
        const auto now = Clock::now();
        startAutomaticDownloads(now);
        if (now >= nextOffer) {
            nextOffer = now + offerInterval;
            announceFiles();
        }
        for (auto it = routes.begin(); it != routes.end();) {
            if (it->second.expires <= now)
                it = routes.erase(it);
            else
                ++it;
        }
        for (auto it = downloads.begin(); it != downloads.end();) {
            auto current = it++;
            auto& download = current->second;
            if (download.expires > now)
                continue;
            if (download.attempts >= maxAttempts)
                failDownload(current, "Download interrupted. Please try again.");
            else
                requestBlock(download);
        }
    }

    /// @brief Updates the UI with the current files and transfer status.
    void publish() {
        std::map<std::string, SharedFileView, std::less<>> files;
        for (const auto& [hash, offer] : offers) {
            auto& file = files[hash];
            file = {hash, offer.file.name, offer.file.size, 0, false, false, sourceAvailable(offer)};
            file.soundboard = offer.file.soundboard;
        }
        for (const auto& [hash, tracked] : installed) {
            auto& file = files[hash];
            file.hash = hash;
            if (!file.soundboard || tracked.file.soundboard)
                file.name = tracked.file.name;
            file.soundboard |= tracked.file.soundboard;
            file.size = tracked.file.size;
            file.onDevice = availableLocally.count(hash) != 0;
            file.tracked = true;
            if (const auto path = localPaths.find(hash); path != localPaths.end())
                file.localPath = path->second;
        }
        for (const auto& [hash, download] : downloads) {
            auto& file = files[hash];
            file.downloading = true;
            file.received = download.received;
        }
        for (const auto& hash : retryDownloads) {
            if (const auto file = files.find(hash); file != files.end())
                file->second.retryDownload = true;
        }
        for (const auto& [hash, entry] : soundboard) {
            if (entry.name.empty()) {
                if (const auto file = files.find(hash); file != files.end())
                    file->second.soundboard = false;
            } else {
                auto& file = files[hash];
                file.hash = hash;
                file.soundboard = true;
                file.soundName = entry.name;
            }
        }
        std::vector<SharedFileView> list;
        for (auto& entry : files)
            list.push_back(std::move(entry.second));
        window.setSharedFiles(std::move(list), status);
    }

    ChatWindow& window;
    const std::string room;
    const std::string origin;
    Send send;
    Broadcast broadcast;
    Attach attach;
    ClipPlayback playSound;
    std::atomic<bool> stopped{true};
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Event> events;
    FileIndex installed;
    SoundboardCatalog soundboard;
    std::set<std::string, std::less<>> availableLocally;
    std::map<std::string, std::wstring, std::less<>> localPaths;
    std::map<std::string, Offer, std::less<>> offers;
    std::map<std::string, Route, std::less<>> routes;
    std::map<std::string, Download> downloads;
    std::map<std::string, AutoImage> autoImages;
    std::set<std::string> retryDownloads;
    Clock::time_point nextOffer{};
    std::uint64_t sequence = 0;
    std::string status;
    std::string soundToPlay;
};

RoomFiles::RoomFiles(ChatWindow& window, std::string room, std::string origin, Send send, Broadcast broadcast,
                     Attach attach, ClipPlayback playSound)
    : state(std::make_unique<State>(window, std::move(room), std::move(origin), std::move(send),
                                    std::move(broadcast), std::move(attach), std::move(playSound))) {}

RoomFiles::~RoomFiles() {
    stop();
}

void RoomFiles::start() {
    state->start();
}

void RoomFiles::stop() {
    state->stop();
}

void RoomFiles::receive(int peer, std::string_view frame) {
    state->enqueue({State::EventKind::Packet, peer, FileAction::Share, std::string(frame), {}});
}

void RoomFiles::announce() {
    state->enqueue({State::EventKind::Announce});
}

void RoomFiles::considerChatImage(std::string_view text, std::string_view author) {
    state->considerChatImage(text, author);
}

void RoomFiles::command(FileAction action, std::string hash, std::wstring path) {
    state->enqueue({State::EventKind::Action, 0, action, std::move(hash), std::move(path)});
}

} // namespace pearsonal::quic
