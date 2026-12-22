#pragma once
// MAS-10h. Low-end contrast of Sonora Master. Law measured on the reference (docs/SONORA_MASTER.md
// "Low End Focus"): inside the action region every component gets a gain from a sigmoid of how far it lies
// below the strongest one, independent of the input level. Positive contrast pushes weak components down
// (about -20 dB at +100), negative contrast lifts them (about +11 dB at -100).
// A long STFT (8192 at 44.1/48 kHz, 75 % overlap) resolves the bass. It carries only the *change*: the
// output is the input delayed by latency() plus the resynthesised difference, so everything outside the
// region, and the whole signal at contrast 0 / gain 0, is an exact delay.

#include "dsp/master/Common.h"

namespace sonora::dsp::master
{
class LowEndFocus
{
public:
    enum class Mode { Punchy, Smooth };
    struct Params
    {
        float contrast = 0;                 // -100..+100
        float gain = 0;                     // dB, added inside the region
        float lowHz = 20, highHz = 250;     // action region
        float mix = 100;                    // percent
        Mode mode = Mode::Punchy;
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return size_; }
    void process(float* l, float* r, int n);

    // Gain in dB of a component `below` dB under the strongest one (0 = the strongest itself).
    static float contrastDb(float contrast, float below);

private:
    void frame();

    double rate_ = 48000;
    int order_ = 13, size_ = 8192, hop_ = 2048, pos_ = 0, count_ = 0;
    bool active_ = false;
    std::unique_ptr<Fft> fft_;
    std::vector<float> window_, in_[2], out_[2], power_, level_, weight_, gainDb_;
    Stft::Bins work_[2];
};
} // namespace sonora::dsp::master
