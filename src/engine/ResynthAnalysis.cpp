#include "engine/ResynthAnalysis.h"
#include "dsp/ResynthNoise.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

namespace sonora::engine
{
namespace
{
constexpr double tau = 2 * std::numbers::pi, pitchRate = 8000;
constexpr int pitchHop = 80, pitchWindow = 768, maxLag = 320, pitchPadding = (pitchWindow + maxLag) / 2;
struct Point { double time = 0, hz = 0; float confidence = 0, rms = 0; };
float midiPitch(double hz) { return (float) (69 + 12 * std::log2(hz / 440)); }
double frequency(float pitch) { return 440 * std::exp2((pitch - 69.0) / 12); }

using Complex = std::complex<double>;

Point detect(const float* center, int frame)
{
    Point point;
    point.time = frame / pitchRate;
    double energy = 0;
    for (int i = -40; i < 40; ++i) energy += center[i] * center[i];
    point.rms = (float) std::sqrt(energy / 80);
    if (point.rms < 0.00005f) return point;

    std::array<double, maxLag + 1> difference{};
    difference[0] = 1;
    double cumulative = 0;
    int best = 0, minimum = 8;
    for (int lag = 1; lag <= maxLag; ++lag)
    {
        const auto* left = center - pitchWindow / 2 - lag / 2;
        const auto* right = left + lag;
        double sum = 0;
        for (int i = 0; i < pitchWindow; ++i)
        {
            const double delta = left[i] - right[i];
            sum += delta * delta;
        }
        cumulative += sum;
        difference[(size_t) lag] = cumulative > 1e-15 ? sum * lag / cumulative : 1;
        if (lag >= 8 && difference[(size_t) lag] < difference[(size_t) minimum]) minimum = lag;
        const int candidate = lag - 1;
        if (candidate >= 8 && difference[(size_t) candidate] < 0.18
            && difference[(size_t) candidate] <= difference[(size_t) candidate - 1]
            && difference[(size_t) candidate] < difference[(size_t) lag])
        {
            best = candidate;
            break;
        }
    }
    if (best == 0) best = minimum;
    if (best >= maxLag || difference[(size_t) best] > 0.35) return point;
    const double a = difference[(size_t) best - 1], b = difference[(size_t) best], c = difference[(size_t) best + 1];
    const double denominator = a - 2 * b + c;
    const double refined = best + (std::abs(denominator) > 1e-12 ? std::clamp(0.5 * (a - c) / denominator, -0.5, 0.5) : 0);
    point.hz = pitchRate / refined;
    point.confidence = (float) std::clamp(1 - b, 0.0, 1.0);
    return point;
}

// The wide signal keeps upper-register solo instruments working. A separate steep low-pass
// gives the bass track a chance even when a louder part dominates the full-band periodicity.
void filterPitchBass(std::vector<float>& mono, double cutoff)
{
    const int count = (int) mono.size();
    const double k = std::tan(std::numbers::pi * cutoff / pitchRate);
    for (double q : {0.5411961, 1.3065630}) // fourth-order Butterworth
    {
        const double norm = 1 / (1 + k / q + k * k), b = k * k * norm;
        const double a1 = 2 * (k * k - 1) * norm, a2 = (1 - k / q + k * k) * norm;
        // Zero-phase filtering avoids moving the bass attack relative to the reference.
        for (bool reverse : {false, true})
        {
            double z1 = 0, z2 = 0;
            for (int i = 0; i < count; ++i)
            {
                auto& sample = mono[(size_t) (reverse ? count - 1 - i : i)];
                const double filtered = b * sample + z1;
                z1 = 2 * b * sample - a1 * filtered + z2;
                z2 = b * sample - a2 * filtered;
                sample = (float) filtered;
            }
        }
    }
}

struct PitchTrack
{
    std::vector<Point> points;
    double score = 0;
    float gate = 0;
    double maxHz = 1000;

    bool inRange(const Point& point) const { return point.hz >= 25 && point.hz <= maxHz; }

    bool voiced(size_t i) const
    {
        const auto& point = points[i];
        return inRange(point) && point.confidence >= 0.65f && point.rms > gate;
    }

