#include "devices/native/AnalogEffects.h"

namespace sonora::devices
{
namespace
{
using Type = BiquadCoeffs::Type;
SvfCoeffs response(Type type, double rate, double frequency, double q, double gain = 0)
{
    return SvfCoeffs::fromBiquad(BiquadCoeffs::make(type, rate, frequency, q, gain));
}

void advance(double& phase, double step)
{
    phase += step;
    if (phase >= 1) phase -= 1;
}

template <size_t N>
void approach(std::array<float, N>& current, const std::array<float, N>& target, float speed)
{
    for (size_t i = 0; i < N; ++i) current[i] += (target[i] - current[i]) * speed;
}
} // namespace

TapeBus::TapeBus() : NativeDevice({
    makeParam("Drive", "Drive", -12, 24, 6.4f, "dB"),
    makeParam("Saturation", "Saturation", 0, 100, 64, "pct"),
    makeParam("Emphasis", "Emphasis", 0, 18, 6, "dB"),
    makeParam("Flutter", "Flutter", 0, 100, 100, "pct"),
    makeParam("LowCut", "Low Cut", 15, 250, 66, "Hz"),
    makeParam("Tone", "Tone", -9, 9, 0, "dB"),
    makeParam("Mix", "Mix", 0, 100, 100, "pct"),
    makeParam("Output", "Output", -30, 12, -6.4f, "dB")}) {}

std::vector<DeviceProcessor::UiGroup> TapeBus::uiGroups() const
{
    return {{"Record", {Drive, Saturation, Emphasis, Flutter}}, {"Replay", {LowCut, Tone, Mix, Output}}};
}

void TapeBus::prepare(double rate, int)
{
    rate_ = rate;
    transportDelay_ = std::max(4, (int) std::ceil(rate * .00012));
    for (auto& channel : channels_)
    {
        channel.wet.prepare(2 * transportDelay_);
        channel.dry.prepare(latencySamples());
    }
    reset();
}

void TapeBus::reset()
{
    phase_ = drift_ = 0;
    energy_ = 0;
    for (auto& channel : channels_)
    {
        channel.head.clear();
        channel.record.reset();
        channel.playback.reset();
        for (auto& state : channel.rumble) state.reset();
        for (auto& state : channel.rolloff) state.reset();
        channel.wet.reset();
        channel.dry.reset();
    }
    for (int i = 0; i < Count; ++i) smooth_[(size_t) i] = value(i);
    smooth_[Drive] = dsp::dbToGain(value(Drive));
    smooth_[Output] = dsp::dbToGain(value(Output));
}

void TapeBus::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    const std::array<float, Count> target{dsp::dbToGain(value(Drive)), value(Saturation), value(Emphasis),
        value(Flutter), value(LowCut), value(Tone), value(Mix), dsp::dbToGain(value(Output))};
    const float speed = dsp::timeToCoef(8, rate_);
    const float integrate = dsp::timeToCoef(12, rate_);
    const auto hp1 = response(Type::HighPass, rate_, target[LowCut], .5412);
    const auto hp2 = response(Type::HighPass, rate_, target[LowCut], 1.3066);
    const auto record = response(Type::HighShelf, rate_, 3600, .707, target[Emphasis]);
    const auto play = response(Type::HighShelf, rate_, 3600, .707, target[Tone] - target[Emphasis]);
    const double cutoff = std::min(15700., .43 * rate_);
    const auto top1 = response(Type::LowPass, rate_, cutoff, .5412);
    const auto top2 = response(Type::LowPass, rate_, cutoff, 1.3066);
    const bool bypass = isBypassed();
    const int count = std::min(2, audio.getNumChannels());
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        approach(smooth_, target, speed);
        // Two incommensurate rates keep mono material centred while giving
        // sustained notes a small pitch drift. Compensate the mean delay.
        const double motion = .65 * std::sin(2 * dsp::kPi * phase_) + .35 * std::sin(2 * dsp::kPi * drift_);
        const float delay = (float) (transportDelay_ + rate_ * .000052 * motion * smooth_[Flutter] * .01);
        advance(phase_, 5.83 / rate_);
        advance(drift_, .79 / rate_);
        float level = 0, input[2]{};
        for (int ch = 0; ch < count; ++ch)
        {
            auto& c = channels_[ch];
            const float dry = audio.getSample(ch, i);
            c.dry.write(dry);
            const float clean = c.rumble[1].process(hp2, c.rumble[0].process(hp1, dry));
            input[ch] = smooth_[Drive] * c.record.process(record, clean);
            level = std::max(level, input[ch] * input[ch]);
        }
        energy_ += integrate * (level - energy_);
        const float amount = smooth_[Saturation] * .03125f;
        const float compression = std::pow(1.f + 5.f * amount * amount * energy_, -.14f);
        for (int ch = 0; ch < count; ++ch)
        {
            auto& c = channels_[ch];
            auto phases = c.head.interpolate(input[ch]);
            for (auto& x : phases)
            {
                const float v = amount * x;
                x *= compression * (.465f + .535f / std::sqrt(1.f + v * v));
            }
            const float replay = c.playback.process(play, c.head.decimate(phases));
            c.wet.write(c.rolloff[1].process(top2, c.rolloff[0].process(top1, replay)));
            const float dry = c.dry.read((float) latencySamples());
            const float wet = c.wet.readCubic(delay) * smooth_[Output];
            audio.setSample(ch, i, bypass ? dry : std::lerp(dry, wet, .01f * smooth_[Mix]));
        }
    }
}

