#pragma once
// MAS-10d. Multiband stereo width. Per band the mid is untouched and side_out = (1 + amount * width) * side.
// One band is bit-transparent at width 0. Several bands use the zero-latency minimum-phase LR4 tree, so the
// band sum (mid and side alike) is an all-pass of the input; the reference default is a phase-equalised
// variant with 8 ms of latency whose band sum is a pure delay. Ours keeps latency 0.

#include "dsp/master/Common.h"

#include <cstdint>

namespace sonora::dsp::master
{
class Imager
{
public:
    struct Params
    {
        int bands = 4;                              // 1..4
        float crossover[3]{140.f, 2000.f, 10000.f}; // Hz, ascending; the first bands - 1 are used
        float width[4]{};                           // -100..+100 %: -100 mono, 0 unity, +100 side x2
        float amount = 100.f;                       // 0..100 %, scales every width
        bool stereoizer = false;                    // decorrelated mid added to the side where width > 0
        int stereoizerMode = 0;                     // 0 = I (one delayed tap), 1 = II (sparse velvet FIR)
        float delayMs = 6.f;                        // 1..20
        bool preventAntiphase = false;              // side never above the mid; side-dominant input -6 dB
        float recoverSides = 0.f;                   // dB. TODO(MAS-10d): needs a Hilbert FIR and latency; not processed
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return 0; }
    void process(float* l, float* r, int n);

private:
    static constexpr int maxTaps = 48;
    void update();
    void buildTaps();

    double rate_ = 48000;
    BandSplit splitMid_, splitSide_;
    int bands_ = 0;
    float crossover_[3]{};
    std::vector<float> line_;                       // stereoizer feed (mid of the widened bands)
    int mask_ = 0, pos_ = 0, tapCount_ = 0, tapDelay_[maxTaps]{}, mode_ = -1;
    float tapGain_[maxTaps]{}, delayMs_ = -1.f;
    bool stereoizer_ = false;
    float envK_ = 0.f, envMid_ = 0.f, envSide_ = 0.f, envWide_ = 0.f;
};
} // namespace sonora::dsp::master
