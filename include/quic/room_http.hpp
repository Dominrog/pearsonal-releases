#pragma once

#include <string>
#include <string_view>
#include <optional>

namespace pearsonal {
struct AppSettings;
}

namespace pearsonal::quic {

struct RoomResponse {
    unsigned long status = 0;
    std::string body;
};

class Tracker {
public:
    static constexpr std::string_view readyMessage = "Tracker is ready.";
    /// @brief Resolves the tracker configured by the user.
    static std::optional<Tracker> fromSettings(const AppSettings& settings);
    /// @brief Validates and parses a custom HTTPS origin.
    static std::optional<Tracker> fromUrl(std::string_view url);
    /// @brief Posts a room command to this tracker.
    RoomResponse post(const std::wstring& path, std::string_view body, std::string_view token = {}) const;
    /// @brief Checks whether the tracker and its room storage are ready.
    std::string test() const;
    /// @brief Scopes a room code to this tracker's local storage.
    std::string roomKey(std::string_view code) const;
    /// @brief Checks whether this tracker owns a saved room key.
    bool ownsRoom(std::string_view key) const;

private:
    RoomResponse request(const wchar_t* method, const std::wstring& path, std::string_view body,
                         std::string_view token) const;
    std::wstring host;
    unsigned short port = 443;
    std::string roomPrefix;
};

/// @brief Returns the printable room code from a locally scoped storage key.
std::string trackerRoomCode(std::string_view key);

} // namespace pearsonal::quic
