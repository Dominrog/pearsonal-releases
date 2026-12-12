#include "voice/voice_ring.hpp"

#include <opus.h>

namespace pearsonal::quic {

std::string makeVoicePacket(std::string_view origin, std::uint64_t sequence, std::string_view opus,
                            bool soundboard) {
    std::string packet = soundboard ? "v2" : "v1";
    packet.reserve(voiceHeaderBytes + opus.size());
    packet.append(origin);
    for (int shift = 56; shift >= 0; shift -= 8) {
        packet += static_cast<char>((sequence >> shift) & 0xff);
    }
    packet.append(opus);
    return packet;
}

std::optional<VoiceFrame> parseVoicePacket(std::string_view packet) {
    const auto kind = packet.substr(0, 2);
    if (packet.size() <= voiceHeaderBytes || packet.size() > maxVoicePacketBytes ||
        (kind != "v1" && kind != "v2")) {
        return std::nullopt;
    }
    const auto origin = packet.substr(2, 32);
    if (origin.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        return std::nullopt;
    std::uint64_t sequence = 0;
    for (const unsigned char byte : packet.substr(34, 8))
        sequence = (sequence << 8) | byte;
    const auto payload = packet.substr(voiceHeaderBytes);
    if (!sequence ||
        opus_packet_get_nb_samples(reinterpret_cast<const unsigned char*>(payload.data()),
                                   static_cast<int>(payload.size()), voiceSampleRate) != voiceFrameSamples) {
        return std::nullopt;
    }
    return VoiceFrame{origin, sequence, payload, kind == "v2"};
}

bool VoiceHistory::accept(std::string_view origin, std::uint64_t sequence) {
    using namespace std::chrono_literals;
    const auto now = Clock::now();
    if (now >= nextCleanup) {
        for (auto it = origins.begin(); it != origins.end();) {
            if (now - it->second.lastAccepted >= 60s)
                it = origins.erase(it);
            else
                ++it;
        }
        nextCleanup = now + 5s;
    }
    auto& state = origins[std::string(origin)];
    if (sequence > state.newest) {
        const auto advance = sequence - state.newest;
        if (advance >= state.seen.size())
            state.seen.reset();
        else
            state.seen <<= static_cast<size_t>(advance);
        state.newest = sequence;
    }
    const auto offset = state.newest - sequence;
    if (offset >= state.seen.size() || state.seen.test(static_cast<size_t>(offset)))
        return false;
    state.seen.set(static_cast<size_t>(offset));
    state.lastAccepted = now;
    return true;
}

} // namespace pearsonal::quic
