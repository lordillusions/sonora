#pragma once
// MAS-10. Shared pieces of the Sonora Master modules. No JUCE: every module compiles and tests on its own.
// A module is a plain class with
//     Params p;                       written by the owner on the processing thread before process()
//     void prepare(double rate);      may allocate
//     void reset();
//     int latency() const;            samples, constant for a given rate and structural parameters
//     void process(float* l, float* r, int n);   in place, any n, no allocation
// Behaviour is our own implementation of laws measured on the reference suite (docs/SONORA_MASTER.md).

#include "dsp/Fft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <vector>

namespace sonora::dsp::master
{
// Exact comparisons, where exact is meant: change detection and structural zeros.
template <typename T> bool same(T a, T b) { return ! (a < b) && ! (a > b); }
template <typename T> bool isZero(T a) { return same(a, T{}); }

inline float dbToGain(float db) { return std::pow(10.f, db * .05f); }
inline float gainToDb(float gain) { return 20.f * std::log10(std::max(gain, 1.e-9f)); }
inline float powerToDb(float power) { return 10.f * std::log10(std::max(power, 1.e-18f)); }
inline float onePole(double seconds, double rate) { return seconds <= 0 ? 0.f : (float) std::exp(-1. / (seconds * rate)); }

// Butterworth second-order section, transposed direct form II, double state.
struct Sos
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void lowpass(double hz, double rate, double q = M_SQRT1_2) { set(hz, rate, q, false); }
    void highpass(double hz, double rate, double q = M_SQRT1_2) { set(hz, rate, q, true); }
    void clear() { z1 = z2 = 0; }
    float tick(float x)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return (float) y;
    }
private:
    void set(double hz, double rate, double q, bool high)
    {
        const double w = 2 * M_PI * std::clamp(hz, 5., rate * .49) / rate, c = std::cos(w), alpha = std::sin(w) / (2 * q);
        const double a0 = 1 + alpha;
        b1 = (high ? -(1 + c) : 1 - c) / a0;
        b0 = b2 = std::abs(b1) * .5;
        a1 = -2 * c / a0;
        a2 = (1 - alpha) / a0;
    }
};

// Linkwitz-Riley 24 dB/oct split. low + high is an all-pass of the input.
struct Lr4
{
    Sos low[2], high[2];
    void set(double hz, double rate) { for (auto& s : low) s.lowpass(hz, rate); for (auto& s : high) s.highpass(hz, rate); }
    void clear() { for (auto& s : low) s.clear(); for (auto& s : high) s.clear(); }
    void split(float x, float& lo, float& hi) { lo = low[1].tick(low[0].tick(x)); hi = high[1].tick(high[0].tick(x)); }
};

// Up to four bands, minimum phase, zero latency. Lower bands pass through the all-pass of every later split,
// so the band sum is a pure all-pass of the input (flat magnitude).
class BandSplit
{
public:
    static constexpr int maxBands = 4;
    void set(const float* hz, int splits, double rate)
    {
        bands_ = std::clamp(splits, 0, maxBands - 1) + 1;
        for (int i = 0; i + 1 < bands_; ++i)
        {
            split_[i].set(hz[i], rate);
            for (int j = 0; j < i; ++j) fix_[i][j].set(hz[i], rate);
        }
    }
    void clear() { for (auto& s : split_) s.clear(); for (auto& row : fix_) for (auto& s : row) s.clear(); }
    int bands() const { return bands_; }
    void process(float x, float* out)
    {
        float rest = x;
        for (int i = 0; i + 1 < bands_; ++i)
        {
            float lo, hi;
            split_[i].split(rest, lo, hi);
            out[i] = lo;
            rest = hi;
            for (int j = 0; j < i; ++j)
            {
                float a, b;
                fix_[i][j].split(out[j], a, b);
                out[j] = a + b;
            }
        }
        out[bands_ - 1] = rest;
    }
private:
    int bands_ = 1;
    Lr4 split_[maxBands - 1], fix_[maxBands - 1][maxBands - 1];
};

