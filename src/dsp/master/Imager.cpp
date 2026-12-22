#include "dsp/master/Imager.h"

namespace sonora::dsp::master
{
void Imager::prepare(double rate)
{
    rate_ = rate;
    int size = 64;
    while (size < (int) (rate * .02) + 2) size <<= 1;
    line_.assign((size_t) size, 0.f);
    mask_ = size - 1;
    envK_ = 1.f - onePole(.01, rate);
    bands_ = 0;
    reset();
}

void Imager::reset()
{
    splitMid_.clear();
    splitSide_.clear();
    std::fill(line_.begin(), line_.end(), 0.f);
    pos_ = 0;
    envMid_ = envSide_ = envWide_ = 0.f;
    delayMs_ = -1.f;
}

void Imager::update()
{
    const int bands = std::clamp(p.bands, 1, BandSplit::maxBands);
    if (bands != bands_ || ! std::equal(p.crossover, p.crossover + 3, crossover_))
    {
        splitMid_.set(p.crossover, bands - 1, rate_);
        splitSide_.set(p.crossover, bands - 1, rate_);
        if (bands != bands_)
        {
            splitMid_.clear();
            splitSide_.clear();
        }
        bands_ = bands;
        std::copy(p.crossover, p.crossover + 3, crossover_);
    }
    if (p.stereoizer && ! stereoizer_) std::fill(line_.begin(), line_.end(), 0.f);
    stereoizer_ = p.stereoizer;
    if (! same(p.delayMs, delayMs_) || p.stereoizerMode != mode_)
    {
        delayMs_ = p.delayMs;
        mode_ = p.stereoizerMode;
        buildTaps();
    }
}

// Mode II: our own deterministic sequence with the measured statistics: about 2.1 taps per ms, four amplitude
// levels in equal counts from the largest to the smallest, random signs after a negative first tap at 0, and
// exponentially growing gaps (half of the taps in the first 8% of a span of 0.8 x delay).
void Imager::buildTaps()
{
    const float ms = std::clamp(p.delayMs, 1.f, 20.f);
    const int delay = std::min((int) std::lround((double) ms * 1.e-3 * rate_), mask_);
    if (p.stereoizerMode == 0)
    {
        tapCount_ = 1;
        tapDelay_[0] = delay;
        tapGain_[0] = 1.f;
        return;
    }
    static constexpr float level[4]{.2125f, .1375f, .0875f, .05f};
    tapCount_ = std::clamp((int) std::lround(2.1f * ms), 2, maxTaps);
    const double span = .8 * delay, curve = 4.88;
    std::uint32_t seed = 0x2545F491u;
    for (int i = 0; i < tapCount_; ++i)
    {
        const int t = (int) std::lround(span * std::expm1(curve * i / (tapCount_ - 1)) / std::expm1(curve));
        tapDelay_[i] = i == 0 ? 0 : std::min(std::max(t, tapDelay_[i - 1] + 1), mask_);
        seed = seed * 1664525u + 1013904223u;
        const float g = level[i * 4 / tapCount_];
        tapGain_[i] = i == 0 || (seed >> 16 & 1u) != 0 ? -g : g;
    }
}

void Imager::process(float* l, float* r, int n)
{
    update();
    const float amount = std::clamp(p.amount, 0.f, 100.f) * 1.e-4f;
    float gain[BandSplit::maxBands], feed[BandSplit::maxBands];
    for (int k = 0; k < BandSplit::maxBands; ++k)
    {
        const float w = std::clamp(p.width[k], -100.f, 100.f) * amount;
        gain[k] = 1.f + w;
        feed[k] = p.stereoizer ? std::max(w, 0.f) : 0.f;
    }
    const bool multi = bands_ > 1;
    for (int i = 0; i < n; ++i)
    {
        const float m = .5f * (l[i] + r[i]), s = .5f * (l[i] - r[i]);
        float mid = m, side = s, wide = gain[0] * s, send = feed[0] * m;
        if (multi)
        {
            float mb[BandSplit::maxBands], sb[BandSplit::maxBands];
            splitMid_.process(m, mb);
            splitSide_.process(s, sb);
            mid = side = wide = send = 0.f;
            for (int k = 0; k < bands_; ++k)
            {
                mid += mb[k];
                side += sb[k];
                wide += gain[k] * sb[k];
                send += feed[k] * mb[k];
            }
        }
        if (p.stereoizer)
        {
            line_[(size_t) pos_] = send;
            float v = 0.f;
            for (int t = 0; t < tapCount_; ++t) v += tapGain_[t] * line_[(size_t) ((pos_ - tapDelay_[t]) & mask_)];
            pos_ = (pos_ + 1) & mask_;
            wide += v;
        }
        if (p.preventAntiphase)
        {
            // Steady-state law S_out = max(min(G*S, M), S/2) on 10 ms power envelopes. The reference's
            // detector ballistics and whether it works per band are unknown; ours is wide-band.
            envMid_ += envK_ * (mid * mid - envMid_);
            envSide_ += envK_ * (side * side - envSide_);
            envWide_ += envK_ * (wide * wide - envWide_);
            const float target = std::max(std::min(envWide_, envMid_), .25f * envSide_);
            if (envWide_ > 1.e-18f && target < envWide_) wide *= std::sqrt(target / envWide_);
        }
        if (multi)
        {
            l[i] = mid + wide;
            r[i] = mid - wide;
        }
        else
        {
            const float d = wide - s;       // exactly 0 at width 0: the input passes bit for bit
            l[i] += d;
            r[i] -= d;
        }
    }
}
} // namespace sonora::dsp::master
