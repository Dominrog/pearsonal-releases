#include "chat/room_channels.hpp"
#include "quic/ring_messages.hpp"

#include <algorithm>
#include <charconv>
#include <tuple>

namespace pearsonal {
namespace {

bool validIdentifier(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::string_view nextField(std::string_view& text) {
    const auto space = text.find(' ');
    const auto field = text.substr(0, space);
    text.remove_prefix(space == std::string_view::npos ? text.size() : space + 1);
    return field;
}

} // namespace

bool validChannelId(std::string_view id) {
    return id == generalChannel || validIdentifier(id);
}

std::string channelFrame(const ChannelChange& change) {
    switch (change.kind) {
    case ChannelChange::Kind::Create:
        return "c1 add " + change.id + ' ' + change.name;
    case ChannelChange::Kind::Remove:
        return "c1 del " + change.id;
    case ChannelChange::Kind::Main:
        return "c1 main " + change.id + ' ' + std::to_string(change.revision) + ' ' + change.author;
    case ChannelChange::Kind::Position:
        return "c1 pos " + change.id + ' ' + std::to_string(change.revision) + ' ' + change.author + ' ' +
               std::to_string(change.position);
    }
    return {};
}

std::optional<ChannelChange> parseChannelFrame(std::string_view frame) {
    if (nextField(frame) != "c1")
        return std::nullopt;
    const auto kind = nextField(frame);
    const auto id = nextField(frame);
    if (!validChannelId(id))
        return std::nullopt;
    if (kind == "add" && id != generalChannel && quic::validUsername(frame)) {
        return ChannelChange{ChannelChange::Kind::Create, std::string(id), std::string(frame)};
    }
    if (kind == "del" && frame.empty()) {
        return ChannelChange{ChannelChange::Kind::Remove, std::string(id), {}};
    }
    if (kind == "main" || kind == "pos") {
        const auto revision = nextField(frame);
        const auto author = nextField(frame);
        const auto positive = [](std::string_view text, std::uint64_t& value) {
            if (text.empty())
                return false;
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, value);
            return parsed.ec == std::errc{} && parsed.ptr == end && value != 0;
        };
        std::uint64_t value = 0, position = 0;
        if (!validIdentifier(author) || !positive(revision, value))
            return std::nullopt;
        if (kind == "main" && frame.empty())
            return ChannelChange{ChannelChange::Kind::Main, std::string(id), {}, value, std::string(author)};
        if (kind == "pos" && positive(frame, position))
            return ChannelChange{ChannelChange::Kind::Position, std::string(id), {}, value,
                                 std::string(author),           position};
    }
    return std::nullopt;
}

bool RoomChannels::apply(const ChannelChange& change) {
    if (change.kind == ChannelChange::Kind::Position) {
        const auto current = positions.find(change.id);
        if (current != positions.end() &&
            std::tie(change.revision, change.author, change.position) <=
                std::tie(current->second.revision, current->second.author, current->second.position))
            return false;
        positions.insert_or_assign(change.id, change);
        return true;
    }
    if (change.kind == ChannelChange::Kind::Main) {
        if (std::tie(change.revision, change.author, change.id) <=
            std::tie(main.revision, main.author, main.id)) {
            return false;
        }
        main = change;
        return true;
    }

    auto& entry = entries[change.id];
    if (entry.removed)
        return false;
    if (change.kind == ChannelChange::Kind::Remove) {
        // Keep the ID as a tombstone so reconnecting peers cannot bring back a removed channel.
        entry = {{}, true};
        return true;
    }
    if (!entry.name.empty() && entry.name <= change.name)
        return false;
    entry.name = change.name;
    return true;
}

bool RoomChannels::merge(const RoomChannels& other) {
    bool changed = false;
    for (const auto& [id, entry] : other.entries) {
        if (entry.removed)
            changed |= apply({ChannelChange::Kind::Remove, id, {}});
        else if (id != generalChannel)
            changed |= apply({ChannelChange::Kind::Create, id, entry.name});
    }
    if (other.main.revision)
        changed |= apply(other.main);
    for (const auto& entry : other.positions)
        changed |= apply(entry.second);
    return changed;
}

bool RoomChannels::hasVisibleChannels() const {
    return std::any_of(entries.begin(), entries.end(),
                       [](const auto& entry) { return !entry.second.removed; });
}

bool RoomChannels::contains(std::string_view id) const {
    const auto entry = entries.find(id);
    if (entry != entries.end() && !entry->second.removed)
        return true;
    // Independent removals can meet after a partition. Keep general usable if all channels were removed.
    return id == generalChannel && !hasVisibleChannels();
}

std::vector<RoomChannel> RoomChannels::visible() const {
    std::vector<RoomChannel> channels;
    for (const auto& [id, entry] : entries) {
        if (!entry.removed)
            channels.push_back({id, entry.name});
    }
    if (channels.empty())
        channels.push_back({std::string(generalChannel), "general"});
    const auto position = [&](const std::string& id) {
        const auto entry = positions.find(id);
        return entry == positions.end() ? std::uint64_t{0} : entry->second.position;
    };
    std::sort(channels.begin(), channels.end(), [&](const auto& left, const auto& right) {
        return std::tuple(position(left.id), left.name, left.id) <
               std::tuple(position(right.id), right.name, right.id);
    });
    return channels;
}

std::uint64_t RoomChannels::orderRevision() const {
    std::uint64_t value = 0;
    for (const auto& entry : positions)
        value = std::max(value, entry.second.revision);
    return value;
}

std::uint64_t RoomChannels::lastPosition() const {
    std::uint64_t value = 0;
    for (const auto& entry : positions)
        value = std::max(value, entry.second.position);
    return value;
}

std::string RoomChannels::mainId() const {
    if (contains(main.id))
        return main.id;
    if (contains(generalChannel))
        return std::string(generalChannel);
    return visible().front().id;
}

std::string RoomChannels::frames() const {
    std::string result;
    for (const auto& [id, entry] : entries) {
        if (entry.removed)
            result += channelFrame({ChannelChange::Kind::Remove, id, {}}) + '\n';
        else if (id != generalChannel)
            result += channelFrame({ChannelChange::Kind::Create, id, entry.name}) + '\n';
    }
    if (main.revision)
        result += channelFrame(main) + '\n';
    for (const auto& entry : positions)
        result += channelFrame(entry.second) + '\n';
    return result;
}

} // namespace pearsonal
