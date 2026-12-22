#pragma once
// MAS-10. The assistant's plan written onto Sonora Master. The plan keeps its historical shape (bus compressor,
// clipper, limiter and four tone values); here each value lands on the module that does that job:
//   bus threshold / ratio / attack / release -> Dynamics, one band
//   bus width and mono frequency             -> Imager (two bands: mono below the frequency, width above)
//   presence, air and detail                 -> Equalizer bells and shelf
//   bass punch                               -> Impact, low band
//   clipper drive + limiter drive, ceiling   -> Maximizer gain and ceiling
// Module switches are the same for every full plan, so the device's latency does not move between passes of a scan.
#include "engine/MasteringAssistant.h"

#include <algorithm>
#include <string>

namespace sonora::engine
{
// set(id, value) receives Sonora Master parameter ids.
template <typename Set>
void writeSonoraMaster(const MasterPlan& plan, Set&& set)
{
    const float drive = (plan.fullChain ? plan.clip[0] : 0.f) + plan.limiter[0];
    set("MaxOn", 1.f);
    set("MaxMode", 3.f);                                    // spectral + wide-band limiter
    set("MaxStyle", 1.f);
    set("MaxGain", std::clamp(drive, -12.f, 48.f));
    set("MaxCeiling", std::clamp(plan.limiter[1], -20.f, 0.f));
    set("MaxCharacter", std::clamp(2.f + (plan.limiter[2] - 60.f) / 45.f, 1.5f, 6.f));     // slower release, smoother limiter
    set("MaxTruePeak", plan.limiter[5] >= .5f ? 1.f : 0.f);
    if (! plan.fullChain) return;

    set("DynOn", 1.f);
    set("DynBands", 1.f);
    set("Dyn1Thresh", std::clamp(plan.bus[0], -60.f, 0.f));
    set("Dyn1Ratio", std::clamp(plan.bus[1], 1.f, 30.f));
    set("Dyn1Attack", std::clamp(plan.bus[2], .1f, 500.f));
    set("Dyn1Release", std::clamp(plan.bus[3], 1.f, 5000.f));
    set("Dyn1LimThresh", 0.f);
    set("Dyn1Gain", 0.f);
    set("Dyn1Mix", 1.f);
    set("Dyn1Bypass", 0.f);

    const float width = std::clamp(plan.bus[4] - 100.f, -100.f, 100.f), monoHz = plan.bus[5];
    set("ImgOn", 1.f);
    set("ImgAmount", 1.f);
    set("ImgStereoizer", 0.f);
    if (monoHz >= 20)
    {
        set("ImgBands", 2.f);
        set("ImgX1", std::clamp(monoHz, 20.f, 400.f));
        set("ImgWidth1", -1.f);
        set("ImgWidth2", width * .01f);
    }
    else
    {
        set("ImgBands", 1.f);
        set("ImgWidth1", width * .01f);
    }

    set("EqOn", 1.f);
    set("EqMode", 0.f);
    set("EqScale", 1.f);
    const auto band = [&](int number, float shape, float hz, float q, float gain) {
        const auto k = "Eq" + std::to_string(number);
        set(k + "On", std::abs(gain) > .01f ? 1.f : 0.f);
        set(k + "Shape", shape);
        set(k + "Hz", hz);
        set(k + "Q", q);
        set(k + "Gain", std::clamp(gain, -12.f, 12.f));
        set(k + "Ch", 0.f);
    };
    band(5, 0, 1700, .6f, plan.tone[0]);                    // presence
    band(8, 2, 5000, .707f, plan.tone[1]);                  // air
    band(7, 2, 9000, .707f, .5f * plan.tone[2]);            // detail: half of its ceiling as a static lift

    const float punch = std::clamp(plan.tone[3], 0.f, 6.f);
    set("ImpOn", 1.f);
    set("ImpAmount1", std::min(1.f, punch * .15f));
    set("ImpAmount2", 0.f);
    set("ImpAmount3", 0.f);
    set("ImpAmount4", 0.f);
    set("ImpGlobal", 100.f);
}
} // namespace sonora::engine
