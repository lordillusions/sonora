#include "devices/native/MasterTransfer.h"
#include "devices/native/Mastering.h"
#include "dsp/Dsp.h"

namespace sonora::devices
{
namespace
{
using Type = BiquadCoeffs::Type;
constexpr Type shapes[]{Type::Peak, Type::LowShelf, Type::HighShelf, Type::HighPass, Type::LowPass, Type::Notch,
                        Type::BandPass, Type::HighShelf, Type::Notch};
std::vector<ParameterInfo> toneParams()
{
    std::vector<ParameterInfo> p;
    for (const std::string label : {"Low", "Mid", "High"})
    {
        p.push_back(makeParam(label + "On", label, 0, 1, 0, "", true));
        p.push_back(makeParam(label + "Gain", label + " dB", -9, 9, 0, "dB"));
    }
    for (size_t i = 0; i < model::masterCentres.size(); ++i)
    {
        const auto id = "Point" + std::to_string(i + 1);
        const std::string label = model::masterLabels[i];
        p.push_back(makeParam(id + "On", label + " Hz", 0, 1, 0, "", true));
        p.push_back(makeParam(id + "Gain", label + " dB", -9, 9, 0, "dB"));
    }
    return p;
}

std::vector<ParameterInfo> eqParams()
{
    std::vector<ParameterInfo> p;
    for (int b = 0; b < MasterEq::Bands; ++b)
    {
        const auto key = "Band" + std::to_string(b + 1);
        p.push_back(makeParam(key + "Active", "Active", 0, 1, b < 3 ? 1.f : 0.f, "", true));
        p.push_back(makeParam(key + "Type", "Type", 0, MasterEq::AllPass, b == 0 ? 1.f : b == 2 ? 2.f : 0.f, "", false,
                              {"Bell", "Low shelf", "High shelf", "Low cut", "High cut", "Notch", "Band pass", "Tilt", "All pass"}));
        p.push_back(makeParam(key + "Hz", "Freq", 20, 20000, b == 0 ? 120.f : b == 2 ? 6000.f : 1000.f, "Hz"));
        p.push_back(makeParam(key + "Gain", "Gain", -18, 18, 0, "dB"));
        p.push_back(makeParam(key + "Q", "Q", .1f, 24, .707f));
        p.push_back(makeParam(key + "Channel", "Channel", 0, 4, 0, "", false, {"Stereo", "Mid", "Side", "Left", "Right"}));
        p.push_back(makeParam(key + "Threshold", "Threshold", -72, 0, -24, "dB"));
        p.push_back(makeParam(key + "Range", "Dyn range", -12, 12, 0, "dB"));
    }
    // Preserve the parameter indices of the original twelve bands.
    for (int b = 0; b < MasterEq::Bands; ++b)
    {
        const auto key = "Band" + std::to_string(b + 1);
        p.push_back(makeParam(key + "Attack", "Attack", .1f, 200, 5, "ms"));
        p.push_back(makeParam(key + "Release", "Release", 5, 1500, 120, "ms"));
    }
    // Append the slope bank so legacy automation and timing indices stay stable.
    for (int b = 0; b < MasterEq::Bands; ++b)
        p.push_back(makeParam("Band" + std::to_string(b + 1) + "Slope", "dB/oct", 0, 5, 0, "", false,
                              {"12", "24", "36", "48", "72", "96"}));
    return p;
}
} // namespace

ToneGroup::ToneGroup() : NativeDevice(toneParams()) {}

BiquadCoeffs ToneGroup::filter(int band, double rate, float gain)
{
    if (band < model::broadBands)
    {
        constexpr Type types[]{Type::LowShelf, Type::Peak, Type::HighShelf};
        constexpr double hz[]{160, 1000, 4000};
        return BiquadCoeffs::make(types[band], rate, hz[band], .707, gain);
    }
    const size_t i = (size_t) (band - model::broadBands);
    const auto type = i == 0 ? Type::LowShelf : i + 1 == model::masterCentres.size() ? Type::HighShelf : Type::Peak;
    return BiquadCoeffs::make(type, rate, model::masterCentres[i], type == Type::Peak ? 1.1 : .707, gain);
}

void ToneGroup::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    if (isBypassed()) return;
    for (int band = 0; band < model::toneBands; ++band)
    {
        if (value(2 * band) < .5f)
        {
            for (auto& f : filters_[band]) f.reset();
            continue;
        }
        const auto c = SvfCoeffs::fromBiquad(filter(band, rate_, value(2 * band + 1)));
        for (int ch = 0; ch < 2; ++ch)
        {
            auto* x = audio.getWritePointer(ch);
            for (int i = 0; i < audio.getNumSamples(); ++i) x[i] = filters_[band][ch].process(c, x[i]);
        }
    }
}

