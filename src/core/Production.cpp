#include "core/Production.h"
#include "core/Harmony.h"
#include "core/Scales.h"

#include <algorithm>
#include <cmath>

namespace sonora::model::production
{

int Style::bars() const
{
    int total = 0;
    for (const auto& section : sections) total += section.bars;
    return total;
}

std::string_view familyName(Family family)
{
    switch (family)
    {
        case Family::FullOn: return "Full-On Psytrance";
        case Family::ProgressivePsy: return "Progressive Psytrance";
        case Family::ProgressiveTrance: return "Progressive Trance";
    }
    return {};
}

std::string_view roleName(Role role)
{
    switch (role)
    {
        case Role::None: return {};
        case Role::Bass: return "Bass";
        case Role::Lead: return "Lead";
        case Role::Arpeggio: return "Arpeggio";
        case Role::Atmosphere: return "Atmosphere";
    }
    return {};
}

std::string keyName(int root, int scale)
{
    constexpr const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return std::string(names[pitchClassOf(root)]) + " " + std::string(scaleAt(scale).name);
}

int changeScaleDegree(int degree, int sourceScale, int scale)
{
    const int before = scaleAt(sourceScale).size, after = scaleAt(scale).size;
    const int within = (degree % before + before) % before;
    const int octave = (degree - within) / before;
    return octave * after + static_cast<int>(std::lround(within * static_cast<double>(after - 1) / (before - 1)));
}

std::array<int, 4> changeHarmonyScale(std::array<int, 4> harmony, int sourceScale, int scale)
{
    for (int& degree : harmony) degree = changeScaleDegree(degree, sourceScale, scale);
    return harmony;
}

int changeScalePitch(int pitch, int sourceRoot, int sourceScale, int root, int scale)
{
    sourceRoot = pitchClassOf(sourceRoot);
    root = pitchClassOf(root);
    const auto& before = scaleAt(sourceScale);
    const auto& after = scaleAt(scale);
    const int tonicShift = (root - sourceRoot + 18) % 12 - 6; // nearest tonic, so a low bass stays in its register
    const int within = pitchClassOf(pitch - sourceRoot);
    int tonic = pitch - within + tonicShift;
    int nearest = 0, distance = within;
    for (int i = 1; i <= before.size; ++i)
    {
        const int interval = i == before.size ? 12 : before.intervals[static_cast<size_t>(i)];
        const int error = std::abs(interval - within);
        if (error < distance) { nearest = i; distance = error; }
    }
    if (nearest == before.size) { tonic += 12; nearest = 0; }

    const int index = changeScaleDegree(nearest, sourceScale, scale);
    int result = tonic + after.intervals[static_cast<size_t>(index)];
    if (result < 0) result += 12;
    if (result > 127) result -= 12;
    return result;
}

void appendBassBar(std::vector<MidiNote>& notes, const BassPattern& pattern, double start, int pitch)
{
    for (int beat = 0; beat < 4; beat += pattern.cycleBeats)
        for (const auto& hit : pattern.steps)
        {
            MidiNote note;
            note.start = start + beat + static_cast<double>(hit.tick) / ticksPerBeat;
            note.duration = static_cast<double>(hit.length) / ticksPerBeat;
            note.pitch = std::clamp(pitch + 12 * hit.octave, 0, 127);
            note.velocity = static_cast<float>(hit.velocity);
            notes.push_back(note);
        }
}

std::vector<MidiNote> bassNotes(const BassPattern& pattern, int root, int bars, std::span<const int> barOffsets)
{
    std::vector<MidiNote> notes;
    root = std::clamp(root, 0, 11);
    for (int bar = 0; bar < bars; ++bar)
    {
        int pitch = 24 + root + (barOffsets.empty() ? 0 : barOffsets[static_cast<size_t>(bar) % barOffsets.size()]);
        if (pitch > 36) pitch -= 12;
        appendBassBar(notes, pattern, bar * 4.0, pitch);
    }
    assignNoteKeys(notes);
    return notes;
}

} // namespace sonora::model::production
