#pragma once

#include "core/Model.h"

#include <span>
#include <string_view>

namespace sonora::model::production
{

enum class ModeId { Psytrance };
enum class Role { None, Bass, Lead, Arpeggio, Atmosphere };
enum class Family { FullOn, ProgressivePsy, ProgressiveTrance };
enum class SectionKind { Intro, Groove, Theme, Break, Build, Drop, Climax, Outro };

constexpr int ticksPerBeat = 48;
struct BassStep { int tick, length, velocity, octave; };
struct BassPattern
{
    std::string id, name;
    int cycleBeats = 1; // one, two or four beats
    std::vector<BassStep> steps;
};

struct Section
{
    std::string name;
    int bars, color;
    SectionKind kind;
};

struct Style
{
    ModeId mode = ModeId::Psytrance;
    Family family = Family::FullOn;
    std::string id, name;
    double tempo = 140;
    int root = 5, scale = 1;
    std::string groove, peakGroove;
    std::vector<Section> sections;
    std::array<int, 4> harmony{};
    int bars() const;
};

std::string_view familyName(Family family);
std::string_view roleName(Role role);
std::string keyName(int root, int scale);
int changeScaleDegree(int degree, int sourceScale, int scale);
std::array<int, 4> changeHarmonyScale(std::array<int, 4> harmony, int sourceScale, int scale);
int changeScalePitch(int pitch, int sourceRoot, int sourceScale, int root, int scale);
void appendBassBar(std::vector<MidiNote>& notes, const BassPattern&, double start, int pitch);
std::vector<MidiNote> bassNotes(const BassPattern&, int root, int bars, std::span<const int> barOffsets = {});

} // namespace sonora::model::production