MasterEq::MasterEq() : NativeDevice(eqParams()) {}

std::vector<DeviceProcessor::UiGroup> MasterEq::uiGroups() const
{
    std::vector<UiGroup> result;
    for (int b = 0; b < Bands; ++b)
    {
        UiGroup group{"Band " + std::to_string(b + 1), {}};
        for (int j = 0; j < Stride; ++j) group.params.push_back(b * Stride + j);
        group.params.push_back(Timing + 2 * b);
        group.params.push_back(Timing + 2 * b + 1);
        group.params.push_back(Slope + b);
        result.push_back(std::move(group));
    }
    return result;
}

void MasterEq::reset()
{
    tap.reset();
    rackTap.reset();
    inputTap.reset();
    for (auto& s : state_) s = {};
    for (auto& v : reduction_) v.store(0);
}

MasterEq::Response MasterEq::response(int band, double rate, float offset) const
{
    const int k = band * Stride;
    const int shape = (int) std::lround(value(k + Shape));
    const double q = value(k + Q), hz = value(k + Frequency), gain = value(k + Gain) + offset;
    Response r;
    constexpr int sections[]{1, 2, 3, 4, 6, 8};
    if (isCut(shape)) r.count = sections[std::lround(value(Slope + band))];
    for (int i = 0; i < r.count; ++i)
    {
        // Cascaded even-order Butterworth cuts. Only the last pole pair
        // receives resonance so a high Q cannot compound across sections.
        double resonance = q;
        if (r.count > 1)
        {
            resonance = .5 / std::cos(M_PI * (2 * i + 1) / (4 * r.count));
            if (i == r.count - 1) resonance *= q / .707;
        }
        auto& c = r.sections[(size_t) i];
        c = BiquadCoeffs::make(shapes[shape], rate, hz, resonance, gain);
        if (shape == Tilt)
        {
            // Centre the high shelf around unity for symmetrical ± gain/2.
            const double scale = std::pow(10., -gain / 40.);
            c.b0 *= scale;
            c.b1 *= scale;
            c.b2 *= scale;
        }
        if (shape == AllPass) { c.b0 = c.a2; c.b1 = c.a1; c.b2 = 1; }
    }
    return r;
}

void MasterEq::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    auto* l = audio.getWritePointer(0);
    auto* r = audio.getWritePointer(1);
    inputTap.push(l, r, audio.getNumSamples());
    if (isBypassed()) return;
    for (int b = 0; b < Bands; ++b)
    {
        const int k = b * Stride;
        auto& s = state_[b];
        const int mode = (int) std::lround(value(k + Channel));
        if (value(k + Enabled) < .5f)
        {
            s = {};
            reduction_[b].store(0, std::memory_order_relaxed);
            continue;
        }
        const int shape = (int) std::lround(value(k + Shape));
        const auto curve = response(b, rate_);
        if (mode != s.channel || curve.count != s.sections || shape != s.type)
        {
            s = {};
            s.channel = mode;
            s.sections = curve.count;
            s.type = shape;
        }
        const float range = hasGain(shape) ? value(k + Range) : 0.f;
        const float attack = dsp::timeToCoef(value(Timing + b * 2), rate_);
        const float release = dsp::timeToCoef(value(Timing + b * 2 + 1), rate_);
        const auto detector = SvfCoeffs::fromBiquad(BiquadCoeffs::make(Type::BandPass, rate_, value(k + Frequency), value(k + Q), 0));
        const float threshold = value(k + Threshold);
        float offset = 0;
        SvfCoeffs filters[MaxSections];
        for (int j = 0; j < curve.count; ++j)
            filters[j] = SvfCoeffs::fromBiquad(curve.sections[(size_t) j]);
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const float a = l[i], d = r[i];
            const float x = mode == 1 ? .5f * (a + d) : mode == 2 ? .5f * (a - d) : mode == 4 ? d : a;
            if (std::abs(range) > 1.e-6f)
            {
                float peak = std::abs(s.detector[0].process(detector, x));
                if (mode == 0) peak = std::max(peak, std::abs(s.detector[1].process(detector, d)));
                s.envelope += (peak - s.envelope) * (peak > s.envelope ? attack : release);
                if ((i & 15) == 0)
                {
                    offset = range * std::clamp((dsp::gainToDb(s.envelope) - threshold) / 12.f, 0.f, 1.f);
                    filters[0] = SvfCoeffs::fromBiquad(response(b, rate_, offset).sections[0]);
                }
            }
            float y = x, z = d;
            for (int j = 0; j < curve.count; ++j)
            {
                y = s.filter[j][0].process(filters[j], y);
                if (mode == 0) z = s.filter[j][1].process(filters[j], z);
            }
            if (mode == 0) { l[i] = y; r[i] = z; }
            else if (mode == 3) l[i] = y;
            else if (mode == 4) r[i] = y;
            else { l[i] += y - x; r[i] += mode == 1 ? y - x : x - y; }
        }
        reduction_[b].store(offset, std::memory_order_relaxed);
    }
    tap.push(l, r, audio.getNumSamples());
    rackTap.push(l, r, audio.getNumSamples());
}

