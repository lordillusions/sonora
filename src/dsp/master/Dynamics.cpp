#include "dsp/master/Dynamics.h"

namespace sonora::dsp::master
{
namespace
{
constexpr float dbPerNeper = 8.685889638f, neperPerDb = .1151292546f;

// 0 below the knee, x above it, quadratic across a knee of the given width.
float ramp(float x, float width)
{
    if (x <= -.5f * width) return 0;
    if (x >= .5f * width) return x;
    const float t = x + .5f * width;
    return t * t / (2 * width);
}

void firstOrder(Sos& s, double b0, double b1, double a1)
{
    s.b0 = b0; s.b1 = b1; s.b2 = 0; s.a1 = a1; s.a2 = 0;
}

float lerp3(float t, float a, float b, float c)     // thrust 0 / 50 / 100, geometric
{
    return t < .5f ? a * std::pow(b / a, 2 * t) : b * std::pow(c / b, 2 * t - 1);
}
} // namespace

// Sizes of the gain change of the two segments. The compressor's is a cut, or a boost when ratio < 1;
// the limiter's is a cut unless its ratio is the lower one.
void Dynamics::curve(const Band& band, float levelDb, float& comp, float& lim)
{
    const float width = 1.4f * std::clamp(band.knee, 0.f, 10.f);
    const float ratio = std::clamp(band.ratio, .1f, 30.f), limRatio = std::clamp(band.limRatio, .4f, 30.f);
    // Below the compressor threshold the limiter segment does (almost) nothing on the reference.
    const float limThreshold = std::max(band.limThreshold, band.threshold);
    comp = ratio >= 1 ? (1 - 1 / ratio) * ramp(levelDb - band.threshold, width)
                      : std::min((1 / ratio - 1) * ramp(band.threshold - levelDb, width), maxUpwardDb);
    lim = std::abs(1 / std::max(ratio, 1.f) - 1 / limRatio) * ramp(levelDb - limThreshold, width);
}

float Dynamics::curveDb(const Band& band, float levelDb)
{
    float comp, lim;
    curve(band, levelDb, comp, lim);
    return (band.ratio < 1 ? comp : -comp) + (1 / std::max(band.ratio, 1.f) < 1 / std::clamp(band.limRatio, .4f, 30.f) ? lim : -lim);
}

// The largest size is held for `hold` samples and then released, so a peak detector reads the crest of a
// tone; the attack is a one-pole on the way in only. Sizes are dB.
float Dynamics::smooth(Segment& s, float size, float attack, float release, int hold)
{
    if (size >= s.held) { s.held = size; s.hold = hold; }
    else if (s.hold > 0) --s.hold;
    else s.held = size + (s.held - size) * release;
    s.out = s.held > s.out ? s.held + (s.out - s.held) * attack : s.held;
    return s.out;
}

// Two all-pass chains 90 degrees apart (20 Hz to Nyquist at 48 kHz): the squared analytic magnitude.
float Dynamics::Hilbert::power(float in)
{
    static const float k[2][4]{{.4794008f, .8762184f, .9765975f, .9974992f}, {.1617585f, .7330289f, .9453497f, .9905991f}};
    float out[2];
    for (int path = 0; path < 2; ++path)
    {
        float v = in;
        for (int i = 0; i < 4; ++i)
        {
            const float w = k[path][i] * (v + y[path][i][1]) - x[path][i][1];
            x[path][i][1] = x[path][i][0]; x[path][i][0] = v;
            y[path][i][1] = y[path][i][0]; y[path][i][0] = w;
            v = w;
        }
        out[path] = v;
    }
    const float a = last;
    last = out[0];
    return a * a + out[1] * out[1];
}

void Dynamics::prepare(double rate)
{
    rate_ = rate;
    int size = 1;
    while (size < (int) (maxLookaheadMs * .001 * rate) + 2) size <<= 1;
    mask_ = size - 1;
    for (auto& channel : ring_) for (auto& ring : channel) ring.assign((size_t) size, 0.f);
    rmsCoef_ = onePole(.008, rate);
    envelopeCoef_ = onePole(.0005, rate);     // the reference's envelope reads noise 5 dB over its RMS: lightly smoothed
    autoCoef_ = onePole(1., rate);
    bands_ = 0;
    filterHz_ = thrust_ = -1;
    reset();
}

void Dynamics::reset()
{
    for (auto& s : split_) s.clear();
    for (auto& s : detectSplit_) s.clear();
    for (auto& channel : detect_) for (auto& s : channel) s.clear();
    for (auto& channel : voice_)
        for (int b = 0; b < maxBands; ++b)
        {
            channel[b] = {};
            // A lifting band starts from no lift instead of the full one.
            if (p.band[b].ratio < 1) channel[b].comp.held = channel[b].comp.out = maxUpwardDb;
        }
    for (auto& channel : ring_) for (auto& ring : channel) std::fill(ring.begin(), ring.end(), 0.f);
    for (auto& a : average_) a = 0;
    for (auto& a : averageOut_) a = 0;
    for (auto& m : meter_) m.store(0, std::memory_order_relaxed);
    write_ = 0;
}

int Dynamics::latency() const
{
    return (int) std::lround(std::clamp(p.lookahead, 0.f, maxLookaheadMs) * .001 * rate_);
}

void Dynamics::updateFilters()
{
    const int bands = std::clamp(p.bands, 1, maxBands);
    if (bands != bands_ || ! std::equal(crossover_, crossover_ + maxBands - 1, p.crossover))
    {
        std::copy(p.crossover, p.crossover + maxBands - 1, crossover_);
        for (int c = 0; c < 2; ++c)
        {
            split_[c].set(crossover_, bands - 1, rate_);
            detectSplit_[c].set(crossover_, bands - 1, rate_);
            if (bands != bands_) { split_[c].clear(); detectSplit_[c].clear(); }
        }
        bands_ = bands;
    }
    if (p.filter == filter_ && same(p.filterHz, filterHz_) && p.filterSlope == filterSlope_ && same(p.thrust, thrust_)) return;
    if (p.filter != filter_) for (auto& channel : detect_) for (auto& s : channel) s.clear();
    filter_ = p.filter; filterHz_ = p.filterHz; filterSlope_ = p.filterSlope; thrust_ = p.thrust;
    auto warp = [this] (double hz) { return std::tan(M_PI * std::clamp(hz, 5., .45 * rate_) / rate_); };
    sections_ = 0;
    for (auto& channel : detect_)
    {
        if (filter_ == DetectionFilter::HighPass)
        {
            const int order = 1 << std::clamp(filterSlope_, 0, 3);
            sections_ = std::max(1, order / 2);
            if (order == 1)
            {
                const double k = warp(filterHz_);
                firstOrder(channel[0], 1 / (1 + k), -1 / (1 + k), (k - 1) / (k + 1));
            }
            else
                for (int i = 0; i < order / 2; ++i)
                    channel[i].highpass(filterHz_, rate_, .5 / std::cos(M_PI * (2 * i + 1) / (2 * order)));
        }
        else if (filter_ == DetectionFilter::Tilt)
        {
            // Measured as a 6 dB/oct high-pass whose corner rises with thrust, times a treble shelf.
            const float t = std::clamp(thrust_, 0.f, 100.f) * .01f;
            const double k = warp(lerp3(t, 110, 590, 1000)), kz = warp(lerp3(t, 3100, 2600, 2200)), kp = warp(lerp3(t, 10000, 8300, 7300));
            firstOrder(channel[0], 1 / (1 + k), -1 / (1 + k), (k - 1) / (k + 1));
            firstOrder(channel[1], kp / kz * (kz + 1) / (kp + 1), kp / kz * (kz - 1) / (kp + 1), (kp - 1) / (kp + 1));
            sections_ = 2;
        }
    }
}

void Dynamics::process(float* l, float* r, int n)
{
    if (n <= 0) return;
    updateFilters();
    const int delay = latency();
    const bool filtered = filter_ != DetectionFilter::Off, link = p.stereoLink;
    const float globalGain = dbToGain(std::clamp(p.gain, -30.f, 30.f)), globalMix = std::clamp(p.mix, 0.f, 100.f) * .01f;
    Times times[maxBands];
    float bandGain[maxBands], bandMix[maxBands], extreme[maxBands]{}, limSign[maxBands];
    bool lift[maxBands];
    for (int b = 0; b < bands_; ++b)
    {
        const Band& band = p.band[b];
        const float attack = std::clamp(band.attack, 0.f, 500.f), release = std::clamp(band.release, 0.f, 5000.f);
        // Measured: tau = 0.7 x the setting; the release starts after a flat stretch as long as the attack;
        // the limiter segment recovers faster and never instantly.
        times[b] = {onePole(.0007 * attack, rate_), onePole(.0007 * release, rate_),
                    onePole(std::max(.00042 * release, .02), rate_), (int) (std::min(attack, release) * .001 * rate_)};
        bandGain[b] = dbToGain(std::clamp(band.gain, -30.f, 30.f));
        bandMix[b] = std::clamp(band.mix, 0.f, 100.f) * .01f;
        lift[b] = band.ratio < 1;
        limSign[b] = 1 / std::max(band.ratio, 1.f) < 1 / std::clamp(band.limRatio, .4f, 30.f) ? 1.f : -1.f;
        if (! p.autoGain) average_[b] = averageOut_[b] = 0;
    }

    float* io[2]{l, r};
    for (int i = 0; i < n; ++i)
    {
        float audio[2][maxBands], side[2][maxBands], wet[2]{}, dry[2]{};
        for (int c = 0; c < 2; ++c)
        {
            const float x = io[c][i];
            split_[c].process(x, audio[c]);
            if (filtered)
            {
                float v = x;
                for (int s = 0; s < sections_; ++s) v = detect_[c][s].tick(v);
                detectSplit_[c].process(v, side[c]);
            }
        }
        for (int b = 0; b < bands_; ++b)
        {
            const Band& band = p.band[b];
            float delayed[2], level[2], gainDb[2];
            for (int c = 0; c < 2; ++c)
            {
                ring_[c][b][(size_t) write_] = audio[c][b];
                delayed[c] = ring_[c][b][(size_t) ((write_ - delay) & mask_)];
                dry[c] += delayed[c];
            }
            if (band.bypass)
            {
                wet[0] += delayed[0];
                wet[1] += delayed[1];
                continue;
            }
            for (int c = 0; c < 2; ++c)
            {
                const float x = filtered ? side[c][b] : audio[c][b];
                Voice& v = voice_[c][b];
                switch (p.detector)
                {
                    case Detector::Peak: level[c] = std::abs(x); break;
                    case Detector::Rms:     // scaled so a sine reads its peak
                        v.meanSquare = x * x + (v.meanSquare - x * x) * rmsCoef_;
                        level[c] = std::sqrt(2 * v.meanSquare);
                        break;
                    case Detector::Envelope:
                    {
                        const float power = v.hilbert.power(x);
                        v.envelope = power + (v.envelope - power) * envelopeCoef_;
                        level[c] = std::sqrt(v.envelope);
                        break;
                    }
                }
            }
            if (link) level[0] = level[1] = std::max(level[0], level[1]);
            for (int c = 0; c < (link ? 1 : 2); ++c)
            {
                float comp, lim;
                curve(band, dbPerNeper * std::log(std::max(level[c], 1.e-7f)), comp, lim);
                Voice& v = voice_[c][b];
                // A lift is followed as the distance from the full lift, so loud moments pull it down fast.
                const float size = smooth(v.comp, lift[b] ? maxUpwardDb - comp : comp, times[b].attack, times[b].release, times[b].hold);
                gainDb[c] = (lift[b] ? maxUpwardDb - size : -size)
                          + limSign[b] * smooth(v.lim, lim, times[b].attack, times[b].limRelease, times[b].hold);
            }
            if (link) gainDb[1] = gainDb[0];
            // Auto gain: the band leaves as loud as it came in. Measured on the reference: with it on, the output's
            // level stays within 0.3 dB of the input's for any threshold, ratio and input level (the band gain comes
            // on top). The averaging time is not known: 1 s.
            float linear[2];
            for (int c = 0; c < 2; ++c) linear[c] = std::exp(neperPerDb * gainDb[c]);
            float makeUp = 1;
            if (p.autoGain)
            {
                const float in = .5f * (delayed[0] * delayed[0] + delayed[1] * delayed[1]);
                const float out = .5f * (delayed[0] * delayed[0] * linear[0] * linear[0] + delayed[1] * delayed[1] * linear[1] * linear[1]);
                average_[b] = in + (average_[b] - in) * autoCoef_;
                averageOut_[b] = out + (averageOut_[b] - out) * autoCoef_;
                if (averageOut_[b] > 1.e-12f) makeUp = std::clamp(std::sqrt(average_[b] / averageOut_[b]), .25f, 16.f);
            }
            for (int c = 0; c < 2; ++c)
            {
                if (std::abs(gainDb[c]) > std::abs(extreme[b])) extreme[b] = gainDb[c];
                const float gain = linear[c] * makeUp * bandGain[b];
                wet[c] += delayed[c] * (1 + bandMix[b] * (gain - 1));
            }
        }
        write_ = (write_ + 1) & mask_;
        for (int c = 0; c < 2; ++c) io[c][i] = dry[c] + globalMix * (wet[c] * globalGain - dry[c]);
    }
    for (int b = 0; b < maxBands; ++b) meter_[(size_t) b].store(b < bands_ ? extreme[b] : 0.f, std::memory_order_relaxed);
}
} // namespace sonora::dsp::master