    void scoreTrack(float audibilityFloor)
    {
        float maximum = 0;
        for (const auto& point : points)
            if (inRange(point)) maximum = std::max(maximum, point.rms);
        gate = std::max({0.00005f, audibilityFloor, maximum * (maxHz < 1000 ? 0.06f : 0.025f)});
        size_t stable = 0;
        for (size_t i = 0; i < points.size(); ++i)
        {
            if (! voiced(i)) { stable = 0; continue; }
            // A sustained low pitch earns priority over brief low-frequency transients.
            if (i > 0 && points[i - 1].hz > 0 && std::abs(midiPitch(points[i].hz) - midiPitch(points[i - 1].hz)) > 1.2f)
                stable = 0;
            if (++stable >= 5)
                score += points[i].rms * points[i].confidence * points[i].confidence;
        }
    }
};

std::vector<float> pitchSignal(const float* source, int samples, double mean, double rate)
{
    // Padded for contiguous reads in the periodicity detector.
    const int count = (int) std::ceil(samples * pitchRate / rate);
    std::vector<float> mono((size_t) (count + 2 * pitchPadding));
    std::array<double, 4> filter{};
    const double alpha = 1 - std::exp(-tau * 2400 / rate);
    double previous = 0;
    int out = 0;
    for (int i = 0; i < samples; ++i)
    {
        double value = source[i] - mean;
        for (auto& state : filter) { state += alpha * (value - state); value = state; }
        while (out < count && (out * rate / pitchRate <= i || i == samples - 1))
        {
            const double mix = std::clamp(out * rate / pitchRate - (i - 1), 0.0, 1.0);
            mono[(size_t) (pitchPadding + out++)] = (float) std::lerp(previous, value, mix);
        }
        previous = value;
    }
    return mono;
}

// Band-limit before spectral decimation. Filtering the fit signal leaves the audition reference intact.
std::vector<float> fitSignal(const std::vector<float>& source, int stride)
{
    constexpr int half = 48;
    std::array<double, half * 2 + 1> kernel{};
    const double cutoff = 0.46 / stride;
    double gain = 0;
    for (int i = -half; i <= half; ++i)
    {
        const double sinc = i == 0 ? 2 * cutoff : std::sin(tau * cutoff * i) / (std::numbers::pi * i);
        const double window = 0.42 + 0.5 * std::cos(std::numbers::pi * i / half) + 0.08 * std::cos(tau * i / half);
        gain += kernel[(size_t) (i + half)] = sinc * window;
    }
    const int size = (int) source.size();
    std::vector<float> decimated((size_t) ((size + stride - 1) / stride));
    for (size_t i = 0; i < decimated.size(); ++i)
    {
        const int center = (int) i * stride;
        double sum = 0;
        for (int j = std::max(-half, -center); j <= std::min(half, size - 1 - center); ++j)
            sum += kernel[(size_t) (j + half)] * source[(size_t) (center + j)];
        decimated[i] = (float) (sum / gain);
    }
    return decimated;
}

struct HarmonicFit
{
    Complex center{}, below{}, above{};
};

// Reject energy whose centre of gravity is between harmonics, and incoherent noise that
// puts comparable power in all three bins. Compensate for the truncated Hann at note edges.
double retainedGain(const HarmonicFit& fit, double leakage, double support)
{
    const double magnitude = std::abs(fit.center);
    if (magnitude < 1e-12) return 0;
    const double floor = std::max(0.0, std::sqrt((std::norm(fit.below) + std::norm(fit.above)) * 0.5) - leakage * magnitude);
    const double ratio = floor / magnitude;
    const double power = std::clamp(1 - 3.4 * ratio * ratio, 0.0, 1.0);
    return std::lerp(1.0, std::sqrt(power), support);
}

void suppressDriftingPartials(model::ResynthNote& note)
{
    // A close but unrelated tone rotates in the note's phase frame over its duration.
    // Estimate drift from the interior frames, and leave the lowest two partials to the local fit.
    // Short notes have too few frames to distinguish slow beating from a harmonic.
    if (note.end - note.start < 0.20f) return;
    for (size_t h = 2; h < note.frames.front().cosine.size(); ++h)
    {
        Complex sum{};
        double magnitude = 0;
        for (size_t i = 1; i + 1 < note.frames.size(); ++i)
        {
            const auto& frame = note.frames[i];
            const Complex coefficient{frame.cosine[h], frame.sine[h]};
            sum += coefficient;
            magnitude += std::abs(coefficient);
        }
        if (magnitude < 1e-9) continue;
        const double stable = std::abs(sum) / magnitude;
        const float gain = (float) std::clamp((stable - 0.36) / 0.32, 0.0, 1.0);
        for (auto& frame : note.frames)
        {
            frame.cosine[h] *= gain;
            frame.sine[h] *= gain;
        }
    }
}
}

ResynthAnalysisResult analyzeResynth(const juce::AudioBuffer<float>& audio, double rate, const std::string& name,
                                    const std::atomic<bool>& cancel, std::atomic<float>& progress, ResynthFocus focus)
{
    ResynthAnalysisResult result; progress.store(0);
    const auto cancelled = [&] { if (! cancel.load()) return false; result.cancelled = true; result.error = "Resynth analysis cancelled"; return true; };
    if (cancelled()) return result;
    if (! std::isfinite(rate) || rate < 8000 || rate > 96000 || audio.getNumChannels() < 1 || audio.getNumChannels() > 2
        || audio.getNumSamples() < (int) (rate * 0.08) || audio.getNumSamples() > rate * model::ResynthModel::maxSeconds)
    { result.error = "Resynth needs 0.08–30 seconds of mono/stereo audio at 8–96 kHz"; return result; }
    auto model = std::make_shared<model::ResynthModel>(); model->sampleRate = rate;
    model->name = juce::String::fromUTF8(name.c_str()).substring(0, 256).toStdString();
    const int samples = audio.getNumSamples(), count = (int) std::ceil(samples * pitchRate / rate);
    std::array<double, 2> means{}, energy{};
    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    {
        const float* source = audio.getReadPointer(channel);
        for (int i = 0; i < samples; ++i)
        {
            const float sample = source[i];
            if (! std::isfinite(sample) || std::abs(sample) > 16)
            {
                result.error = "Resynth source contains invalid or excessive sample values";
                return result;
            }
            means[(size_t) channel] += sample;
            energy[(size_t) channel] += sample * sample;
        }
        means[(size_t) channel] /= samples;
    }
    if (*std::max_element(energy.begin(), energy.end()) < samples * 1e-10)
    {
        result.error = "No audible signal to analyze";
        return result;
    }

    std::array<std::vector<float>, 2> signals;
    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
        signals[(size_t) channel] = pitchSignal(audio.getReadPointer(channel), samples, means[(size_t) channel], rate);
    // Search sub/bass first, then wider ranges only if no sustained, audible candidate exists.
    // A pad that continues above the winning range cannot turn into notes during gaps in the bass.
    struct Focus { double cutoff, maxHz; float progressStart, progressSpan; };
    constexpr Focus pitchBands[] = {{130, 165, 0.0f, 0.17f}, {240, 260, 0.17f, 0.10f}, {0, 1000, 0.27f, 0.08f}};
    const float audibilityFloor = (float) (0.04 * std::sqrt(*std::max_element(energy.begin(), energy.end()) / samples));
    PitchTrack track;
    for (const auto& band : pitchBands)
    {
        if (focus == ResynthFocus::FullRange && band.cutoff > 0) continue;
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
        {
            auto mono = signals[(size_t) channel];
            if (band.cutoff > 0) filterPitchBass(mono, band.cutoff);
            PitchTrack candidate;
            candidate.maxHz = band.maxHz;
            for (int center = 0; center < count; center += pitchHop)
            {
                if (cancelled()) return result;
                candidate.points.push_back(detect(mono.data() + pitchPadding + center, center));
                const float done = ((float) channel + (float) center / (float) count) / (float) audio.getNumChannels();
                progress.store(band.progressStart + band.progressSpan * done);
            }
            candidate.scoreTrack(band.cutoff > 0 ? audibilityFloor : 0);
            if (candidate.score > track.score)
            {
                track = std::move(candidate);
                model->analysisChannel = channel;
            }
        }
        if (track.score > 0) break;
    }
    if (track.points.empty())
    {
        result.error = "No stable pitched notes found. Try a clip with a clear bass or melody";
        return result;
    }
    model->source.assign(audio.getReadPointer(model->analysisChannel), audio.getReadPointer(model->analysisChannel) + samples);
    model->sourceFrames = samples;
    for (auto& sample : model->source) sample -= (float) means[(size_t) model->analysisChannel];
    auto& points = track.points;
    const float gate = track.gate;
    const auto voiced = [&](size_t i) { return track.voiced(i); };
    // Bridge brief unvoiced transitions; do not invent a pitch for long silence/noise.
    for (size_t i = 1; i + 2 < points.size(); ++i)
        if (! voiced(i) && voiced(i - 1) && voiced(i + 1) && points[i].rms > gate)
        { points[i].hz = std::sqrt(points[i - 1].hz * points[i + 1].hz); points[i].confidence = 0.66f; }
    size_t begin = points.size(), lastVoiced = 0;
    const auto close = [&](size_t end) {
        if (begin >= points.size() || end <= begin + 5) return;
        model::ResynthNote note;
        note.start = std::max(model->notes.empty() ? 0.0f : model->notes.back().end,
                              (float) std::max(0.0, points[begin].time - 0.005));
        note.end = (float) (end < points.size() ? points[end].time : model->duration());
        std::vector<float> pitches;
        double confidence = 0;
        for (size_t i = begin; i < end && i < points.size(); ++i) if (voiced(i))
        { pitches.push_back(midiPitch(points[i].hz)); confidence += points[i].confidence; }
        if (pitches.empty() || note.end - note.start < 0.06f) return;
        std::sort(pitches.begin(), pitches.end()); note.root = pitches[pitches.size() / 2];
        note.confidence = (float) (confidence / (double) pitches.size()); note.sustain = (note.end - note.start) * 0.75f;
        model->notes.push_back(std::move(note));
    };
    for (size_t i = 0; i < points.size(); ++i)
    {
        if (! voiced(i))
        {
            if (begin < points.size() && i > lastVoiced + 2) { close(lastVoiced + 1); begin = points.size(); }
            continue;
        }
        if (begin >= points.size()) begin = i;
        else if (i > begin + 8 && i + 3 < points.size())
        {
            bool pitchStep = voiced(i - 3) && points[i].confidence > 0.78f && points[i - 3].confidence > 0.78f
                && std::abs(midiPitch(points[i].hz) - midiPitch(points[i - 3].hz)) > 0.8f
                && voiced(i + 2) && std::abs(midiPitch(points[i + 2].hz) - midiPitch(points[i].hz)) < 0.3f;
            for (size_t j = i; j < i + 6; ++j)
                if (j >= points.size() || ! voiced(j) || std::abs(midiPitch(points[j].hz) - midiPitch(points[i].hz)) > 0.3f) pitchStep = false;
            if (pitchStep) { close(i); begin = i; }
        }
        lastVoiced = i;
    }
    if (begin < points.size()) close(lastVoiced + 1);
    if (model->notes.empty()) { result.error = "No stable pitched notes found. Try a clip with a clear bass or melody"; return result; }
    if (model->notes.size() > model::ResynthModel::maxNotes)
    {
        // Suggest the cut between the last note that fits and the next one, so no kept note is truncated.
        const auto& last = model->notes[(size_t) model::ResynthModel::maxNotes - 1];
        result.fitSeconds = (last.end + model->notes[(size_t) model::ResynthModel::maxNotes].start) * 0.5;
        result.error = "Found " + std::to_string(model->notes.size()) + " notes; one Resynth instrument holds up to "
            + std::to_string(model::ResynthModel::maxNotes) + ". Select a shorter phrase";
        return result;
    }
    // Smooth small tracking fluctuations before accumulating phase, without smoothing across note changes.
    auto pitch = points;
    for (size_t i = 0; i < points.size(); ++i)
    {
        if (! voiced(i)) continue;
        double sum = points[i].hz, weight = 1;
        for (int j : {-2, -1, 1, 2})
        {
            const auto neighbor = (size_t) std::clamp((int) i + j, 0, (int) points.size() - 1);
            if (! voiced(neighbor) || std::abs(midiPitch(points[neighbor].hz) - midiPitch(points[i].hz)) > 0.6f) continue;
            const double w = std::abs(j) == 1 ? 0.65 : 0.35;
            sum += points[neighbor].hz * w;
            weight += w;
        }
        pitch[i].hz = sum / weight;
    }
    const int stride = std::max(1, (int) (rate / 24000));
    const auto decimated = stride > 1 ? fitSignal(model->source, stride) : std::vector<float>{};
    const auto& signal = stride > 1 ? decimated : model->source;
    const double fitRate = rate / stride;
    const auto noiseAlpha = dsp::resynthNoiseAlpha(fitRate);
    const double duration = model->duration();
    const double frameStep = std::max(0.012, duration / 1200);
    // Keep complex harmonic coefficients aligned to one continuous phase per note.
    for (size_t n = 0; n < model->notes.size(); ++n)
    {
        auto& note = model->notes[n]; const double length = note.end - note.start;
        const int frames = std::clamp((int) std::ceil(length / frameStep) + 1, 3, 96);
        note.frames.resize((size_t) frames);
        const int first = (int) std::lround(note.start * fitRate), last = std::min((int) signal.size(), (int) std::lround(note.end * fitRate));
        std::vector<Complex> oscillator((size_t) (last - first));
        const double root = frequency(note.root);
        double cycles = 0;
        for (int i = first; i < last; ++i)
        {
            const double point = (double) i / fitRate * pitchRate / pitchHop;
            const size_t a = std::min((size_t) point, points.size() - 1), b = std::min(a + 1, points.size() - 1);
            const auto hzAt = [&](size_t index) {
                return voiced(index) && std::abs(midiPitch(pitch[index].hz) - note.root) < 8 ? pitch[index].hz : root;
            };
            oscillator[(size_t) (i - first)] = std::polar(1.0, tau * std::remainder(cycles, 1.0));
            cycles += std::lerp(hzAt(a), hzAt(b), std::clamp(point - (double) a, 0.0, 1.0)) / fitRate;
        }
        struct Window
        {
            int center = 0, radius = 0, harmonics = 0;
            double validWeight = 0;
            std::array<double, 4> bandEnergy{};
        };
        std::vector<Window> windows((size_t) frames);
        for (int f = 0; f < frames; ++f)
        {
            if (cancelled()) return result;
            auto& frame = note.frames[(size_t) f];
            frame.time = (float) (length * f / (frames - 1));
            const double time = note.start + frame.time;
            const size_t point = std::min((size_t) std::lround(time * pitchRate / pitchHop), points.size() - 1);
            const double hz = voiced(point) && std::abs(midiPitch(pitch[point].hz) - note.root) < 8 ? pitch[point].hz : root;
            frame.pitch = midiPitch(hz);
            frame.confidence = points[point].confidence;
            auto& window = windows[(size_t) f];
            const int center = window.center = (int) std::lround(time * fitRate);
            const int radius = window.radius = std::clamp((int) std::lround(4.0 * fitRate / hz), (int) (0.028 * fitRate), (int) (0.10 * fitRate));
            const int harmonics = window.harmonics = std::min(model::ResynthFrame::harmonics, (int) (fitRate * 0.42 / hz));
            const int start = std::max(first, center - radius), end = std::min(last, center + radius + 1);
            const double probe = tau * std::min(0.44 * hz, 1.55 * fitRate / radius) / fitRate;
            std::array<HarmonicFit, model::ResynthFrame::harmonics> fit{};
            auto& validWeight = window.validWeight;
            Complex windowProbe{};
            auto& bandEnergy = window.bandEnergy;
            std::array<float, 3> bandFilter{};
            for (int i = start; i < end; ++i)
            {
                const double w = 0.5 + 0.5 * std::cos(std::numbers::pi * (i - center) / radius);
                validWeight += w;
                const float sample = signal[(size_t) i];
                const auto bands = dsp::resynthNoiseBands(sample, bandFilter, noiseAlpha);
                for (size_t band = 0; band < bands.size(); ++band) bandEnergy[band] += w * bands[band] * bands[band];
                const Complex shift = std::polar(1.0, probe * (i - center));
                windowProbe += w * shift;
                const Complex base = oscillator[(size_t) (i - first)];
                Complex partial = (w * sample) * base;
                for (int h = 0; h < harmonics; ++h)
                {
                    auto& bins = fit[(size_t) h];
                    bins.center += partial;
                    bins.below += partial * std::conj(shift);
                    bins.above += partial * shift;
                    partial *= base;
                }
            }
            const double weight = radius; // integral of the entire Hann window, including the note's fade at its edges
            const double leakage = std::abs(windowProbe) / std::max(1.0, validWeight);
            const double support = std::clamp((validWeight / weight - 0.48) * 4, 0.0, 1.0);
            for (int h = 0; h < harmonics; ++h)
            {
                const auto& bins = fit[(size_t) h];
                const double gain = (h == 0 ? 1.0 : retainedGain(bins, leakage, support)) * 2 / weight;
                frame.cosine[(size_t) h] = (float) (bins.center.real() * gain);
                frame.sine[(size_t) h] = (float) (bins.center.imag() * gain);
            }
        }
        if (track.maxHz < 1000) suppressDriftingPartials(note);
        // Measure residual energy against the final fitted waveform, after rejecting interference.
        for (size_t f = 0; f < windows.size(); ++f)
        {
            if (cancelled()) return result;
            const auto& window = windows[f];
            auto& frame = note.frames[f];
            const int center = window.center, radius = window.radius;
            const int start = std::max(first, center - radius), end = std::min(last, center + radius + 1);
            std::array<double, 4> residualEnergy{};
            std::array<float, 3> bandFilter{};
            const double normalization = radius / std::max(1.0, window.validWeight);
            for (int i = start; i < end; ++i)
            {
                const Complex base = oscillator[(size_t) (i - first)];
                Complex partial = base;
                double tonal = 0;
                for (int h = 0; h < window.harmonics; ++h)
                {
                    tonal += frame.cosine[(size_t) h] * partial.real() + frame.sine[(size_t) h] * partial.imag();
                    partial *= base;
                }
                const auto bands = dsp::resynthNoiseBands((float) (signal[(size_t) i] - tonal * normalization), bandFilter, noiseAlpha);
                const double w = 0.5 + 0.5 * std::cos(std::numbers::pi * (i - center) / radius);
                for (size_t band = 0; band < bands.size(); ++band) residualEnergy[band] += w * bands[band] * bands[band];
            }
            for (size_t band = 0; band < frame.noise.size(); ++band)
                frame.noise[band] = (float) std::sqrt(std::max(0.0, std::min(window.bandEnergy[band], residualEnergy[band]) / radius));
        }
        progress.store(0.35f + 0.65f * (float) (n + 1) / (float) model->notes.size());
    }
    if (! model::validateResynth(*model, result.error)) return result;
    result.model = std::move(model); progress.store(1); return result;
}

std::vector<model::MidiNote> resynthPhrase(const model::ResynthModel& model, double beatsPerSecond)
{
    std::vector<model::MidiNote> notes;
    if (! std::isfinite(beatsPerSecond) || beatsPerSecond <= 0) return notes;
    for (const auto& region : model.notes)
    {
        model::MidiNote note;
        note.pitch = std::clamp((int) std::lround(region.root), 0, 127); note.start = region.start * beatsPerSecond;
        note.duration = (region.end - region.start) * beatsPerSecond; note.velocity = 127;
        notes.push_back(note);
    }
    return notes;
}
} // namespace sonora::engine
