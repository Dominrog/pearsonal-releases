#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace pearsonal {

struct LinkQuality {
    std::chrono::steady_clock::time_point sampledAt;
    unsigned int rttMs = 0;
    unsigned int minRttMs = 0;
    std::optional<unsigned int> lossPercent;
    std::uint64_t droppedVoice = 0;
    bool voiceStalled = false;

    bool operator==(const LinkQuality& other) const {
        return sampledAt == other.sampledAt && rttMs == other.rttMs && minRttMs == other.minRttMs &&
               lossPercent == other.lossPercent && droppedVoice == other.droppedVoice &&
               voiceStalled == other.voiceStalled;
    }

    /// @brief Flags significant recent loss or a rise above the path's baseline RTT.
    bool congested() const {
        return lossPercent.value_or(0) >= 5 || (rttMs >= minRttMs + 45 && rttMs >= minRttMs + minRttMs / 2);
    }
};

/// @brief Adjusts screen-sharing quality from recent samples on one link.
class AdaptiveStreamRate {
public:
    /// @brief Uses fresh link samples to adjust quality with slower recovery than reduction.
    void update(const LinkQuality& quality) {
        if (sampledAt >= quality.sampledAt)
            return;
        const bool voiceStalled =
            quality.voiceStalled ||
            (sampledAt != std::chrono::steady_clock::time_point{} && quality.droppedVoice > droppedVoice);
        sampledAt = quality.sampledAt;
        droppedVoice = quality.droppedVoice;
        if (voiceStalled || quality.congested()) {
            healthySamples = 0;
            if (voiceStalled || ++congestedSamples >= 2) {
                level = (std::min)(level + 1, bitrates.size() - 1);
                congestedSamples = 0;
            }
        } else {
            congestedSamples = 0;
            if (quality.lossPercent.value_or(0) > 2 || quality.rttMs > quality.minRttMs + 25)
                healthySamples = 0;
            else if (++healthySamples >= 4) {
                if (level)
                    --level;
                healthySamples = 0;
            }
        }
    }

    /// @brief Returns the per-viewer video budget for the current adaptation level.
    int bitrateKbps(int limitKbps, int viewers) const {
        if (!level)
            return limitKbps;
        return (std::max)(64, limitKbps * bitrates[level] / 100 / (std::max)(1, viewers));
    }

    /// @brief Caps the requested frame rate at the current adaptation level.
    int frameRate(int requested) const {
        return (std::min)(requested, (std::max)(5, requested * frameRates[level] / 100));
    }

private:
    static constexpr std::array bitrates{100, 75, 50, 33, 20, 12};
    static constexpr std::array frameRates{100, 100, 80, 65, 50, 35};
    std::chrono::steady_clock::time_point sampledAt{};
    std::uint64_t droppedVoice = 0;
    std::size_t level = 0;
    unsigned int healthySamples = 0;
    unsigned int congestedSamples = 0;
};

} // namespace pearsonal
