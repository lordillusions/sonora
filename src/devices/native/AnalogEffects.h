#pragma once

#include "devices/NativeDevice.h"
#include "devices/native/Biquad.h"
#include "devices/native/Mastering.h"
#include "dsp/Dsp.h"

namespace sonora::devices
{
// Record pre-emphasis, linked level compression, oversampled magnetic
// saturation, replay EQ and a shared stereo transport.
class TapeBus final : public NativeDevice
{
public:
    enum { Drive, Saturation, Emphasis, Flutter, LowCut, Tone, Mix, Output, Count };
    TapeBus();
    std::string name() const override { return "Sonora Tape Bus"; }
    std::vector<UiGroup> uiGroups() const override;
    void prepare(double rate, int) override;
    void process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override;
    int latencySamples() const override { return 2 * MasterInterpolator::delay + transportDelay_; }
    void reset() override;
private:
    struct Channel
    {
        MasterInterpolator head;
        SvfState rumble[2], record, playback, rolloff[2];
        dsp::FractionalDelay wet, dry;
    };
    Channel channels_[2];
    std::array<float, Count> smooth_{};
    double rate_ = 48000, phase_ = 0, drift_ = 0;
    int transportDelay_ = 8;
    float energy_ = 0;
};

class AnalogChorus final : public NativeDevice
{
public:
    enum { Rate, Depth, Delay, Feedback, Spread, Color, Mix, Output, Count };
    AnalogChorus();
    std::string name() const override { return "Sonora Analog Chorus"; }
    std::vector<UiGroup> uiGroups() const override;
    void prepare(double rate, int) override;
    void process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override;
    void reset() override;
private:
    std::array<float, Count> smooth_{};
    dsp::FractionalDelay delays_[2];
    float low_[2]{};
    double rate_ = 48000, phase_ = 0;
};
} // namespace sonora::devices
