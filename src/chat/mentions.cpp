#include "chat/mentions.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <string>
#include <utility>

namespace pearsonal {
namespace {

std::wstring wide(std::string_view text) {
    if (text.empty())
        return {};
    const auto size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (!length)
        return {};
    std::wstring result(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), length);
    return result;
}

bool startsWith(std::wstring_view text, std::wstring_view prefix) {
    return !prefix.empty() && text.size() >= prefix.size() &&
           CompareStringOrdinal(text.data(), static_cast<int>(prefix.size()), prefix.data(),
                                static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

bool boundary(wchar_t character) {
    WORD type = 0;
    return character != L'_' && character != L'@' && GetStringTypeW(CT_CTYPE1, &character, 1, &type) &&
           (type & (C1_SPACE | C1_PUNCT));
}

bool nameAt(std::wstring_view text, std::wstring_view name) {
    return startsWith(text, name) && (text.size() == name.size() || boundary(text[name.size()]));
}

} // namespace

std::optional<std::size_t> mentionStart(std::string_view text, std::size_t cursor) {
    const auto typed = text.substr(0, std::min(cursor, text.size()));
    const auto at = typed.rfind('@');
    if (at == std::string_view::npos)
        return std::nullopt;
    if (at) {
        const auto preceding = wide(typed.substr(0, at));
        if (preceding.empty() || !boundary(preceding.back()))
            return std::nullopt;
    }
    return at;
}

bool mentionPrefix(std::string_view name, std::string_view prefix) {
    return prefix.empty() || startsWith(wide(name), wide(prefix));
}

std::vector<MentionRange> findMentions(std::string_view text,
                                       const std::vector<std::string_view>& roomNames) {
    if (roomNames.empty() || text.find('@') == std::string_view::npos)
        return {};
    const auto message = wide(text);
    std::vector<std::pair<std::string_view, std::wstring>> names;
    for (const auto name : roomNames)
        names.emplace_back(name, wide(name));
    const auto utf8Length = [](std::wstring_view part) {
        return part.empty() ? std::size_t{0}
                            : static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, part.data(),
                                                                           static_cast<int>(part.size()),
                                                                           nullptr, 0, nullptr, nullptr));
    };
    std::vector<MentionRange> result;
    for (auto at = message.find(L'@'); at != std::wstring::npos; at = message.find(L'@', at + 1)) {
        if (at && !boundary(message[at - 1]))
            continue;
        const auto rest = std::wstring_view(message).substr(at + 1);
        std::size_t length = 0;
        std::string_view matched;
        for (const auto& [name, candidate] : names) {
            if (candidate.size() > length && nameAt(rest, candidate)) {
                length = candidate.size();
                matched = name;
            }
        }
        if (!matched.empty()) {
            const auto begin = utf8Length(std::wstring_view(message).substr(0, at));
            const auto bytes = utf8Length(std::wstring_view(message).substr(at, length + 1));
            result.push_back({begin, begin + bytes, matched});
            at += length;
        }
    }
    return result;
}

bool hasMention(std::string_view text, std::string_view name,
                const std::vector<std::string_view>& roomNames) {
    if (name.empty())
        return false;
    auto names = roomNames;
    names.push_back(name);
    const auto mentions = findMentions(text, names);
    const auto target = wide(name);
    return std::any_of(mentions.begin(), mentions.end(), [&](const auto& mention) {
        const auto candidate = wide(mention.name);
        return candidate.size() == target.size() && startsWith(candidate, target);
    });
}

} // namespace pearsonal
