#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace sonora::engine
{

// The order is persisted in exportFormat.
enum class ExportFormat { Wav, Aiff, Flac, Mp3, Ogg };

struct ExportFormatInfo
{
    const char* id;
    const char* label;
    const char* extension;
};

inline constexpr ExportFormatInfo exportFormats[] = {
    {"wav", "WAV", ".wav"}, {"aiff", "AIFF", ".aif"}, {"flac", "FLAC", ".flac"},
    {"mp3", "MP3", ".mp3"}, {"ogg", "Ogg Vorbis", ".ogg"}
};

inline std::optional<ExportFormat> exportFormatFor(std::string_view id)
{
    for (size_t i = 0; i < std::size(exportFormats); ++i)
        if (exportFormats[i].id == id)
            return static_cast<ExportFormat>(i);
    return std::nullopt;
}

inline bool usesBitrate(ExportFormat format)
{
    return format == ExportFormat::Mp3 || format == ExportFormat::Ogg;
}

// MPEG-1 Layer III CBR rates, also the nominal stereo rates of JUCE Vorbis quality levels 0..9.
inline constexpr std::array exportBitrates{64, 80, 96, 112, 128, 160, 192, 224, 256, 320};

inline int bitrateIndex(int kbps)
{
    const auto it = std::find(exportBitrates.begin(), exportBitrates.end(), kbps);
    return it == exportBitrates.end() ? -1 : static_cast<int>(it - exportBitrates.begin());
}

} // namespace sonora::engine
