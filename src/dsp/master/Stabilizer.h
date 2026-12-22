#pragma once
// MAS-10c. Adaptive spectral balance of Sonora Master. Shape pulls the long-term spectrum towards a target
// curve (boost and cut, loudness kept); Cut only removes what sticks out above the target (resonances).
// Both read the spectrum's shape only (level independent) and apply one gain curve to both channels.

#include "dsp/master/Common.h"

#include <atomic>

namespace sonora::dsp::master
{
class Stabilizer
{
public:
    // Target curves are Sonora's own. Default follows the residual measured on the reference's default;
    // the others are variations of it: Brighter / Warmer tilt it by +1.5 / -1.5 dB per octave around 1 kHz,
    // FlatMids is a straight -4.5 dB/oct line between 125 Hz and 5 kHz (only the sub and air roll-offs
    // remain), Modern adds a slight smile (up to +2.25 dB three octaves either side of 800 Hz).
    enum Target { Default, Brighter, Warmer, FlatMids, Modern, targetCount };

    struct Params
    {
        int mode = 0;               // 0 Shape, 1 Cut
        float amount = 50;          // 0..100
        float speed = 50;           // 0..100, Shape
        float smoothing = 50;       // 0..100, Shape
        float sensitivity = 30;     // 0..100, Cut
        float cutSpeed = 100;       // 0..100, Cut
        float lowAmount = 100, midAmount = 100, highAmount = 100;   // 0..100
        float flattening = 70;      // 0..100, Shape
        int target = Default;
        bool tameTransients = false;   // TODO(MAS-10c): no effect yet (transients are not routed around the gain)
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return stft_.size(); }
    void process(float* l, float* r, int n);

    // Last applied gain curve in dB at the given frequencies. Safe to call from another thread.
    void gains(float* dB, const float* hz, int n) const;

private:
    void frame(Stft::Bins& l, Stft::Bins& r);
    float bandPower(int band) const;

    Stft stft_;
    double rate_ = 48000;
    int bins_ = 0, bands_ = 0, fitFirst_ = 0, fitLast_ = 0, loudFirst_ = 1, loudLast_ = 1;
    std::vector<float> power_, bandLow_, bandHigh_, target_[targetCount], deviation_, curve_, cut_, kernel_;
    std::vector<float> position_, low_, high_, work_;
    std::vector<double> prefix_;
    std::unique_ptr<std::atomic<float>[]> shown_;
};
} // namespace sonora::dsp::master
