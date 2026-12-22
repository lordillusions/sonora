#pragma once
#include "engine/MixCheck.h"
#include "engine/MasteringAssistant.h"
#include "engine/MasterMonitor.h"

namespace sonora::model { struct Song; }

namespace sonora::engine
{
class AudioEngine;

struct MasterScanRequest
{
    bool match = false;
    bool assisted = false, freeMode = false;
    int style = 0;
    MasterProfile reference;
    MasterFocus referenceFocus;
    float targetLufs = -200, ceiling = 0;
    bool mixCheck = false;
};

struct ProjectBalance
{
    // Index matches the control bank, including groups and returns. Energy
    // fractions are local to the track, never summed across a routing tree.
    std::vector<std::array<float, 8>> bands;
    std::vector<float> activity;
    int tracks = 0, groups = 0, returns = 0, bassSource = -1;
    int dense = 0, breaks = 0;
    float beforeContrast = 0, afterContrast = 0, lowChange = 0, lowShare = 0;
    bool protectedDynamics = false, sectionMatch = false;
};

struct MasterScanResult
{
    MonitorSnapshot output;
    MasterPlan plan;
    ProjectBalance project;
    MixReport mix;
    std::vector<int> suggestions;
    std::string error;
    float targetLufs = -200;
    std::array<float, 3> peakReduction{}; // Clipper, limiter, bus (dB)
    float requestedCeiling = 0;
    bool usedReference = false;
};

// The caller owns the offline guard. A cancelled or failed pass never edits the set.
MasterScanResult scanArrangement(AudioEngine&, const model::Song&, const MasterScanRequest&,
                                 std::atomic<float>& progress, const std::atomic<bool>& cancel);
std::array<float, 8> matchSpectrum(const MasterProfile& input, const MasterProfile& reference, double rate);
} // namespace sonora::engine
