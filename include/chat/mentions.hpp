#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace pearsonal {

/// @brief Finds the mention being edited at a UTF-8 byte position.
std::optional<std::size_t> mentionStart(std::string_view text, std::size_t cursor);

/// @brief Checks whether the name begins with the typed mention prefix, ignoring case.
bool mentionPrefix(std::string_view name, std::string_view prefix);

struct MentionRange {
    std::size_t begin;
    std::size_t end;
    std::string_view name;
};

/// @brief Finds the UTF-8 byte ranges of complete mentions in a message.
std::vector<MentionRange> findMentions(std::string_view text, const std::vector<std::string_view>& roomNames);

/// @brief Finds a complete mention, preferring longer matching names in the room.
bool hasMention(std::string_view text, std::string_view name, const std::vector<std::string_view>& roomNames);

} // namespace pearsonal