MasterBus::MasterBus() : NativeDevice({
    makeParam("Threshold", "Threshold", -36, 0, -12, "dB"),
    makeParam("Ratio", "Ratio", 1, 4, 1),
    makeParam("Attack", "Attack", .5f, 100, 30, "ms"),
    makeParam("Release", "Release", 20, 800, 150, "ms"),
    makeParam("Width", "Width", 0, 160, 100, "pct"),
    makeParam("MonoHz", "Mono bass", 0, 300, 0, "Hz"),
    makeParam("Presence", "Presence", -5, 5, 0, "dB"),
    makeParam("Air", "Air", -6, 6, 0, "dB"),
    makeParam("Detail", "Detail", 0, 3, 0, "dB"),
    makeParam("BassPunch", "Punch", 0, 3, 0, "dB")}) {}

void MasterBus::reset()
{
    side_.reset();
    presence_ = {};
    focus_ = {};
    air_ = {};
    detail_ = {};
    bass_ = {};
    bassFast_ = bassSlow_ = bassMix_ = 0;
    envelope_ = fast_ = slow_ = detailMix_ = 0;
    reduction.store(0);
}

void MasterBus::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    if (isBypassed()) { reset(); return; }
    const float threshold = dsp::dbToGain(value(Threshold)), slope = 1.f / value(Ratio) - 1;
    const float attack = dsp::timeToCoef(value(Attack), rate_), release = dsp::timeToCoef(value(Release), rate_);
    const float width = value(Width) * .01f, hz = value(MonoHz);
    const auto hp = SvfCoeffs::fromBiquad(BiquadCoeffs::make(Type::HighPass, rate_, hz, .707, 0));
    if (hz < 10) side_.reset();
    // MAS-6. Keep a neutral instance (including old projects) sample-identical.
    // The shelf residual is also a stereo-linked detector for sustained treble.
    const float presence = value(Presence), air = value(Air), detail = value(Detail);
    const bool bodyOn = std::abs(presence) > 1.e-5f;
    const bool airOn = std::abs(air) > 1.e-5f && rate_ > 2.1 * airHz;
    const bool detailOn = detail > 1.e-5f && rate_ > 2.1 * airHz;
    const auto shelf = [this](float frequency, float db) {
        return SvfCoeffs::fromBiquad(BiquadCoeffs::make(Type::HighShelf, rate_, frequency, .707, db));
    };
    const auto bodyFilter = shelf(presenceHz, presence), focusFilter = shelf(focusHz, presence);
    const auto airFilter = shelf(airHz, air);
    const auto detailFilter = shelf(airHz, 3);
    const float depth = (dsp::dbToGain(detail) - 1.f) / (dsp::dbToGain(3) - 1.f);
    const float fast = dsp::timeToCoef(1.2f, rate_), slow = dsp::timeToCoef(85, rate_);
    const float rise = dsp::timeToCoef(18, rate_), fall = dsp::timeToCoef(.6f, rate_);
    if (! bodyOn) { presence_ = {}; focus_ = {}; }
    if (! airOn) air_ = {};
    if (! detailOn) { detail_ = {}; fast_ = slow_ = detailMix_ = 0; }
    // MAS-8. Shape the low shelf residual only. Both channels follow the
    // same bass envelope, independently of the compressor and treble detector.
    const float punch = value(Punch);
    const bool punchOn = punch > 1.e-5f;
    const auto bassFilter = SvfCoeffs::fromBiquad(BiquadCoeffs::make(Type::LowShelf, rate_, 155, .707, 3));
    const float punchDepth = (dsp::dbToGain(punch) - 1.f) / (dsp::dbToGain(3) - 1.f);
    const float bassAttack = dsp::timeToCoef(6, rate_), bassRelease = dsp::timeToCoef(85, rate_);
    const float slew = dsp::timeToCoef(5, rate_);
    if (! punchOn) { bass_ = {}; bassFast_ = bassSlow_ = bassMix_ = 0; }
    auto* l = audio.getWritePointer(0);
    auto* r = audio.getWritePointer(1);
    float lowest = 1;
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        const float peak = std::max(std::abs(l[i]), std::abs(r[i]));
        envelope_ += (peak - envelope_) * (peak > envelope_ ? attack : release);
        const float gain = envelope_ > threshold ? std::pow(envelope_ / threshold, slope) : 1.f;
        lowest = std::min(lowest, gain);
        const float mid = .5f * (l[i] + r[i]), side = .5f * (l[i] - r[i]);
        const float image = width * (hz < 10 ? side : side_.process(hp, side));
        float left = gain * (mid + image), right = gain * (mid - image);
        if (bodyOn)
        {
            // Follow the linked pre-compressor envelope. In quieter breaks,
            // keep presence on the upper mids instead of lifting the entire
            // pad. Blend outputs to avoid jumping filter coefficients.
            const float body = std::clamp(1.5f * envelope_ / threshold - .35f, 0.f, 1.f);
            left = std::lerp(focus_[0].process(focusFilter, left), presence_[0].process(bodyFilter, left), body);
            right = std::lerp(focus_[1].process(focusFilter, right), presence_[1].process(bodyFilter, right), body);
        }
        if (airOn)
        {
            left = air_[0].process(airFilter, left);
            right = air_[1].process(airFilter, right);
        }
        if (detailOn)
        {
            const float dl = detail_[0].process(detailFilter, left) - left;
            const float dr = detail_[1].process(detailFilter, right) - right;
            const float level = std::max(std::abs(dl), std::abs(dr));
            fast_ += fast * (level - fast_);
            slow_ += slow * (level - slow_);
            // Back off on sharp attacks, and gate out noise between phrases.
            const float gate = std::clamp((slow_ - .0001f) * 2000.f, 0.f, 1.f);
            const float target = gate * std::clamp(1.6f - .65f * fast_ / (slow_ + 1.e-7f), 0.f, 1.f);
            detailMix_ += (target > detailMix_ ? rise : fall) * (target - detailMix_);
            left += dl * detailMix_ * depth;
            right += dr * detailMix_ * depth;
        }
        if (punchOn)
        {
            const float dl = bass_[0].process(bassFilter, left) - left;
            const float dr = bass_[1].process(bassFilter, right) - right;
            const float power = dl * dl + dr * dr;
            bassFast_ += bassAttack * (power - bassFast_);
            bassSlow_ += bassRelease * (power - bassSlow_);
            // A stationary note tends to unity. Separate the front of each
            // note from the decay, fading to neutral on quiet material.
            const float motion = (bassFast_ - bassSlow_) / (bassFast_ + bassSlow_ + .00001f);
            // Keep the falling edge gentler so the next offbeat note is
            // audible even when it starts during a long kick decay.
            const float target = std::clamp(motion > 0 ? 1.8f * motion : motion, -.85f, 1.f);
            bassMix_ += slew * (target - bassMix_);
            left += dl * bassMix_ * punchDepth;
            right += dr * bassMix_ * punchDepth;
        }
        l[i] = left;
        r[i] = right;
    }
    reduction.store(-dsp::gainToDb(lowest), std::memory_order_relaxed);
}

