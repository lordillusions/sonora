#pragma once
// MAS-10e. Multiband harmonic exciter: per band a static (or slowly biased) waveshaper, a 15.7 Hz DC blocker
// and an exact linear dry/wet mix, then one post filter for the whole module. A band at amount 0 passes its
// dry signal untouched; with every amount at 0 the band split is bypassed and the module is bit-transparent
// (a pure delay of latency() samples when oversampling). Bands use the zero-latency minimum-phase LR4 tree
// (the reference default is a phase-equalised 8 ms variant). Curves are our fits to measured harmonics.

#include "dsp/master/Common.h"

namespace sonora::dsp::master
{
class Exciter
{
public:
    enum class Mode { Analog, Retro, Tape, Tube, Warm, Triode, DualTriode };

    struct Params
    {
        int bands = 1;                              // 1..4
        float crossover[3]{140.f, 2000.f, 10000.f}; // Hz, ascending; the first bands - 1 are used
        float amount[4]{};                          // 0..15; 0 = that band is dry
        float mix[4]{100.f, 100.f, 100.f, 100.f};   // 0..100 %
        Mode mode[4]{Mode::Triode, Mode::Triode, Mode::Triode, Mode::Triode};
        bool oversample = false;                    // 4x, structural: changes latency()
        float postFreq = 5000.f;                    // 1000..20000 Hz
        float postGain = 0.f;                       // -12..0 dB reached at postFreq (twice that far above)
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return p.oversample ? oversampleLatency : 0; }
    void process(float* l, float* r, int n);

private:
    static constexpr int maxBands = BandSplit::maxBands, taps1 = 55, taps2 = 23;
    static constexpr int oversampleLatency = (taps1 - 1) / 2 + ((taps2 - 1) / 2 - 1) / 2;   // 32

    struct Curve
    {
        Mode mode = Mode::Triode;
        bool active = false;
        float mix = 1.f, gi = 1.f, go = 1.f, a = 0.f, b = 0.f, c = 0.f, u0 = 0.f, slide = 0.f, knee = 0.f, offset = 0.f;
    };
    struct Ring
    {
        float data[64]{};
        int pos = 0;
        void push(float x) { pos = (pos + 1) & 63; data[pos] = x; }
        float fir(const float* h, int taps) const
        {
            float y = 0.f;
            for (int i = 0; i < taps; ++i) y += h[i] * data[(pos - i) & 63];
            return y;
        }
    };
    struct Chain
    {
        Ring up1, up2, down2, down1;
        Delay dry;
        float env = 0.f, preY = 0.f;      // level follower, tape low-pass
        double dcX = 0, dcY = 0;
        void clear();
    };
    struct Shelf
    {
        float b0 = 1.f, b1 = 0.f, a1 = 0.f, z = 0.f;
        void set(double hz, double rate, double gain);
        float tick(float x)
        {
            const float y = b0 * x + z;
            z = b1 * x - a1 * y;
            return y;
        }
    };

    void update();
    void setCurve(Curve& c, Mode mode, float amount, float mix) const;
    float follow(Chain& s, float x) const;
    float shape(const Curve& c, Chain& s, float x) const;
    float oversampled(const Curve& c, Chain& s, float x) const;

    double rate_ = 48000;
    BandSplit split_[2];
    Chain chain_[2][maxBands];
    Curve curve_[maxBands];
    Shelf post_[2][2];
    float h1_[taps1]{}, h2_[taps2]{};               // half-band low-passes of the 2x and 4x stages
    float crossover_[3]{}, postFreq_ = -1.f, postGain_ = 1.f;
    float envAttack_ = 0.f, envRelease_ = 0.f, tapeA_ = 0.f;
    double dcB_ = 1, dcA_ = 0;
    int bands_ = 0, oversample_ = -1;
    bool anyActive_ = false;
};
} // namespace sonora::dsp::master
