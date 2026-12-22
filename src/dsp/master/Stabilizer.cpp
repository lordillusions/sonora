#include "dsp/master/Stabilizer.h"

namespace sonora::dsp::master
{
namespace
{
constexpr int bandsPerOctave = 12, maxRadius = 24;
constexpr float firstBandHz = 20.f, topBandHz = 20000.f, lnDb = 0.11512925f;   // ln(10) / 20
constexpr float targetSlope = -4.5f;      // dB per octave of the power density
constexpr float fitTopHz = 16000.f;      // the level fit reads 40 Hz .. 16 kHz, where the measured table ends
constexpr float floorDb = -24.f, ceilingDb = 9.f, cutRatio = .73f;
// Our bands under-read a narrow peak; with the excess scaled by this the measured narrow-bump cuts and the
// measured cuts on white noise both come out.
constexpr float cutExcess = 1.19f;

// Gain measured on -4.5 dB/oct noise at Amount 100 and Flattening 70, third octaves from 31.25 Hz to 16 kHz.
// Divided by 0.7 it is the default target minus the straight line.
constexpr float residual[] = {-1.0f, -.6f, -.1f, .3f, .7f, .9f, .9f, .7f, .4f, .3f, .7f, 1.1f, 1.2f, 1.1f,
                              .9f, .7f, .6f, .5f, .5f, .5f, .4f, .2f, 0.f, 0.f, -.5f, -1.4f, -3.2f, -6.3f};
constexpr int residualCount = (int) std::size(residual);

// Averaging time of the power spectrum in seconds. A power average answers a level rise faster than a fall
// when read in dB, which is the measured asymmetry (Speed 50: 0.37 s down, 0.83 s back for an 8 dB bump).
constexpr float shapeAverage[] = {.93f, .77f, .58f, .35f, .10f};   // Speed 0, 25, 50, 75, 100
constexpr float cutAverage[] = {.34f, .25f, .055f};                // Cut Speed 0, 50, 100
constexpr float cutRelease[] = {1.05f, .60f, .11f};                 // recovery of the cut, seconds

float byPercent(const float* table, int count, float percent)
{
    const float x = std::clamp(percent, 0.f, 100.f) * .01f * (float) (count - 1);
    const int i = std::min((int) x, count - 2);
    return table[i] + (x - (float) i) * (table[i + 1] - table[i]);
}

float residualAt(float hz)
{
    // Held below the table, continued with its last slope above it.
    const float x = std::clamp(3.f * std::log2(hz / 1000.f) + 15.f, 0.f, (float) residualCount + 2.f);
    const int i = std::min((int) x, residualCount - 2);
    return (residual[i] + (x - (float) i) * (residual[i + 1] - residual[i])) / .7f;
}

float targetAt(int target, float hz)
{
    const float octaves = std::log2(hz / 1000.f), fromCentre = std::log2(hz / 800.f);
    float db = targetSlope * octaves + residualAt(hz);
    if (target == Stabilizer::Brighter) db += 1.5f * octaves;
    if (target == Stabilizer::Warmer) db -= 1.5f * octaves;
    if (target == Stabilizer::FlatMids) db -= residualAt(hz) * (1.f - std::clamp(std::abs(fromCentre) - 2.65f, 0.f, 1.f));
    if (target == Stabilizer::Modern) db += .25f * std::min(fromCentre * fromCentre, 9.f);
    return db;
}

// 0 below hz / span, 1 above hz * span, raised cosine in log frequency.
float crossover(float hz, float centre, float span)
{
    const float t = std::clamp(.5f + .5f * std::log2(hz / centre) / std::log2(span), 0.f, 1.f);
    return .5f - .5f * std::cos((float) M_PI * t);
}

float lerpAt(const float* data, float position)
{
    const int i = (int) position;
    return data[i] + (position - (float) i) * (data[i + 1] - data[i]);
}
} // namespace

void Stabilizer::prepare(double rate)
{
    rate_ = rate;
    stft_.prepare(rate);
    bins_ = stft_.bins();
    const float binHz = (float) rate / (float) stft_.size(), top = std::min(topBandHz, .49f * (float) rate);
    bands_ = std::max(2, (int) (bandsPerOctave * std::log2(top / firstBandHz)) + 1);

    const auto n = (size_t) bands_, nb = (size_t) bins_;
    for (auto* v : {&bandLow_, &bandHigh_, &deviation_, &curve_, &cut_}) v->assign(n + 1, 0.f);
    for (auto& t : target_) t.assign(n, 0.f);
    for (auto* v : {&power_, &position_, &low_, &high_, &work_}) v->assign(nb, 0.f);
    prefix_.assign(nb + 1, 0.);
    kernel_.assign(maxRadius + 1, 0.f);
    shown_ = std::make_unique<std::atomic<float>[]>(nb);

    // Bands are a twelfth of an octave wide but never narrower than one bin, so the lows are as coarse as
    // the transform. Bin k covers [k - 0.5, k + 0.5]; the DC bin is left out.
    const float halfWidth = .5f * (std::exp2(.5f / bandsPerOctave) - std::exp2(-.5f / bandsPerOctave));
    const float lastEdge = (float) bins_ - .5f, fitTop = std::min(fitTopHz, .45f * (float) rate);
    fitFirst_ = bands_ - 1;
    fitLast_ = 0;
    for (int m = 0; m < bands_; ++m)
    {
        const float hz = firstBandHz * std::exp2((float) m / bandsPerOctave), centre = hz / binHz;
        const float half = std::max(.5f, centre * halfWidth);
        float lo = std::max(.5f, centre - half), hi = std::max(lo + 1.f, centre + half);
        if (hi > lastEdge)
        {
            hi = lastEdge;
            lo = std::min(lo, hi - 1.f);
        }
        bandLow_[(size_t) m] = lo;
        bandHigh_[(size_t) m] = hi;
        // The target is read where the band really sits (the lowest bands all sit on the first bin).
        for (int t = 0; t < targetCount; ++t) target_[t][(size_t) m] = targetAt(t, .5f * (lo + hi) * binHz);
        if (hz >= 40.f && hz <= fitTop)
        {
            fitFirst_ = std::min(fitFirst_, m);
            fitLast_ = std::max(fitLast_, m);
        }
    }
    for (int k = 0; k < bins_; ++k)
    {
        const float hz = std::max((float) k * binHz, firstBandHz);
        position_[(size_t) k] = std::clamp(bandsPerOctave * std::log2(hz / firstBandHz), 0.f, (float) bands_ - 1.f);
        low_[(size_t) k] = 1.f - crossover(hz, 190.f, (float) M_SQRT2);
        high_[(size_t) k] = crossover(hz, 3200.f, 1.7f);
    }
    loudFirst_ = 0;
    loudLast_ = std::clamp((int) (top / binHz), 1, bins_ - 1);
    reset();
}

void Stabilizer::reset()
{
    stft_.reset();
    std::fill(power_.begin(), power_.end(), 0.f);
    std::fill(cut_.begin(), cut_.end(), 0.f);
    for (int k = 0; k < bins_; ++k) shown_[(size_t) k].store(0.f, std::memory_order_relaxed);
}

void Stabilizer::process(float* l, float* r, int n)
{
    stft_.process(l, r, n, [this](Stft::Bins& a, Stft::Bins& b) { frame(a, b); });
}

float Stabilizer::bandPower(int band) const
{
    const double* sum = prefix_.data();
    const float* pw = power_.data();
    const auto integral = [&](float edge)
    {
        const float x = edge + .5f;
        const int k = std::min((int) x, bins_ - 1);
        return sum[k] + (double) (x - (float) k) * (double) pw[k];
    };
    const float lo = bandLow_[(size_t) band], hi = bandHigh_[(size_t) band];
    return (float) ((integral(hi) - integral(lo)) / (double) (hi - lo));
}

void Stabilizer::frame(Stft::Bins& l, Stft::Bins& r)
{
    const auto percent = [](float v) { return std::clamp(v, 0.f, 100.f) * .01f; };
    const bool cutting = p.mode == 1;
    const float amount = percent(p.amount), frames = (float) rate_ / (float) stft_.hop();
    float* pw = power_.data();
    float* dev = deviation_.data();
    float* curve = curve_.data();

    // Stereo-linked power spectrum, averaged over time. The double prefix sum keeps weak bands exact.
    const float keep = onePole(cutting ? byPercent(cutAverage, 3, p.cutSpeed) : byPercent(shapeAverage, 5, p.speed), frames);
    double sum = 0;
    for (int k = 0; k < bins_; ++k)
    {
        const float now = std::norm(l[(size_t) k]) + std::norm(r[(size_t) k]);
        pw[k] = now + keep * (pw[k] - now);
        prefix_[(size_t) k] = sum;
        sum += (double) pw[k];
    }
    prefix_[(size_t) bins_] = sum;

    // Target minus spectrum per band, with the level fitted out (least-squares offset): only the shape counts.
    const float* target = target_[(size_t) std::clamp(p.target, 0, targetCount - 1)].data();
    float mean = 0;
    for (int m = 0; m < bands_; ++m)
    {
        dev[m] = target[m] - powerToDb(bandPower(m));
        if (m >= fitFirst_ && m <= fitLast_) mean += dev[m];
    }
    mean /= (float) std::max(1, fitLast_ - fitFirst_ + 1);
    for (int m = 0; m < bands_; ++m) dev[m] = std::clamp(dev[m] - mean, -40.f, 40.f);

    if (cutting)
    {
        const float theta = 9.5f - 7.4f * percent(p.sensitivity);
        const float attack = 1.f - onePole(.25f * byPercent(cutAverage, 3, p.cutSpeed), frames);
        const float release = 1.f - onePole(byPercent(cutRelease, 3, p.cutSpeed), frames);
        for (int m = 0; m < bands_; ++m)
        {
            const float wanted = cutRatio * amount * std::max(0.f, -cutExcess * dev[m] - theta);
            cut_[(size_t) m] += (wanted > cut_[(size_t) m] ? attack : release) * (wanted - cut_[(size_t) m]);
            curve[m] = -cut_[(size_t) m];
        }
    }
    else
    {
        // Gaussian in log frequency, full width at half maximum 0.25..1.5 octaves.
        const float k = amount * percent(p.flattening);
        const float sigma = (.25f + 1.25f * percent(p.smoothing)) * bandsPerOctave / 2.3548f;
        const int radius = std::min(maxRadius, (int) std::ceil(3.f * sigma));
        for (int j = 0; j <= radius; ++j) kernel_[(size_t) j] = std::exp(-.5f * (float) (j * j) / (sigma * sigma));
        for (int m = 0; m < bands_; ++m)
        {
            float acc = 0, weight = 0;
            for (int i = std::max(0, m - radius); i <= std::min(bands_ - 1, m + radius); ++i)
            {
                const float w = kernel_[(size_t) std::abs(i - m)];
                acc += w * dev[i];
                weight += w;
            }
            curve[m] = k * acc / weight;
        }
    }
    curve[bands_] = curve[bands_ - 1];

    // Shape keeps the overall power: one broadband offset, taken before the ceiling applies.
    double before = 0, after = 0;
    for (int k = 0; k < bins_; ++k)
    {
        work_[(size_t) k] = lerpAt(curve, position_[(size_t) k]);
        if (! cutting && k >= loudFirst_ && k <= loudLast_)
        {
            const double weight = k == 0 ? .5 * (double) pw[k] : (double) pw[k];   // the DC bin has no mirror image
            before += weight;
            after += weight * std::exp(2. * (double) lnDb * (double) work_[(size_t) k]);
        }
    }
    const float offset = before > 0 && after > 0 ? (float) (-10. * std::log10(after / before)) : 0.f;
    const float ceiling = cutting ? 0.f : ceilingDb * amount;
    const float lowAmount = percent(p.lowAmount), midAmount = percent(p.midAmount), highAmount = percent(p.highAmount);
    for (int k = 0; k < bins_; ++k)
    {
        const float lo = low_[(size_t) k], hi = high_[(size_t) k];
        const float region = lowAmount * lo + highAmount * hi + midAmount * (1.f - lo - hi);
        const float db = region * std::clamp(work_[(size_t) k] + offset, floorDb, ceiling);
        const float gain = std::exp(lnDb * db);
        l[(size_t) k] *= gain;
        r[(size_t) k] *= gain;
        shown_[(size_t) k].store(db, std::memory_order_relaxed);
    }
}

void Stabilizer::gains(float* dB, const float* hz, int n) const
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