MasterInterpolator::MasterInterpolator()
{
    for (int p = 0; p < 4; ++p)
    {
        double sum = 0;
        for (int k = 0; k < taps; ++k)
        {
            const double x = k - delay + p * .25;
            const double sinc = std::abs(x) < 1.e-9 ? 1 : std::sin(M_PI * x) / (M_PI * x);
            const double w = std::abs(x) < delay ? .5 + .5 * std::cos(M_PI * x / delay) : 0;
            kernel_[p][k] = (float) (sinc * w);
            sum += sinc * w;
        }
        for (auto& tap : kernel_[p]) tap /= (float) sum;
    }
}

MasterInterpolator::Phases MasterInterpolator::interpolate(float sample)
{
    history_[(size_t) pos_] = sample;
    Phases result{};
    for (int k = 0; k < taps; ++k)
        for (size_t p = 0; p < 4; ++p)
            result[p] += history_[(size_t) ((pos_ + taps - k) % taps)] * kernel_[p][k];
    pos_ = (pos_ + 1) % taps;
    return result;
}

float MasterInterpolator::decimate(const Phases& samples)
{
    down_[(size_t) downPos_] = samples;
    float sum = 0;
    for (int k = 0; k < taps; ++k)
        for (size_t p = 0; p < 4; ++p)
            sum += down_[(size_t) ((downPos_ + taps - k) % taps)][p] * kernel_[p][taps - 1 - k];
    downPos_ = (downPos_ + 1) % taps;
    return sum * .25f;
}

