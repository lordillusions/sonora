#pragma once
#include "dsp/Dsp.h"
#include "engine/DelayLine.h"
#include <atomic>

namespace sonora::devices { class DeviceProcessor; }

namespace sonora::engine
{
// MAS-3. Capture the signal entering the first mastering processor. Preserve
// upstream inserts and line it up with the end of the chain, including lookahead.
struct MasterTap
{
    devices::DeviceProcessor* first = nullptr;
    juce::AudioBuffer<float> before;
    DelayLine delay;
    void prepare(const std::vector<devices::DeviceProcessor*>& processors, int maxBlock);
    void capture(const juce::AudioBuffer<float>& input, int n)
    {
        for (int ch = 0; ch < 2; ++ch) before.copyFrom(ch, 0, input, ch, 0, n);
        delay.processInPlace(before, n);
    }
};

// A worker can audition a prospective Main chain without replacing the editor's
// processors, changing their settings or exposing a candidate to live playback.
struct OfflineMasterRoute
{
    std::vector<devices::DeviceProcessor*> processors;
    MasterTap tap;
    bool preFader = false; // Mix Check measures the bus before Main volume and pan.
};

class MasterComparison
{
public:
    enum Mode { Direct, Before, After };
    struct Trims { float before = 0, after = 0; bool ready = false; };
    static Trims matching(float dry, float wet, float dryPeak, float wetPeak)
    {
        if (dry <= -70 || wet <= -70 || ! std::isfinite(dry) || ! std::isfinite(wet)) return {};
        // Only attenuate. Reserve a little common headroom if either feed is hot.
        const float common = std::min({dry, wet, dry - dryPeak - .1f, wet - wetPeak - .1f});
        return {common - dry, common - wet, true};
    }
    void select(Mode mode, Trims trims)
    {
        dryGain_.store(dsp::dbToGain(trims.before), std::memory_order_relaxed);
        wetGain_.store(dsp::dbToGain(trims.after), std::memory_order_relaxed);
        mode_.store(trims.ready ? mode : Direct, std::memory_order_release);
    }
    void reset() { dry_ = targetA_ = 0; wet_ = targetB_ = 1; remaining_ = 0; }
    // Only called on the hardware output copy, before click and reference playback.
    void render(float* const* out, int channels, const juce::AudioBuffer<float>& input, int frames, double rate)
    {
        const auto mode = mode_.load(std::memory_order_acquire);
        const float a = mode == Before ? dryGain_.load(std::memory_order_relaxed) : 0.f;
        const float b = mode == After ? wetGain_.load(std::memory_order_relaxed) : mode == Before ? 0.f : 1.f;
        if (mode == Direct && dry_ <= 0 && wet_ >= 1) return;
        const int fade = std::max(1, (int) (.012 * rate));
        if (std::abs(a - targetA_) > .00001f || std::abs(b - targetB_) > .00001f)
        {
            remaining_ = fade;
            targetA_ = a;
            targetB_ = b;
        }
        for (int i = 0; i < frames; ++i)
        {
            if (remaining_ > 0)
            {
                dry_ += (targetA_ - dry_) / (float) remaining_;
                wet_ += (targetB_ - wet_) / (float) remaining_;
                --remaining_;
            }
            for (int ch = 0; ch < std::min(2, channels); ++ch)
                if (out[ch]) out[ch][i] = wet_ * out[ch][i] + dry_ * input.getSample(ch, i);
        }
    }
private:
    std::atomic<Mode> mode_{Direct};
    std::atomic<float> dryGain_{1}, wetGain_{1};
    float dry_ = 0, wet_ = 1, targetA_ = 0, targetB_ = 1;
    int remaining_ = 0;
};
} // namespace sonora::engine
