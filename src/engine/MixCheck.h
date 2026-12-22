#pragma once

#include <array>
#include <atomic>
#include <string>
#include <vector>

namespace sonora::model { struct Device; struct Song; struct EditCommand; }

namespace sonora::engine
{
class AudioEngine;
struct MasterScanResult;

// MAS-13. The track array follows the control bank up to, but excluding, Main.
struct MixChannel
{
    int id = -1;
    float lufs = -200, peak = -200, rms = -200, correlation = 0, mono = 0, lowMono = 0;
    float subShare = 0, trim = 0;
    std::array<float, 5> bands{}; // power fractions, splits at 120 / 500 / 2k / 6k
    std::array<float, 8> eqPower{}; // same FFT, grouped by the eight EQ centres
    bool audible() const { return peak > -90; }
    bool cancellation() const { return mono < -4 || (bands[0] > .1f && lowMono < -4); }
};

struct SectionChannel
{
    int track = -1;
    float rms = -200, peak = -200, lift = 0, subShare = 0, cut = 0;
};

struct MixSection
{
    double beat = 0;
    float lufs = -200, subVsMid = -200;
    float peak = -200;
    double end = 0;
    std::vector<SectionChannel> channels;
};
struct MixOverlap
{
    int kick = -1, bass = -1, hits = 0;
    std::vector<std::array<double, 4>> dips; // onset-relative beats for optional Utility automation
    float gap = 0; // kick minus bass RMS, first 15 ms of repeated attacks
};

struct MixReport
{
    std::vector<MixChannel> tracks;
    MixChannel main;
    double endBeat = 0;
    std::vector<float> waveform; // stereo peaks, uniform in beats
    std::vector<MixSection> sections;
    std::vector<MixOverlap> pairs;
    int loud = -1, quiet = -1, heavy = -1;
    float contrast() const
    {
        return quiet < 0 || loud < 0 ? 0 : sections[(size_t) loud].lufs - sections[(size_t) quiet].lufs;
    }
};

struct MixAdjustment
{
    int track, id;
    float db;
    const MixOverlap* duck = nullptr;
    double start = 0, end = 0;
};
enum class MixCleanup { Utilities, ToneGroups };
bool mixUtility(const model::Device&);
model::EditCommand removeMixDevices(const model::Song&, MixCleanup);
model::EditCommand applyMixAdjustments(model::Song&, const std::vector<MixAdjustment>&);
void scanMix(AudioEngine&, const model::Song&, MasterScanResult&, std::atomic<float>&, const std::atomic<bool>&);
model::EditCommand mixSectionGain(model::Song&, int track, int id, float db, double start, double end);
model::EditCommand mixTrim(model::Song&, int track, int id, float db, const MixOverlap* overlap = nullptr);
} // namespace sonora::engine
