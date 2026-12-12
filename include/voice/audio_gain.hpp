#pragma once

#include <cmath>

namespace pearsonal {

inline constexpr int mutedGainDb = -60;
inline constexpr int maxGainDb = 6;

/// @brief Converts a decibel gain to a linear amplitude multiplier.
inline float amplitudeFromDb(int decibels) {
    return decibels <= mutedGainDb ? 0.0f : std::pow(10.0f, decibels / 20.0f);
}

} // namespace pearsonal
