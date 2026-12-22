#pragma once
// MAS-10f. Eight-band equaliser of Sonora Master: analog (minimum-phase, zero latency) mode.
// Every shape follows a law measured on the reference (docs/SONORA_MASTER.md "Equalizer"). Sections are
// designed as analog prototypes and mapped to matched biquads: each digital section is fitted so that its
// magnitude follows the prototype up to Nyquist (no oversampling, no cramping). The brickwall shapes are a
// 12th-order elliptic through a prewarped bilinear transform (their transition is far steeper than the warp).
// TODO(MAS-10f): linear-phase Digital mode (and the Surgical shapes, which differ from Bell / shelves /
// flat filters only there: map them to those shapes in this mode).

#include "dsp/master/Common.h"

namespace sonora::dsp::master
{
class Equalizer
{
public:
    static constexpr int numBands = 8, maxSections = 6;

    // Order of the reference's shape list.
    enum class Shape
    {
        Bell, LowShelf, HighShelf, ResonantLowPass, ResonantHighPass, FlatLowPass, FlatHighPass,
        BrickwallLowPass, BrickwallHighPass, VintageLowShelf, VintageHighShelf, BaxandallBass,
        BaxandallTreble, ResonantLowShelf, ResonantHighShelf, ProportionalQBell, BandShelf
    };
    enum class Mode { Stereo, MidSide, LeftRight };

    struct Band
    {
        bool enabled = false;
        Shape shape = Shape::Bell;
        float freq = 1000, gain = 0, q = .707f;     // Hz, dB (-30..+15), 0.2..12
        int channel = 0;                            // MidSide / LeftRight: 0 both, 1 first (mid, left), 2 second
        bool operator== (const Band& o) const
        {
            return enabled == o.enabled && shape == o.shape && same(freq, o.freq) && same(gain, o.gain) && same(q, o.q) && channel == o.channel;
        }
    };
    struct Params
    {
        Band bands[numBands];
        Mode mode = Mode::Stereo;
        float gainScale = 100;                      // percent of every band gain, 0..200
    } p;

    void prepare(double rate);
    void reset();
    int latency() const { return 0; }
    void process(float* l, float* r, int n);

    // Response of the enabled bands on the first channel (stereo, mid or left), from the same digital
    // design process() runs. It reads `p` and keeps its own design cache: call it from one thread, the one
    // that owns `p`, or on a UI-side copy of the equaliser.
    double magnitudeDb(double hz) const;

    struct Coefs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    // Sections of one band (0 = the band is an identity). `out` holds maxSections.
    static int design(const Band& band, float gainScale, double rate, Coefs* out);

private:
    void update();
    bool applies(int band, int channel) const
    {
        return p.mode == Mode::Stereo || p.bands[band].channel == 0 || p.bands[band].channel == channel + 1;
    }

    double rate_ = 48000;
    bool dirty_ = true;
    Band designed_[numBands];
    Mode mode_ = Mode::Stereo;
    float scale_ = 100;
    int count_[numBands]{};
    Coefs coefs_[numBands][maxSections];
    double state_[2][numBands][maxSections][2]{};

    struct Curve { Band band; float scale = -1; double rate = 0; int count = 0; Coefs coefs[maxSections]; };
    mutable Curve curve_[numBands];
};
} // namespace sonora::dsp::master
