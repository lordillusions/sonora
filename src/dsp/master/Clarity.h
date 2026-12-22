#pragma once
// MAS-10c. Clarity of Sonora Master: adaptive spectral whitening inside an action region. The spectrum is
// pulled towards a pink-like slope (boost and cut, at most 6 dB each way), the region's power is kept, and
// only the spectrum's shape is read (level independent). One gain curve for both channels.

#include "dsp/master/Common.h"

#include <atomic>

namespace sonora::dsp::master
{
class Clarity
{
public:
    struct Params
    {
        float amount = 50;      // 0..100
        float tilt = 0;         // -6..+6 dB per octave added to the pink target slope
        float attack = 100;     // 0..1000 ms, answer to a level rise in a band
        float release = 100;    // 0..1000 ms, answer to a level fall
        float lowHz = 300;      // action region
        float highHz = 20000;
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return stft_.size(); }
    void process(float* l, float* r, int n);

    // Last applied gain curve in dB at the given frequencies. Safe to call from another thread.
    void gains(float* dB, const float* hz, int n) const;

private:
    void frame(Stft::Bins& l, Stft::Bins& r);

    Stft stft_;
    double rate_ = 48000;
    int bins_ = 0;
    bool primed_ = false;
    std::vector<float> octaves_, edgeLow_, edgeHigh_, envelope_, region_, deviation_, power_;
    std::vector<double> prefix_;
    std::unique_ptr<std::atomic<float>[]> shown_;
};
} // namespace sonora::dsp::master
