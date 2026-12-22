#pragma once
// MAS-10. Look-ahead maximizer. The gain computer works in dB: a peak hold and a Hann smoother whose length
// grows with Character, over a release floor that depends on how dense the peaks are (docs/SONORA_MASTER.md).
#include "dsp/master/Common.h"

#include <atomic>

namespace sonora::dsp::master
{
class Maximizer
{
public:
    enum Mode { Irc1, Irc2, Irc3, Irc4, Irc5, LowLatency, modeCount };
    struct Params
    {
        int mode = Irc1;
        float gain = 0;             // dB into the limiter, 0..20
        float ceiling = -0.3f;      // dB, -20..0
        float character = 2;        // 0..10: 0 clips, higher is smoother and slower
        int style = 1;              // Irc3/Irc5: 0 pumping, 1 balanced, 2 crisp, 3 clipping. Irc4: 0 classic, 1 modern, 2 transient
        bool truePeak = true;       // the detector also reads the half-sample points
        bool softClip = false;
        float softClipMix = 0;      // percent
        int softClipMode = 1;       // 0 light, 1 moderate, 2 heavy
        float stereoLink = 100;     // percent: 100 = one gain for both channels
        float upward = 0;           // dB of low-level lift, 0..10
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return look_; }
    void process(float* l, float* r, int n);
    float reduction() const { return meter_.load(std::memory_order_relaxed); }  // dB, positive, last block's largest

private:
    void configure();
    double rate_ = 48000;
    int look_ = 0;
    std::atomic<float> meter_{0};
    struct State;
    std::shared_ptr<State> s_;
    Params applied_;
    bool configured_ = false;
};
} // namespace sonora::dsp::master
