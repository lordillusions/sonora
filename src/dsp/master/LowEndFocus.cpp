#include "dsp/master/LowEndFocus.h"

namespace sonora::dsp::master
{
float LowEndFocus::contrastDb(float contrast, float below)
{
    const float c = std::clamp(contrast, -100.f, 100.f), a = std::abs(c);
    if (isZero(a)) return 0;
    // Fits of the measured two-tone tables: gain of the strongest component, gain far below it, the distance
    // of the half-way point and the steepness.
    const float top = c > 0 ? .0092f * a - .00002f * a * a : .0104f * a;
    const float far = c > 0 ? -(.17f * a + .00028f * a * a) : .112f * a;
    const float half = c > 0 ? 19 - .07f * a : 14.8f + .07f * a, power = c > 0 ? 4.8f - .016f * a : 4.3f;
    const float x = std::pow(std::max(below, 0.f) / half, power);
    return top + (far - top) * x / (1 + x);
}

void LowEndFocus::prepare(double rate)
{
    rate_ = rate;
    order_ = rate > 60000 ? (rate > 120000 ? 15 : 14) : 13;
    size_ = 1 << order_;
    hop_ = size_ / 4;
    fft_ = std::make_unique<Fft>(order_);
    window_.resize((size_t) size_);
    for (int i = 0; i < size_; ++i) window_[(size_t) i] = .5f - .5f * std::cos(2 * (float) M_PI * (float) i / (float) size_);
    for (auto& c : in_) c.assign((size_t) size_, 0.f);
    for (auto& c : out_) c.assign((size_t) size_, 0.f);
    for (auto& c : work_) c.assign((size_t) size_, {});
    // The region never reaches past 2 kHz.
    const size_t bins = (size_t) (2400. * size_ / rate) + 4;
    for (auto* v : {&power_, &level_, &weight_, &gainDb_}) v->assign(bins, 0.f);
    reset();
}

void LowEndFocus::reset()
{
    for (auto& c : in_) std::fill(c.begin(), c.end(), 0.f);
    for (auto& c : out_) std::fill(c.begin(), c.end(), 0.f);
    std::fill(gainDb_.begin(), gainDb_.end(), 0.f);
    pos_ = count_ = 0;
    active_ = false;
}

void LowEndFocus::process(float* l, float* r, int n)
{
    float* io[2]{l, r};
    const float mix = std::clamp(p.mix, 0.f, 100.f) * .01f;
    for (int i = 0; i < n; ++i)
    {
        for (int c = 0; c < 2; ++c)
        {
            const float delayed = in_[c][(size_t) pos_];
            in_[c][(size_t) pos_] = io[c][i];
            io[c][i] = delayed + mix * out_[c][(size_t) pos_];
            out_[c][(size_t) pos_] = 0;
        }
        pos_ = (pos_ + 1) & (size_ - 1);
        if (++count_ == hop_)
        {
            count_ = 0;
            frame();
        }
    }
}

void LowEndFocus::frame()
{
    const float contrast = std::clamp(p.contrast, -100.f, 100.f), gain = std::clamp(p.gain, -12.f, 12.f);
    if (isZero(contrast) && isZero(gain) && ! active_) return;     // exact delay, no transform

    for (int c = 0; c < 2; ++c)
    {
        for (int i = 0; i < size_; ++i)
            work_[c][(size_t) i] = in_[c][(size_t) ((pos_ + i) & (size_ - 1))] * window_[(size_t) i];
        fft_->transform(work_[c]);
    }

    // Region weights: full from low / 0.8 to 0.8 x high, raised cosine in log frequency down to nothing
    // at low / 1.15 and 1.15 x high (half depth a little inside each cutoff, as measured).
    const float hzPerBin = (float) (rate_ / size_), low = std::clamp(p.lowHz, 10.f, 1000.f), high = std::clamp(p.highHz, low * 1.5f, 2000.f);
    const float span = 1 / std::log(1.15f / .8f);
    const int last = std::min((int) weight_.size() - 2, (int) (high * 1.15f / hzPerBin) + 1);
    for (int k = 0; k <= last + 1; ++k)
    {
        const float hz = (float) k * hzPerBin;
        float w = 0;
        if (k > 0)
        {
            const float up = std::clamp(std::log(hz / (.8f * high)) * span, 0.f, 1.f), down = std::clamp(std::log(low / (.8f * hz)) * span, 0.f, 1.f);
            w = (.5f + .5f * std::cos((float) M_PI * up)) * (.5f + .5f * std::cos((float) M_PI * down));
        }
        weight_[(size_t) k] = k <= last ? w : 0.f;
        power_[(size_t) k] = std::norm(work_[0][(size_t) k]) + std::norm(work_[1][(size_t) k]);
    }
    // Level of each component: at a spectral peak the two strongest bins together read a tone the same
    // wherever it falls between bins.
    float strongest = 0;
    for (int k = 1; k <= last; ++k)
    {
        const float here = power_[(size_t) k], below = power_[(size_t) (k - 1)], above = power_[(size_t) (k + 1)];
        const float peak = here >= below && here >= above ? (here + .596f * std::max(below, above)) * (1 / 1.17f) : here;
        level_[(size_t) k] = peak * weight_[(size_t) k];
    }
    level_[0] = level_[(size_t) (last + 1)] = 0;
    // Components within a quarter octave of a peak share its gain.
    for (int k = 1; k <= last; ++k)
    {
        const int from = std::max(1, std::min(k - 1, (int) std::ceil((float) k * .8409f)));
        const int to = std::min(last, std::max(k + 1, (int) ((float) k * 1.1892f)));
        float shared = 0;
        for (int j = from; j <= to; ++j) shared = std::max(shared, level_[(size_t) j]);
        power_[(size_t) k] = shared;
        strongest = std::max(strongest, shared);
    }

    const bool smooth = p.mode == Mode::Smooth;
    const float attack = onePole(.1, rate_ / hop_), release = onePole(.175, rate_ / hop_);
    active_ = false;
    for (int k = 0; k <= last; ++k)
    {
        float target = 0;
        if (strongest > 1.e-30f && weight_[(size_t) k] > 0)
        {
            const float below = 10 * std::log10(strongest / std::max(power_[(size_t) k], strongest * 1.e-12f));
            target = weight_[(size_t) k] * (contrastDb(contrast, below) + gain);
        }
        float& g = gainDb_[(size_t) k];
        g = smooth ? target + (g - target) * (std::abs(target) > std::abs(g) ? attack : release) : target;
        if (std::abs(g) < 1.e-4f) g = 0;
        active_ = active_ || ! isZero(g);
        const float change = isZero(g) ? 0.f : dbToGain(g) - 1;
        work_[0][(size_t) k] *= change;
        work_[1][(size_t) k] *= change;
    }
    for (size_t k = (size_t) last + 1; k < gainDb_.size(); ++k) gainDb_[k] = 0;
    if (! active_) return;

    // Resynthesise the difference. Hann squared at 75% overlap sums to 1.5; inverse through the conjugate.
    const float scale = 1.f / (1.5f * (float) size_);
    for (int c = 0; c < 2; ++c)
    {
        auto& w = work_[c];
        std::fill(w.begin() + last + 1, w.end() - last, std::complex<float>());
        w[0] = std::conj(w[0]);
        for (int k = 1; k <= last; ++k)
        {
            w[(size_t) (size_ - k)] = w[(size_t) k];
            w[(size_t) k] = std::conj(w[(size_t) k]);
        }
        fft_->transform(w);
        for (int i = 0; i < size_; ++i)
            out_[c][(size_t) ((pos_ + i) & (size_ - 1))] += w[(size_t) i].real() * window_[(size_t) i] * scale;
    }
}
} // namespace sonora::dsp::master
