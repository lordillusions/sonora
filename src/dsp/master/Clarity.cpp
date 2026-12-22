#include "dsp/master/Clarity.h"

namespace sonora::dsp::master
{
namespace
{
constexpr float lnDb = 0.11512925f;         // ln(10) / 20
constexpr float pinkSlope = -3.0103f;       // dB per octave of the power density
constexpr float ratio = .55f, limitDb = 6.f;
constexpr float analysisHz = 250.f;         // constant bandwidth: coarse in octaves at the low end, fine above
constexpr float edgeOutside = .2f, edgeInside = .3f;   // octaves of the ramp either side of a region cutoff
}

void Clarity::prepare(double rate)
{
    rate_ = rate;
    stft_.prepare(rate);
    bins_ = stft_.bins();
    const auto nb = (size_t) bins_;
    for (auto* v : {&octaves_, &edgeLow_, &edgeHigh_, &envelope_, &region_, &deviation_, &power_}) v->assign(nb, 0.f);
    prefix_.assign(nb + 1, 0.);
    shown_ = std::make_unique<std::atomic<float>[]>(nb);

    // Bin k covers [k - 0.5, k + 0.5]; the DC bin is left out of every band.
    const float binHz = (float) rate / (float) stft_.size(), half = std::max(.5f, .5f * analysisHz / binHz);
    for (int k = 0; k < bins_; ++k)
    {
        octaves_[(size_t) k] = std::log2(std::max((float) k, .5f) * binHz / 1000.f);
        edgeLow_[(size_t) k] = std::clamp((float) k - half, .5f, (float) bins_ - 1.5f);
        edgeHigh_[(size_t) k] = std::clamp((float) k + half, edgeLow_[(size_t) k] + 1.f, (float) bins_ - .5f);
    }
    reset();
}

void Clarity::reset()
{
    stft_.reset();
    std::fill(envelope_.begin(), envelope_.end(), 0.f);
    primed_ = false;
    for (int k = 0; k < bins_; ++k) shown_[(size_t) k].store(0.f, std::memory_order_relaxed);
}

void Clarity::process(float* l, float* r, int n)
{
    stft_.process(l, r, n, [this](Stft::Bins& a, Stft::Bins& b) { frame(a, b); });
}

void Clarity::frame(Stft::Bins& l, Stft::Bins& r)
{
    const float amount = std::clamp(p.amount, 0.f, 100.f) * .01f, frames = (float) rate_ / (float) stft_.hop();
    float* env = envelope_.data();
    float* dev = deviation_.data();
    float* region = region_.data();
    float* pw = power_.data();
    double* sum = prefix_.data();

    // Stereo-linked power. The double prefix sum keeps weak bands exact next to strong ones.
    double total = 0;
    for (int k = 0; k < bins_; ++k)
    {
        pw[k] = std::norm(l[(size_t) k]) + std::norm(r[(size_t) k]);
        sum[k] = total;
        total += (double) pw[k];
    }
    sum[bins_] = total;
    const auto integral = [&](float edge)
    {
        const float x = edge + .5f;
        const int k = std::min((int) x, bins_ - 1);
        return sum[k] + (double) (x - (float) k) * (double) pw[k];
    };

    // Band level follower in dB. Every band has the same width in Hz, so the upward bias of the asymmetric
    // follower on noise is the same everywhere and drops out with the level offset.
    const float attack = 1.f - onePole(.00025f * std::clamp(p.attack, 0.f, 1000.f), frames);
    const float release = 1.f - onePole(.0012f * std::clamp(p.release, 0.f, 1000.f), frames);
    const float slope = pinkSlope + std::clamp(p.tilt, -6.f, 6.f);
    const float low = std::log2(std::clamp(p.lowHz, 20.f, 20000.f) / 1000.f);
    const float high = std::max(low, std::log2(std::clamp(p.highHz, 20.f, 40000.f) / 1000.f));
    const float ramp = 1.f / (edgeOutside + edgeInside);
    float mean = 0, weight = 0;
    for (int k = 1; k < bins_; ++k)
    {
        const float lo = edgeLow_[(size_t) k], hi = edgeHigh_[(size_t) k];
        const float level = powerToDb((float) ((integral(hi) - integral(lo)) / (double) (hi - lo)));
        env[k] = primed_ ? env[k] + (level > env[k] ? attack : release) * (level - env[k]) : level;
        const float oct = octaves_[(size_t) k];
        region[k] = std::clamp((std::min(oct - low, high - oct) + edgeOutside) * ramp, 0.f, 1.f);
        dev[k] = slope * oct - env[k];
        mean += region[k] * dev[k];
        weight += region[k];
    }
    primed_ = true;
    region[0] = dev[0] = 0;
    if (weight > 0) mean /= weight;

    // Level offset that keeps the power of the region: two fixed-point steps through the real gain law.
    float offset = 0;
    for (int k = 1; k < bins_; ++k)
    {
        pw[k] = region[k] > 0 ? std::exp(2.f * lnDb * std::clamp(env[k] + mean, -90.f, 90.f)) : 0.f;
        dev[k] = ratio * std::clamp(dev[k] - mean, -60.f, 60.f);
    }
    for (int pass = 0; pass < 2 && amount > .01f; ++pass)
    {
        double before = 0, after = 0;
        for (int k = 1; k < bins_; ++k)
        {
            const float db = amount * region[k] * std::clamp(dev[k] + offset, -limitDb, limitDb);
            before += (double) pw[k];
            after += (double) pw[k] * std::exp(2. * (double) lnDb * (double) db);
        }
        if (before > 0 && after > 0)
            offset = std::clamp(offset - (float) (10. * std::log10(after / before)) / amount, -2.f * limitDb, 2.f * limitDb);
    }

    for (int k = 0; k < bins_; ++k)
    {
        const float db = amount > 0 ? amount * region[k] * std::clamp(dev[k] + offset, -limitDb, limitDb) : 0.f;
        const float gain = std::exp(lnDb * db);
        l[(size_t) k] *= gain;
        r[(size_t) k] *= gain;
        shown_[(size_t) k].store(db, std::memory_order_relaxed);
    }
}

void Clarity::gains(float* dB, const float* hz, int n) const
{
    const float perHz = (float) stft_.size() / (float) rate_;
    for (int i = 0; i < n; ++i)
    {
        if (bins_ < 2)
        {
            dB[i] = 0;
            continue;
        }
        const float x = std::clamp(hz[i] * perHz, 0.f, (float) bins_ - 1.001f);
        const int k = (int) x;
        const float a = shown_[(size_t) k].load(std::memory_order_relaxed), b = shown_[(size_t) k + 1].load(std::memory_order_relaxed);
        dB[i] = a + (x - (float) k) * (b - a);
    }
}
} // namespace sonora::dsp::master
