#pragma once
// MAS-12. The one-click assistant of Sonora Master: listens to a few seconds of the mix and sets the whole chain
// towards a genre target, the way the reference suite's assistant does. What it decides and the laws it follows
// were read from the reference's own decisions, as a black box (docs/SONORA_MASTER.md):
//   chain            Equalizer > Impact > Imager > Clarity > Stabilizer > Maximizer
//   fixed settings   Stabilizer 25 % Shape, Clarity 25 %, Impact and Imager on 120 / 2k / 10k Hz at half amount,
//                    Maximizer IRC IV Modern, ceiling -0.1 dB
//   equalizer        a low shelf, up to two bells and a high shelf towards the target's tone, each within 1.8 dB
//   impact           per band, from the ratio between the target's punch and the mix's
//   width            per band, from the ratio between the mix's mid/side balance and the target's
//   maximizer gain   searched on the processed audio until the loudness reaches the target; never below zero
// The targets are Sonora's own table (tone as a few numbers, not curves of the reference).

#include "devices/native/SonoraMaster.h"

#include <span>

namespace sonora::devices
{
struct MasterAssistTarget
{
    const char* name;
    float lufs;          // loudness of the finished master
    float punch[4];      // transient strength per band (below 120 Hz, to 2 kHz, to 10 kHz, above)
    float image[3];      // mid / side amplitude ratio of the three bands above 120 Hz
    float bass, air;     // dB over the neutral tone below 120 Hz and above 8 kHz
    int stabilizer;      // Sonora's stabilizer target
};
std::span<const MasterAssistTarget> masterAssistTargets();

struct MasterAssistResult
{
    bool ok = false;
    std::string error, target;
    float inputLufs = -200, outputLufs = -200, targetLufs = 0, gain = 0;
    float impact[4]{}, width[4]{};                   // percent
    struct Band { float hz = 0, gain = 0, q = 0; int shape = 0; };
    std::vector<Band> eq;
    std::vector<float> values;                       // every parameter of the device, by index
    std::string summary() const;
};

// Analyses stereo audio (any thread; allocates) and returns the settings. loudness: the wanted LUFS, or above 0 for
// the target's own.
MasterAssistResult masterAssist(const float* left, const float* right, int frames, double rate, int target, float loudness = 1.f);
// Message thread.
void applyMasterAssist(SonoraMaster&, const MasterAssistResult&);
} // namespace sonora::devices
