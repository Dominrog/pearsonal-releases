#include "quic/ring_messages.hpp"
#include "quic/mesh_channel.hpp"
#include "chat/room_channels.hpp"

#include <bcrypt.h>

#include <array>
#include <charconv>
#include <iterator>

namespace pearsonal::quic {
namespace {

template <typename Number> bool readNumber(std::string_view field, Number& number) {
    if (field.empty())
        return false;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end && number > 0;
}

std::string_view takeField(std::string_view& text) {
    const auto separator = text.find(' ');
    if (separator == std::string_view::npos)
        return {};
    const auto field = text.substr(0, separator);
    text.remove_prefix(separator + 1);
    return field;
}

} // namespace

bool validOrigin(std::string_view origin) {
    return origin.size() == 32 && origin.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool validUsername(std::string_view name) {
    if (name.empty() || name.size() > 4 * maxUsernameCharacters)
        return false;
    std::array<wchar_t, 2 * maxUsernameCharacters> wide{};
    const int length =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
                            wide.data(), static_cast<int>(wide.size()));
    if (!length)
        return false;
    std::array<WORD, 2 * maxUsernameCharacters> types{};
    if (!GetStringTypeW(CT_CTYPE1, wide.data(), length, types.data()))
        return false;
    bool visible = false;
    int characters = 0;
    for (int i = 0; i < length; ++i) {
        const auto c = wide[i];
        if ((types[i] & C1_CNTRL) || c == 0x2028 || c == 0x2029 || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069))
            return false;
        if (!IS_LOW_SURROGATE(c))
            ++characters;
        if (!(types[i] & (C1_SPACE | C1_BLANK)) && c != 0x200b && c != 0x200c && c != 0x200d && c != 0xfeff)
            visible = true;
    }
    return visible && characters <= maxUsernameCharacters;
}

std::string makeMessageOrigin() {
    std::array<unsigned char, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return {};

    constexpr std::string_view hex = "0123456789abcdef";
    std::string id;
    id.reserve(random.size() * 2);
    for (const auto byte : random) {
        id += hex[byte >> 4];
        id += hex[byte & 0x0F];
    }
    return id;
}

std::optional<RingMessage> parseRingMessage(std::string_view packet) {
    RingMessage result{};
    const auto version = takeField(packet);
    if ((version != "r1" && version != "r2") || !readNumber(takeField(packet), result.user))
        return std::nullopt;
    result.origin = takeField(packet);
    if (!validOrigin(result.origin) || !readNumber(takeField(packet), result.sequence))
        return std::nullopt;
    result.channel = version == "r1" ? generalChannel : takeField(packet);
    if (!validChannelId(result.channel) || (version == "r2" && result.channel == generalChannel) ||
        packet.empty() || packet.size() > maxChatMessageBytes) {
        return std::nullopt;
    }
    result.text = packet;
    return result;
}

std::optional<RingProfile> parseRingProfile(std::string_view packet) {
    RingProfile profile{};
    if (takeField(packet) != "p1" || !readNumber(takeField(packet), profile.user))
        return std::nullopt;
    profile.origin = takeField(packet);
    if (!validOrigin(profile.origin) || !validUsername(packet))
        return std::nullopt;
    profile.name = packet;
    return profile;
}

std::optional<RingPresence> parseRingPresence(std::string_view packet) {
    RingPresence result{};
    const auto version = takeField(packet);
    if ((version != "p2" && version != "p3" && version != "p4" && version != "p6") ||
        !readNumber(takeField(packet), result.profile.user))
        return std::nullopt;
    result.profile.origin = takeField(packet);
    if (!validOrigin(result.profile.origin) || !readNumber(takeField(packet), result.sequence))
        return std::nullopt;
    if (version == "p3") {
        const auto muted = takeField(packet);
        if (muted != "0" && muted != "1")
            return std::nullopt;
        result.microphoneMuted = muted == "1";
    }
    if (version == "p6") {
        const auto held = takeField(packet);
        if (held != "0" && held != "1")
            return std::nullopt;
        result.pushToTalkHeld = held == "1";
    }
    if (version == "p4") {
        const auto idle = takeField(packet);
        const auto split = packet.find('\t');
        if ((idle != "0" && idle != "1") || split == std::string_view::npos)
            return std::nullopt;
        result.inactive = idle == "1";
        result.activity = packet.substr(0, split);
        if (!result.activity.empty() && !validUsername(result.activity))
            return std::nullopt;
        packet.remove_prefix(split + 1);
    }
    if (!validUsername(packet))
        return std::nullopt;
    result.profile.name = packet;
    return result;
}

std::optional<RingLiveness> parseRingLiveness(std::string_view packet) {
    RingLiveness result{};
    const auto kind = takeField(packet);
    if ((kind != "h1" && kind != "h2") || !readNumber(takeField(packet), result.profile.user))
        return std::nullopt;
    result.profile.origin = takeField(packet);
    result.leaving = kind == "h2";
    const auto sequence = result.leaving ? packet : takeField(packet);
    if (!validOrigin(result.profile.origin) || !readNumber(sequence, result.sequence) ||
        (!result.leaving && !validUsername(packet)))
        return std::nullopt;
    if (!result.leaving)
        result.profile.name = packet;
    return result;
}

std::optional<std::int64_t> parseRoomStart(std::string_view packet, std::int64_t nowMs) {
    constexpr std::int64_t earliestStartMs = 1'577'836'800'000; // 2020-01-01 UTC
    constexpr std::int64_t clockToleranceMs = 60'000;
    std::int64_t startMs = 0;
    if (takeField(packet) != "t1" || !readNumber(packet, startMs) || startMs < earliestStartMs ||
        startMs - nowMs > clockToleranceMs)
        return std::nullopt;
    return startMs;
}

bool RingHistory::accept(std::string_view origin, std::uint64_t sequence) {
    auto& ranges = origins[std::string(origin)];
    auto next = ranges.upper_bound(sequence);
    if (next != ranges.begin()) {
        auto prior = std::prev(next);
        if (sequence <= prior->second)
            return false;
        if (prior->second == sequence - 1) {
            if (next != ranges.end() && next->first - 1 == sequence) {
                prior->second = next->second;
                ranges.erase(next);
            } else {
                prior->second = sequence;
            }
            return true;
        }
    }
    auto end = sequence;
    if (next != ranges.end() && next->first - 1 == sequence) {
        end = next->second;
        next = ranges.erase(next);
    }
    ranges.emplace_hint(next, sequence, end);
    return true;
}

} // namespace pearsonal::quic