// Streaming stereo STFT with 75% overlap and a Hann window on both sides. Latency is exactly size().
// The callback receives the spectra of both channels (bins 0..size/2) and edits them in place; apply real,
// smooth gains only.
class Stft
{
public:
    using Bins = std::vector<std::complex<float>>;
    void prepare(double rate)
    {
        order_ = rate > 60000 ? (rate > 120000 ? 12 : 11) : 10;
        size_ = 1 << order_;
        hop_ = size_ / 4;
        fft_ = std::make_unique<Fft>(order_);
        window_.resize((size_t) size_);
        for (int i = 0; i < size_; ++i) window_[(size_t) i] = .5f - .5f * std::cos(2 * (float) M_PI * (float) i / (float) size_);
        for (auto& c : in_) c.assign((size_t) size_, 0.f);
        for (auto& c : out_) c.assign((size_t) size_, 0.f);
        for (auto& c : work_) c.assign((size_t) size_, {});
        reset();
    }
    void reset()
    {
        for (auto& c : in_) std::fill(c.begin(), c.end(), 0.f);
        for (auto& c : out_) std::fill(c.begin(), c.end(), 0.f);
        pos_ = 0;
        count_ = 0;
    }
    int size() const { return size_; }
    int hop() const { return hop_; }
    int bins() const { return size_ / 2 + 1; }

    template <typename Edit>
    void process(float* l, float* r, int n, Edit&& edit)
    {
        float* io[2]{l, r};
        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < 2; ++c)
            {
                in_[c][(size_t) pos_] = io[c][i];
                io[c][i] = out_[c][(size_t) pos_];
                out_[c][(size_t) pos_] = 0;
            }
            pos_ = (pos_ + 1) & (size_ - 1);
            if (++count_ == hop_)
            {
                count_ = 0;
                frame(edit);
            }
        }
    }
private:
    template <typename Edit>
    void frame(Edit& edit)
    {
        for (int c = 0; c < 2; ++c)
        {
            for (int i = 0; i < size_; ++i)
                work_[c][(size_t) i] = in_[c][(size_t) ((pos_ + i) & (size_ - 1))] * window_[(size_t) i];
            fft_->transform(work_[c]);
        }
        edit(work_[0], work_[1]);
        // Hann squared at 75% overlap sums to 1.5. Inverse through the conjugate.
        const float scale = 1.f / (1.5f * (float) size_);
        for (int c = 0; c < 2; ++c)
        {
            auto& w = work_[c];
            for (int i = 1; i < size_ / 2; ++i) w[(size_t) (size_ - i)] = std::conj(w[(size_t) i]);
            for (auto& v : w) v = std::conj(v);
            fft_->transform(w);
            for (int i = 0; i < size_; ++i)
                out_[c][(size_t) ((pos_ + i) & (size_ - 1))] += w[(size_t) i].real() * window_[(size_t) i] * scale;
        }
    }
    int order_ = 10, size_ = 1024, hop_ = 256, pos_ = 0, count_ = 0;
    std::unique_ptr<Fft> fft_;
    std::vector<float> window_, in_[2], out_[2];
    Bins work_[2];
};

// Integer sample delay for dry paths and latency alignment.
class Delay
{
public:
    void prepare(int samples) { data_.assign((size_t) std::max(1, samples), 0.f); size_ = samples; pos_ = 0; }
    void reset() { std::fill(data_.begin(), data_.end(), 0.f); pos_ = 0; }
    float tick(float x)
    {
        if (size_ <= 0) return x;
        const float y = data_[(size_t) pos_];
        data_[(size_t) pos_] = x;
        if (++pos_ == size_) pos_ = 0;
        return y;
    }
private:
    std::vector<float> data_;
    int size_ = 0, pos_ = 0;
};
} // namespace sonora::dsp::master
