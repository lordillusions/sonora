#pragma once
// MAS-10g. Multiband compressor / limiter of Sonora Master. Laws measured on the reference
// (docs/SONORA_MASTER.md "Dynamics"): per band one static level curve joining a compressor and a limiter
// segment, quadratic knees 1.4 x Knee dB wide, gain smoothed in dB.
// The crossover is the zero-latency minimum-phase LR4 tree, so latency() is the look-ahead alone.
// TODO(MAS-10g): the reference's default "hybrid" crossover (same band shapes, flat zero-phase sum,
// 384 samples) and its linear-phase one; the program-adaptive mode 0.

#include "dsp/master/Common.h"

#include <atomic>

namespace sonora::dsp::master
{
class Dynamics
{
public:
    static constexpr int maxBands = BandSplit::maxBands;
    static constexpr float maxLookaheadMs = 20, maxUpwardDb = 30;

    enum class Detector { Peak, Rms, Envelope };        // the reference's order
    enum class DetectionFilter { Off, HighPass, Tilt };

    struct Band
    {
        float threshold = -12, ratio = 2;               // dB; ratio 0.1..30, below 1 lifts what is under the threshold
        float limThreshold = 0, limRatio = 10;          // second segment of the same curve
        float knee = 10;                                // 0..10
        float attack = 20, release = 60;                // ms
        float gain = 0, mix = 100;                      // dB after the curve; percent wet
        bool bypass = false;
    };
    struct Params
    {
        int bands = 1;                                  // 1..4
        float crossover[maxBands - 1]{140, 2000, 10000};
        Band band[maxBands];
        Detector detector = Detector::Peak;
        float lookahead = 1;                            // ms, delays the audio by exactly this much
        DetectionFilter filter = DetectionFilter::Off;
        float filterHz = 200;                           // HighPass corner
        int filterSlope = 1;                            // HighPass: 0..3 = 6 / 12 / 24 / 48 dB per octave
        float thrust = 0;                               // Tilt: 0..100
        float gain = 0, mix = 100;                      // global, dB and percent
        bool autoGain = false, stereoLink = true;
    } p;

    void prepare(double rate);
    void reset();
    int latency() const;
    void process(float* l, float* r, int n);

    // Largest gain change of a band in the last block, dB (negative = reduction). Any thread.
    float gainReduction(int band) const { return meter_[(size_t) std::clamp(band, 0, maxBands - 1)].load(std::memory_order_relaxed); }
    // Static gain in dB of a band at a detector level in dB: the curve the UI draws.
    static float curveDb(const Band& band, float levelDb);

private:
    struct Segment { float held = 0, out = 0; int hold = 0; };      // one gain stage: follower with hold, then attack
    struct Hilbert { float x[2][4][2]{}, y[2][4][2]{}, last = 0; float power(float in); };
    struct Voice { Segment comp, lim; Hilbert hilbert; float meanSquare = 0, envelope = 0; };
    struct Times { float attack, release, limRelease; int hold; };

    static void curve(const Band& band, float levelDb, float& comp, float& lim);
    static float smooth(Segment& s, float size, float attack, float release, int hold);
    void updateFilters();

    double rate_ = 48000;
    int bands_ = 0, sections_ = 0, mask_ = 0, write_ = 0;
    float crossover_[maxBands - 1]{}, filterHz_ = -1, thrust_ = -1, rmsCoef_ = 0, envelopeCoef_ = 0, autoCoef_ = 0;
    int filterSlope_ = -1;
    DetectionFilter filter_ = DetectionFilter::Off;
    BandSplit split_[2], detectSplit_[2];
    Sos detect_[2][4];
    Voice voice_[2][maxBands];
    float average_[maxBands]{}, averageOut_[maxBands]{};   // auto gain: mean power into and out of each band
    std::vector<float> ring_[2][maxBands];
    std::array<std::atomic<float>, maxBands> meter_{};
};
} // namespace sonora::dsp::master
