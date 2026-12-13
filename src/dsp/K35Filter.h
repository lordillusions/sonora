#pragma once

#include "dsp/LadderFilter.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace sonora::dsp
{
// Two TPT low-pass stages with a saturated summing stage and positive feedback through a high-pass pole.
// Var blends between the low-pass and a single-zero high-pass response, as heard in the reference.
class K35Filter
{
public:
    void setup(double sampleRate, float cutoff, float resonance)
    {
        const double frequency = std::clamp(static_cast<double>(cutoff * scaledCutoff(resonance)), 2.0, 0.45 * sampleRate);
        const double warped = std::tan(std::numbers::pi * frequency / sampleRate);
        pole_ = static_cast<float>(warped / (1 + warped));
        feedback_ = feedback(resonance);
        loopGain_ = feedback_ * (1 - pole_);
        solve_ = 1 / (1 - loopGain_ * pole_);
    }

    float process(float input, float shape)
    {
        const float first = lowPass(input, firstState_);
        const float feedbackOffset = (1 - pole_) * secondState_ - feedbackState_;
        const float drive = LadderFilter::inputClip((first + loopGain_ * feedbackOffset) * solve_, 1.5f);
        const float low = lowPass(drive, secondState_);
        lowPass(low, feedbackState_);
        const float high = input - low + (feedback_ - 1) * (drive - low);
        return 0.625f * (low + shape * (high - low));
    }

    static float magnitude(float hz, float cutoff, float resonance, float shape)
    {
        const std::complex<float> s(0, hz / std::max(1.0f, cutoff * scaledCutoff(resonance)));
        return 0.625f * std::abs(((1 - shape) + shape * s * (1.0f + s)) / (1.0f + (2 - feedback(resonance)) * s + s * s));
    }

private:
    static float feedback(float resonance) { return 1.995f * (1 - std::pow(1 - resonance, 2.3f)); }
    static float scaledCutoff(float resonance) { return 0.71f + 0.52f * resonance; }

    float lowPass(float input, float& state) const
    {
        const float delta = pole_ * (input - state);
        const float output = state + delta;
        state = output + delta;
        return output;
    }

    float firstState_ = 0, secondState_ = 0, feedbackState_ = 0;
    float pole_ = 0, feedback_ = 0, loopGain_ = 0, solve_ = 1;
};
} // namespace sonora::dsp