MasterClipper::MasterClipper() : NativeDevice({
    makeParam("Drive", "Drive", -12, 24, 0, "dB"),
    makeParam("Ceiling", "Ceiling", -18, 0, 0, "dB"),
    makeParam("Knee", "Knee", 0, 100, 0, "pct"),
    makeParam("Curve", "Curve", 0, 1, 0, "", false, {"Round", "Tanh"}),
    makeParam("Mix", "Mix", 0, 100, 100, "pct"),
    makeParam("Trim", "Trim", -18, 0, 0, "dB")}) {}

void MasterClipper::reset()
{
    position_ = 0;
    for (auto& f : fir_) f.clear();
    for (auto& channel : dry_) std::fill_n(channel, latencySamples(), 0.f);
    reduction.store(0);
}

void MasterClipper::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    const float drive = dsp::dbToGain(value(Drive)), ceiling = dsp::dbToGain(value(Ceiling));
    const float knee = value(Knee) * .01f * ceiling;
    const bool saturate = value(Curve) > .5f;
    const float mix = value(Mix) * .01f, trim = dsp::dbToGain(value(Trim));
    const bool bypass = isBypassed();
    float minRatio = 1;
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& x = audio.getWritePointer(ch)[i];
            auto phases = fir_[ch].interpolate(x * drive);
            // Filter only the nonlinear residual. Small signals keep the dry response up to Nyquist.
            for (auto& sample : phases)
            {
                const float a = std::abs(sample);
                const float y = clipMagnitude(a, ceiling, knee, saturate);
                if (a > 0) minRatio = std::min(minRatio, y / a);
                sample = std::copysign(y, sample) - sample;
            }
            const float filtered = fir_[ch].decimate(phases);
            const float dry = std::exchange(dry_[ch][position_], x);
            x = bypass ? dry : trim * std::lerp(dry, std::clamp(dry * drive + filtered, -ceiling, ceiling), mix);
        }
        position_ = (position_ + 1) % latencySamples();
    }
    reduction.store(bypass ? 0 : -dsp::gainToDb(minRatio), std::memory_order_relaxed);
}

MasterLimiter::MasterLimiter() : NativeDevice({
    makeParam("Drive", "Drive", -12, 24, 0, "dB"),
    makeParam("Ceiling", "Ceiling", -12, 0, -1, "dB"),
    makeParam("Release", "Release", 10, 1000, 120, "ms"),
    makeParam("Adaptive", "Auto", 0, 1, 1, "", true),
    makeParam("Lookahead", "Look", .25f, 5, 5, "ms"),
    makeParam("TruePeak", "True peak", 0, 1, 1, "", true)}) {}

void MasterLimiter::prepare(double rate, int)
{
    rate_ = rate;
    look_ = std::max(1, (int) std::round(.005 * rate));
    delay_.resize((size_t) latencySamples());
    average_.resize((size_t) look_);
    queue_.resize((size_t) look_ + 4);
    reset();
}

