#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pearsonal {

inline constexpr std::string_view generalChannel = "general";

/// @brief Checks whether a channel identifier matches the wire format.
bool validChannelId(std::string_view id);

struct RoomChannel {
    std::string id;
    std::string name;
};

struct ChannelChange {
    enum class Kind { Create, Remove, Main, Position };
    Kind kind;
    std::string id;
    std::string name;
    std::uint64_t revision = 0;
    std::string author;
    std::uint64_t position = 0;
};

/// @brief Serializes a channel change for transfer to peers.
std::string channelFrame(const ChannelChange& change);
/// @brief Validates and decodes a channel-management frame.
std::optional<ChannelChange> parseChannelFrame(std::string_view frame);

class RoomChannels {
public:
    /// @brief Applies a channel change according to its revision.
    bool apply(const ChannelChange& change);
    /// @brief Reconciles this snapshot with channel changes from another participant.
    bool merge(const RoomChannels& other);
    /// @brief Reports whether a channel exists and remains visible.
    bool contains(std::string_view id) const;
    /// @brief Returns visible channels in their configured order.
    std::vector<RoomChannel> visible() const;
    /// @brief Returns the identifier of the current main channel.
    std::string mainId() const;

    /// @brief Returns the revision of the main-channel choice.
    std::uint64_t mainRevision() const {
        return main.revision;
    }

    /// @brief Returns the revision of the channel order.
    std::uint64_t orderRevision() const;
    /// @brief Returns the greatest saved channel position.
    std::uint64_t lastPosition() const;
    /// @brief Serializes the channel state for synchronization with a peer.
    std::string frames() const;

private:
    struct Entry {
        std::string name;
        bool removed = false;
    };

    /// @brief Reports whether the room has a visible chat channel.
    bool hasVisibleChannels() const;

    std::map<std::string, Entry, std::less<>> entries{{std::string(generalChannel), {"general"}}};
    std::map<std::string, ChannelChange, std::less<>> positions;
    ChannelChange main{ChannelChange::Kind::Main, std::string(generalChannel), {}};
};

} // namespace pearsonal