AnalogChorus::AnalogChorus() : NativeDevice({
    makeParam("Rate", "Rate", .03f, 5, .31f, "Hz"),
    makeParam("Depth", "Depth", 0, 100, 30, "pct"),
    makeParam("Delay", "Delay", 2, 50, 20, "ms"),
    makeParam("Feedback", "Feedback", -85, 85, 0, "pct"),
    makeParam("Spread", "Spread", 0, 180, 0, "deg"),
    makeParam("Color", "Color", 0, 100, 65, "pct"),
    makeParam("Mix", "Mix", 0, 100, 8, "pct"),
    makeParam("Output", "Output", -24, 12, 0, "dB")}) {}

std::vector<DeviceProcessor::UiGroup> AnalogChorus::uiGroups() const
{
    return {{"Modulation", {Rate, Depth, Delay, Spread}}, {"Circuit", {Feedback, Color, Mix, Output}}};
}

void AnalogChorus::prepare(double rate, int)
{
    rate_ = rate;
    for (auto& line : delays_) line.prepare((int) std::ceil(rate * .08));
    reset();
}

void AnalogChorus::reset()
{
    for (auto& line : delays_) line.reset();
    low_[0] = low_[1] = 0;
    phase_ = 0;
    for (int i = 0; i < Count; ++i) smooth_[(size_t) i] = value(i);
    smooth_[Output] = dsp::dbToGain(value(Output));
}

void AnalogChorus::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    std::array<float, Count> target{};
    for (int i = 0; i < Count; ++i) target[(size_t) i] = value(i);
    target[Output] = dsp::dbToGain(target[Output]);
    const float speed = dsp::timeToCoef(20, rate_);
    const float tone = 1.f - (float) std::exp(-2 * dsp::kPi * 6500 / rate_);
    const bool bypass = isBypassed();
    const int count = std::min(2, audio.getNumChannels());
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        approach(smooth_, target, speed);
        const float mix = smooth_[Mix] * .01f;
        const float color = smooth_[Color] * .02f * std::min(1.f, mix * 12.5f);
        for (int ch = 0; ch < count; ++ch)
        {
            auto& x = audio.getWritePointer(ch)[i];
            const double angle = 2 * dsp::kPi * phase_ + ch * dsp::kPi * smooth_[Spread] / 180.;
            const float delay = (float) (rate_ * .001 * smooth_[Delay] * (1. - smooth_[Depth] * .005 * std::sin(angle)));
            const float tap = delays_[ch].readCubic(delay - 1);
            low_[ch] += tone * (tap - low_[ch]);
            const float v = color * x;
            const float input = x / std::sqrt(1.f + v * v);
            delays_[ch].write(input + std::tanh(low_[ch]) * smooth_[Feedback] * .01f);
            if (! bypass) x = smooth_[Output] * std::lerp(input, low_[ch], mix);
        }
        advance(phase_, smooth_[Rate] / rate_);
    }
}
} // namespace sonora::devices