void MasterLimiter::reset()
{
    for (auto& f : fir_) f.clear();
    for (auto& frame : delay_) frame = {};
    std::fill(average_.begin(), average_.end(), 1.f);
    pos_ = head_ = tail_ = smoothPos_ = 0;
    sum_ = window_ = look_;
    time_ = 0;
    gain_ = 1;
    reduction.store(0);
    sustained_ = 0;
    active_ = deep_ = consecutive_ = longest_ = 0;
}

void MasterLimiter::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    const float drive = dsp::dbToGain(value(Drive)), ceiling = dsp::dbToGain(value(Ceiling));
    const bool adaptive = value(Adaptive) > .5f, bypass = isBypassed();
    const float release = dsp::timeToCoef(value(Release), rate_);
    const float detect = dsp::timeToCoef(45, rate_);
    const float recover = dsp::timeToCoef(180, rate_);
    const float transient = dsp::timeToCoef(std::max(18.f, value(Release) * .22f), rate_);
    const int size = (int) queue_.size();
    const bool truePeak = value(TruePeak) >= .5f;
    const int window = std::clamp((int) std::lround(rate_ * .001 * value(Lookahead)), 1, look_);
    // Use the oldest part of the fixed 5 ms history for shorter attacks. No change
    // to host latency, and even the shortest window still reaches the peak on time.
    if (window != window_)
    {
        window_ = window;
        sum_ = 0;
        for (int j = 0; j < window_; ++j) sum_ += average_[(size_t) ((smoothPos_ + j) % look_)];
    }
    float lowest = 1;
    for (int i = 0; i < audio.getNumSamples(); ++i, ++time_)
    {
        float peak = 0;
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto phases = fir_[ch].interpolate(audio.getSample(ch, i) * drive);
            for (int j = 0; j < (truePeak ? 4 : 1); ++j) peak = std::max(peak, std::abs(phases[(size_t) j]));
        }
        // Monotone queue of stereo-linked gain requests. Every tick contributing to
        // the box-smoothed gain at a peak already includes that peak in its window.
        const float request = peak > ceiling ? ceiling / peak : 1.f;
        if (head_ != tail_ && queue_[(size_t) head_].expiry < time_) head_ = (head_ + 1) % size;
        while (tail_ != head_ && queue_[(size_t) ((tail_ + size - 1) % size)].gain >= request)
            tail_ = (tail_ + size - 1) % size;
        queue_[(size_t) tail_] = {request, time_ + (uint64_t) look_ + 1};
        tail_ = (tail_ + 1) % size;
        const float target = queue_[(size_t) head_].gain;
        const float next = window_ == look_ ? target : average_[(size_t) ((smoothPos_ + window_) % look_)];
        sum_ += (double) next - std::exchange(average_[(size_t) smoothPos_], target);
        smoothPos_ = (smoothPos_ + 1) % look_;
        const float smooth = (float) (sum_ / window_);
        // Brief drum transients recover quickly, sustained bass uses the slower release.
        const float depth = 1.f - smooth;
        sustained_ += (depth - sustained_) * (depth > sustained_ ? detect : recover);
        const float weight = std::clamp(sustained_ / std::max(.04f, 1.f - gain_), 0.f, 1.f);
        const float speed = adaptive ? std::lerp(transient, release, weight) : release;
        gain_ = std::min(smooth, gain_ + (smooth - gain_) * speed);
        // Count samples, not callbacks. Long quiet breaks must not dilute
        // the fraction of active limiting spent above 6 dB of reduction.
        if (! bypass && gain_ < .944061f) ++active_; // 0.5 dB
        if (! bypass && gain_ < .501187f)
        {
            ++deep_;
            longest_ = std::max(longest_, ++consecutive_);
        }
        else consecutive_ = 0;
        lowest = std::min(lowest, gain_);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& x = audio.getWritePointer(ch)[i];
            const float dry = std::exchange(delay_[(size_t) pos_][(size_t) ch], x);
            x = bypass ? dry : std::clamp(dry * drive * gain_, -ceiling, ceiling);
        }
        pos_ = (pos_ + 1) % latencySamples();
    }
    reduction.store(bypass ? 0 : -dsp::gainToDb(lowest), std::memory_order_relaxed);
}
} // namespace sonora::devices
