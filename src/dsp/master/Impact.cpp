#include "dsp/master/Impact.h"

namespace sonora::dsp::master
{
void Impact::prepare(double rate)
{
    rate_ = rate;
    set_ = false;
    reset();
}

void Impact::reset()
{
    for (auto& s : split_) s.clear();
    for (int c = 0; c < 2; ++c)
        for (int k = 0; k < bands; ++k) fast_[c][k] = slow_[c][k] = gainDb_[c][k] = 0.f;
}

void Impact::process(float* l, float* r, int n)
{
    if (! set_ || ! std::equal(p.crossover, p.crossover + 3, crossover_))
    {
        for (auto& s : split_) s.set(p.crossover, bands - 1, rate_);
        std::copy(p.crossover, p.crossover + 3, crossover_);
        set_ = true;
    }
    // Fast: peak follower on the squared sample, scaled so that a sine of amplitude a reads a^2. Slow: one pole
    // towards 0.81 x fast, which leaves the measured residual lift on a steady tone (+2.3 dB at -12 dBFS).
    // The fast release was not measured directly; 2.2 x Envelope reproduces the measured dip after a burst.
    // Without the reference's latency the gain rises a few ms later than there (band filter delay).
    const float envelope = std::clamp(p.envelopeMs, 10.f, 500.f) * 1.e-3f;
    const float attack = 1.f - onePole(std::max(p.attackMs, 1.f) * 1.e-3, rate_);
    const float release = 1.f - onePole(2.2 * envelope, rate_), slow = 1.f - onePole(11. * envelope, rate_);
    const float drive = 7.f / dbToGain(p.sensitivity), global = std::clamp(p.globalAmount, 0.f, 100.f) * 1.e-4f;
    float scale[bands];
    bool active = false;
    for (int k = 0; k < bands; ++k)
    {
        const float a = std::clamp(p.amount[k], -100.f, 100.f) * global;
        scale[k] = a < 0.f ? .5f * a : a;       // a negative amount is exactly -0.5x the positive law
        active = active || scale[k] != 0.f;
    }
    float* io[2]{l, r};
    for (int i = 0; i < n; ++i)
    {
        float band[2][bands], out[2]{};
        split_[0].process(l[i], band[0]);
        split_[1].process(r[i], band[1]);
        for (int k = 0; k < bands; ++k)
        {
            float power[2]{1.05f * band[0][k] * band[0][k] + 1.e-25f, 1.05f * band[1][k] * band[1][k] + 1.e-25f};
            if (p.link) power[0] = power[1] = .5f * (power[0] + power[1]);
            for (int c = 0; c < 2; ++c)
            {
                float& fast = fast_[c][k];
                fast += (power[c] > fast ? attack : release) * (power[c] - fast);
                slow_[c][k] += slow * (.81f * fast - slow_[c][k]);
                float gain = 1.f;
                if (scale[k] != 0.f)
                {
                    // 5.5 ln(1 + |u| / 5) dB with a soft ceiling near 18 dB, signed by u.
                    const float u = drive * (fast - slow_[c][k]);
                    const float law = 5.5f * std::log1p(std::abs(u) * .2f), t = law * (1.f / 18.f), t2 = t * t;
                    gainDb_[c][k] = std::copysign(law / std::sqrt(std::sqrt(1.f + t2 * t2)), u) * scale[k];
                    gain = std::exp(gainDb_[c][k] * .115129255f);
                }
                else
                    gainDb_[c][k] = 0.f;
                out[c] += gain * band[c][k];
            }
        }
        if (active)
            for (int c = 0; c < 2; ++c) io[c][i] = out[c];
    }
}
} // namespace sonora::dsp::master
