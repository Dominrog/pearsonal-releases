#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace pearsonal {

enum class FileAction {
    Share,
    Download,
    Locate,
    Open,
    Attach,
    CancelDownload,
    AddSound,
    PlayClip,
    RenameClip,
    DeleteClip
};

inline constexpr std::uint64_t maxSoundboardFileBytes = 8 * 1024 * 1024;
inline constexpr int maxSoundboardSeconds = 10;

/// @brief Checks whether a filename is supported by the soundboard.
inline bool soundboardFileName(std::string_view name) {
    const auto extension = name.find_last_of('.');
    if (extension == std::string_view::npos || name.size() - extension != 4)
        return false;
    const auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    const auto a = lower(name[extension + 1]), b = lower(name[extension + 2]), c = lower(name[extension + 3]);
    return (a == 'w' && b == 'a' && c == 'v') || (a == 'm' && b == 'p' && c == '3');
}

struct SharedFileView {
    std::string hash;
    std::string name;
    std::uint64_t size = 0;
    std::uint64_t received = 0;
    bool onDevice = false;
    bool downloading = false;
    bool available = false;
    bool tracked = false;
    std::wstring localPath;
    bool retryDownload = false;
    bool soundboard = false;
    std::string soundName;

    bool operator==(const SharedFileView& other) const {
        return hash == other.hash && name == other.name && size == other.size && received == other.received &&
               onDevice == other.onDevice && downloading == other.downloading &&
               available == other.available && tracked == other.tracked && localPath == other.localPath &&
               retryDownload == other.retryDownload && soundboard == other.soundboard &&
               soundName == other.soundName;
    }
};

class ChatWindow;

namespace quic {

/// @brief Announces, downloads, and serves files shared in a room.
class RoomFiles {
public:
    using Send = std::function<bool(int, const std::string&)>;
    using Broadcast = std::function<void(int, const std::string&)>;
    using Attach = std::function<void(const std::string&, std::string_view)>;
    using ClipPlayback = std::function<void(const std::wstring&, int)>;

    RoomFiles(ChatWindow& window, std::string room, std::string origin, Send send, Broadcast broadcast,
              Attach attach = {}, ClipPlayback playSound = {});
    ~RoomFiles();
    /// @brief Starts the room's file-transfer worker.
    void start();
    /// @brief Stops transfers and joins the room's file worker.
    void stop();
    /// @brief Queues a file-protocol message from a neighboring peer.
    void receive(int peer, std::string_view frame);
    /// @brief Schedules a fresh announcement of locally available files.
    void announce();
    /// @brief Checks whether a received chat image qualifies for automatic download.
    void considerChatImage(std::string_view text, std::string_view author);
    /// @brief Queues a file or soundboard action requested by the UI.
    void command(FileAction action, std::string hash, std::wstring path);

private:
    class State;
    std::unique_ptr<State> state;
};

} // namespace quic
} // namespace pearsonal
