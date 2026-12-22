#pragma once
#include "devices/native/Biquad.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace sonora::engine
{
// MAS-2. A track's render job is the only writer. Publish the dominant band
// in one word tagged with the listen pass, so silent tracks never inherit an old result.
class TrackBandMeter
{
public:
    void listen(uint32_t pass) { requested_.store(pass, std::memory_order_release); }
    int suggestion(uint32_t pass) const
    {
        const auto v = result_.load(std::memory_order_acquire);
        return pass && (v >> 32) == pass ? (int) (v & 3) - 1 : -1;
    }
    void push(const float* left, const float* right, int count, double rate)
    {
        const auto pass = requested_.load(std::memory_order_acquire);
        if (! pass) return;
        if (pass != current_ || std::abs(rate - rate_) > .1)
        {
            current_ = pass;
            rate_ = rate;
            state_ = {};
            power_ = {};
            samples_ = 0;
            using Type = devices::BiquadCoeffs::Type;
            filters_[0] = devices::BiquadCoeffs::make(Type::LowPass, rate, 160, .707, 0);
            filters_[1] = devices::BiquadCoeffs::make(Type::HighPass, rate, 160, .707, 0);
            filters_[2] = devices::BiquadCoeffs::make(Type::LowPass, rate, 4000, .707, 0);
            filters_[3] = devices::BiquadCoeffs::make(Type::HighPass, rate, 4000, .707, 0);
        }
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& s = state_[(size_t) ch];
            const auto* data = ch ? right : left;
            for (int i = 0; i < count; ++i)
            {
                const double low = s[0].process(filters_[0], data[i]);
                const double mid = s[2].process(filters_[2], s[1].process(filters_[1], data[i]));
                const double high = s[3].process(filters_[3], data[i]);
                power_[0] += low * low;
                power_[1] += mid * mid;
                power_[2] += high * high;
            }
        }
        samples_ += count;
        const double total = power_[0] + power_[1] + power_[2];
        const auto best = std::max_element(power_.begin(), power_.end());
        const bool clear = samples_ >= rate * .15 && total > samples_ * 2.e-8 && *best >= total * .52;
        result_.store(((uint64_t) pass << 32) | (clear ? (uint64_t) (best - power_.begin()) + 1 : 0), std::memory_order_release);
    }
private:
    std::atomic<uint32_t> requested_{0};
    std::atomic<uint64_t> result_{0};
    uint32_t current_ = 0;
    double rate_ = 0, samples_ = 0;
    std::array<devices::BiquadCoeffs, 4> filters_{};
    std::array<std::array<devices::BiquadState, 4>, 2> state_{};
    std::array<double, 3> power_{};
};

struct AnalyzerLevels
{
    static constexpr std::array<float, 30> centres{25,31.5f,40,50,63,80,100,125,160,200,250,315,400,500,630,
                                                  800,1000,1250,1600,2000,2500,3150,4000,5000,6300,8000,10000,12500,16000,20000};
    std::array<float, 30> bands{}, peaks{};
    std::array<float, 2> rms{}, peak{};
};

// Runs on MasterMonitor's worker. Constant relative bandwidth resolves the bass
// without relying on a single FFT bin. Average both channels' power, even in antiphase.
class MasterAnalyzer
{
public:
    void prepare(double rate)
    {
        levels_ = {};
        states_ = {};
        for (size_t j = 0; j < coeffs_.size(); ++j)
        {
            const double hz = AnalyzerLevels::centres[j];
            const double w = 2 * M_PI * hz / rate;
            const double q = hz < rate * .49 ? .5 / std::sinh(std::log(2.) / 6 * w / std::sin(w)) : 1.;
            coeffs_[j] = devices::BiquadCoeffs::make(devices::BiquadCoeffs::Type::BandPass, rate, hz, q, 0);
        }
        rate_ = rate;
        decay_ = (float) std::exp(-1.5 / rate);
        rmsCoef_ = (float) -std::expm1(-1 / (.30 * rate));
        bandCoef_ = (float) -std::expm1(-1 / (.10 * rate));
    }
    void push(const float* l, const float* r, int n)
    {
        for (size_t j = 0; j < coeffs_.size() && AnalyzerLevels::centres[j] < rate_ * .49; ++j)
        {
            auto& pair = states_[j];
            auto& p = levels_.bands[j];
            auto& peak = levels_.peaks[j];
            for (int i = 0; i < n; ++i)
            {
                const float a = pair[0].process(coeffs_[j], l[i]), b = pair[1].process(coeffs_[j], r[i]);
                p += bandCoef_ * (.5f * (a * a + b * b) - p);
                peak = std::max(p, peak * decay_);
            }
        }
        for (size_t ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
            {
                const float x = (ch ? r : l)[i];
                levels_.rms[ch] += rmsCoef_ * (x * x - levels_.rms[ch]);
                levels_.peak[ch] = std::max(std::abs(x), levels_.peak[ch] * decay_);
            }
    }
    AnalyzerLevels levels() const { return levels_; }
private:
    AnalyzerLevels levels_;
    std::array<devices::BiquadCoeffs, 30> coeffs_{};
    std::array<std::array<devices::BiquadState, 2>, 30> states_{};
    double rate_ = 0;
    float rmsCoef_ = 0, bandCoef_ = 0, decay_ = 0;
};
} // namespace sonora::engine
