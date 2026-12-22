#pragma once
// MAS-10. Four-band microdynamics: each band's gain follows (fast envelope - slow envelope) of its power, so a
// positive amount lifts what is louder than the recent average and dips what follows; a negative amount does
// the opposite at half the depth. Bands use the zero-latency minimum-phase LR4 tree (the reference is linear
// phase with 8 ms of latency). With every amount at 0 the band split is bypassed and the output is the input
// bit for bit; the detectors keep running so that a later amount starts from settled envelopes.

#include "dsp/master/Common.h"

namespace sonora::dsp::master
{
class Impact
{
public:
    static constexpr int bands = BandSplit::maxBands;

    struct Params
    {
        float crossover[3]{160.f, 1000.f, 6000.f};  // Hz
        float amount[bands]{};                      // -100..+100
        float envelopeMs = 80.f;                    // 10..500: slow envelope tau is 11x this
        float attackMs = 1.f;                       // fast envelope rise; below 1 behaves as 1
        float sensitivity = -30.f;                  // dB
        float globalAmount = 100.f;                 // 0..100 %
        bool link = false;                          // one detector for both channels
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return 0; }
    void process(float* l, float* r, int n);
    float gainDb(int band, int channel) const { return gainDb_[channel][band]; }   // last sample, for meters

private:
    double rate_ = 48000;
    BandSplit split_[2];
    float crossover_[3]{};
    bool set_ = false;
    float fast_[2][bands]{}, slow_[2][bands]{}, gainDb_[2][bands]{};
};
} // namespace sonora::dsp::master
