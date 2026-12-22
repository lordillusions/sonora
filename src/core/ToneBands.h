#pragma once
#include <array>

namespace sonora::model
{
// The original three links keep their parameter indices. The eight additional
// links use the exact centres of the assisted mastering EQ.
inline constexpr std::array<float, 8> masterCentres{55, 125, 250, 500, 1100, 2400, 5200, 11500};
inline constexpr std::array<const char*, 8> masterLabels{"55", "125", "250", "500", "1.1k", "2.4k", "5.2k", "11.5k"};
// Nearest centre on a logarithmic frequency scale. Use the same partition
// for the master, reference, per-track FFTs and the comparison strip.
inline constexpr int masterPointAt(double hz)
{
    if (hz < 20 || hz > 20000) return -1;
    for (std::size_t i = 1; i < masterCentres.size(); ++i)
        if (hz * hz <= masterCentres[i - 1] * masterCentres[i]) return (int) i - 1;
    return (int) masterCentres.size() - 1;
}

inline constexpr int broadBands = 3;
inline constexpr int toneBands = broadBands + (int) masterCentres.size();
using ToneGains = std::array<float, toneBands>;
} // namespace sonora::model
