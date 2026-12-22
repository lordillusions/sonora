#pragma once
#include "core/ToneBands.h"
#include "devices/NativeDevice.h"
#include "devices/native/Biquad.h"
#include "dsp/AudioDisplayTap.h"

namespace sonora::devices
{
// MAS-5. Linked tone controls live in a separate track insert. A track can
// participate in more than one range without changing its routing or its existing EQ.
class ToneGroup final : public NativeDevice
{
public:
    ToneGroup();
    static BiquadCoeffs filter(int band, double rate, float gain);
    std::string name() const override { return "Sonora Tone Group"; }
    void prepare(double rate, int) override { rate_ = rate; reset(); }
    void reset() override { for (auto& pair : filters_) for (auto& f : pair) f.reset(); }
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
private:
    double rate_ = 48000;
    SvfState filters_[model::toneBands][2]{};
};

class MasterEq final : public NativeDevice
{
public:
    enum { Enabled, Shape, Frequency, Gain, Q, Channel, Threshold, Range, Stride, Bands = 24, Timing = Bands * Stride,
           Slope = Timing + 2 * Bands, MaxSections = 8 };
    enum FilterType { Bell, LowShelf, HighShelf, LowCut, HighCut, Notch, BandPass, Tilt, AllPass };
    static bool hasGain(int type) { return type <= HighShelf || type == Tilt; }
    static bool isCut(int type) { return type == LowCut || type == HighCut; }
    struct Response
    {
        std::array<BiquadCoeffs, MaxSections> sections{};
        int count = 1;
        double magnitudeAt(double hz, double rate) const
        {
            double mag = 1;
            for (int i = 0; i < count; ++i) mag *= sections[(size_t) i].magnitudeAt(hz, rate);
            return mag;
        }
    };
    MasterEq();
    std::string name() const override { return "Sonora Master EQ"; }
    std::vector<UiGroup> uiGroups() const override;
    dsp::AudioDisplayTap tap, rackTap, inputTap;
    void prepare(double rate, int) override { rate_ = rate; tap.prepare(rate); rackTap.prepare(rate); inputTap.prepare(rate); reset(); }
    void reset() override;
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    Response response(int band, double rate, float offset = 0) const;
    float dynamicGain(int band) const { return reduction_[band].load(std::memory_order_relaxed); }
private:
    struct State
    {
        SvfState filter[MaxSections][2], detector[2];
        float envelope = 0;
        int channel = -1, sections = 0, type = -1;
    };
    double rate_ = 48000;
    State state_[Bands]{};
    std::atomic<float> reduction_[Bands]{};
};

class MasterBus final : public NativeDevice
{
public:
    enum { Threshold, Ratio, Attack, Release, Width, MonoHz, Presence, Air, Detail, Punch };
    static constexpr float presenceHz = 330, focusHz = 1700, airHz = 5000;
    MasterBus();
    std::string name() const override { return "Sonora Master Bus"; }
    void prepare(double rate, int) override { rate_ = rate; reset(); }
    void reset() override;
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    std::atomic<float> reduction{0};
private:
    double rate_ = 48000;
    float envelope_ = 0;
    SvfState side_;
    std::array<SvfState, 2> presence_{}, focus_{}, air_{}, detail_{};
    float fast_ = 0, slow_ = 0, detailMix_ = 0;
    std::array<SvfState, 2> bass_{};
    float bassFast_ = 0, bassSlow_ = 0, bassMix_ = 0;
};

// Four interpolation phases. Centred on sample 8 so the dry path stays integer aligned.
class MasterInterpolator
{
public:
    MasterInterpolator();
    static constexpr int delay = 8, taps = 17;
    using Phases = std::array<float, 4>;
    Phases interpolate(float sample);
    float decimate(const Phases& samples);
    void clear() { history_ = {}; down_ = {}; pos_ = downPos_ = 0; }
private:
    float kernel_[4][taps]{};
    std::array<float, taps> history_{};
    std::array<Phases, taps> down_{};
    int pos_ = 0, downPos_ = 0;
};

class MasterClipper final : public NativeDevice
{
public:
    enum { Drive, Ceiling, Knee, Curve, Mix, Trim };
    MasterClipper();
    std::string name() const override { return "Sonora Clipper"; }
    void prepare(double, int) override { reset(); }
    void reset() override;
    int latencySamples() const override { return 2 * MasterInterpolator::delay; }
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    std::atomic<float> reduction{0};
private:
    MasterInterpolator fir_[2];
    float dry_[2][16]{};
    int position_ = 0;
};

class MasterLimiter final : public NativeDevice
{
public:
    enum { Drive, Ceiling, Release, Adaptive, Lookahead, TruePeak };
    MasterLimiter();
    std::string name() const override { return "Sonora Master Limiter"; }
    void prepare(double, int) override;
    void reset() override;
    int latencySamples() const override { return look_ + MasterInterpolator::delay; }
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    std::atomic<float> reduction{0};
    // Read on the processing thread after a complete offline pass.
    float briefPeakWeight() const
    {
        const float ms = (float) (1000. * longest_ / rate_);
        const float fraction = (float) deep_ / (float) std::max<uint64_t>(1, active_);
        return std::clamp(std::min((90.f - ms) / 60.f, (.18f - fraction) / .13f), 0.f, 1.f);
    }
private:
    uint64_t deep_ = 0, active_ = 0;
    unsigned consecutive_ = 0, longest_ = 0;
    MasterInterpolator fir_[2];
    double rate_ = 48000, sum_ = 0;
    int look_ = 0, pos_ = 0, head_ = 0, tail_ = 0, smoothPos_ = 0, window_ = 0;
    float gain_ = 1, sustained_ = 0;
    uint64_t time_ = 0;
    struct Limit { float gain; uint64_t expiry; };
    std::vector<Limit> queue_;
    std::vector<float> average_;
    std::vector<std::array<float, 2>> delay_;
};
} // namespace sonora::devices
