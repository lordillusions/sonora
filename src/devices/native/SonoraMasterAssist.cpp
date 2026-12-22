#include "devices/native/SonoraMasterAssist.h"

#include "dsp/Fft.h"
#include "dsp/Loudness.h"

#include <cmath>
#include <complex>

namespace sonora::devices
{
namespace
{
using M = SonoraMaster;

// Rounded from what the reference's assistant aims at for the same kinds of music; Psytrance and House are ours.
constexpr MasterAssistTarget kTargets[]{
    {"EDM", -8.f, {.50f, .35f, .75f, .90f}, {1.75f, 1.45f, 1.30f}, 2.f, .5f, 4},
    {"Techno", -8.5f, {.35f, .50f, .40f, .50f}, {2.50f, 2.30f, 2.80f}, 2.5f, -1.f, 4},
    {"Psytrance", -8.f, {.45f, .40f, .60f, .75f}, {2.00f, 1.70f, 1.60f}, 2.f, 0.f, 4},
    {"House", -9.f, {.55f, .40f, .60f, .75f}, {2.00f, 1.80f, 1.70f}, 1.5f, .5f, 4},
    {"Pop", -9.f, {.65f, .35f, .50f, .65f}, {2.00f, 1.90f, 1.90f}, 1.f, 1.f, 4},
    {"Hip-Hop", -10.f, {.95f, .50f, .60f, .60f}, {2.60f, 3.10f, 3.10f}, 3.f, 0.f, 2},
    {"R&B / Soul", -10.f, {1.f, .50f, .70f, .80f}, {2.25f, 2.40f, 2.30f}, 2.f, .5f, 2},
    {"Rock", -9.f, {.65f, .30f, .30f, .65f}, {2.20f, 1.65f, 1.85f}, 0.f, 0.f, 0},
    {"Acoustic", -11.f, {.70f, .45f, .80f, 1.f}, {2.05f, 2.25f, 2.30f}, -.5f, .5f, 0},
    {"Jazz", -13.f, {.70f, .55f, .75f, .90f}, {2.10f, 1.80f, 1.30f}, 0.f, 0.f, 0},
    {"Orchestral", -12.f, {.65f, .40f, .45f, .90f}, {1.25f, 1.35f, 1.35f}, -1.f, 0.f, 0},
};

constexpr float kSplits[]{120.f, 2000.f, 10000.f};
constexpr float kEqLimit = 1.8f;

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static Biquad pass(bool high, double hz, double q, double rate)
    {
        const double w = 2 * M_PI * std::min(hz, .45 * rate) / rate, c = std::cos(w), alpha = std::sin(w) / (2 * q), a0 = 1 + alpha;
        Biquad f;
        f.b1 = (high ? -(1 + c) : 1 - c) / a0;
        f.b0 = f.b2 = (high ? 1 + c : 1 - c) * .5 / a0;
        f.a1 = -2 * c / a0;
        f.a2 = (1 - alpha) / a0;
        return f;
    }
    double run(double x)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// One of the four bands: fourth-order Butterworth edges.
struct BandFilter
{
    Biquad stage[4];
    int count = 0;
    BandFilter(int band, double rate)
    {
        constexpr double q[]{.54119610, 1.30656296};
        if (band > 0) for (const double x : q) stage[count++] = Biquad::pass(true, kSplits[band - 1], x, rate);
        if (band < 3) for (const double x : q) stage[count++] = Biquad::pass(false, kSplits[band], x, rate);
    }
    double run(double x)
    {
        for (int i = 0; i < count; ++i) x = stage[i].run(x);
        return x;
    }
};

struct BandMeasure
{
    float crest = 0;     // dB between the loudest 5 ms (99th percentile) and the mean power of the mid signal
    float image = 0;     // mid / side amplitude ratio
};

BandMeasure measureBand(const float* l, const float* r, int frames, double rate, int band)
{
    BandFilter mid(band, rate), side(band, rate);
    const int block = std::max(1, (int) (rate * .005));
    std::vector<float> powers;
    powers.reserve((size_t) (frames / block + 1));
    double sumMid = 0, sumSide = 0, acc = 0;
    int fill = 0;
    for (int i = 0; i < frames; ++i)
    {
        const double m = mid.run(.5 * ((double) l[i] + r[i])), s = side.run(.5 * ((double) l[i] - r[i]));
        sumMid += m * m;
        sumSide += s * s;
        acc += m * m;
        if (++fill == block)
        {
            powers.push_back((float) (acc / block));
            acc = 0;
            fill = 0;
        }
    }
    BandMeasure out;
    out.image = (float) std::sqrt(sumMid / std::max(sumSide, 1.e-20));
    if (powers.size() < 8 || sumMid <= 0) return out;
    const auto at = powers.begin() + (std::ptrdiff_t) std::min(powers.size() - 1, (size_t) std::ceil(.99 * (double) (powers.size() - 1)));
    const double mean = sumMid / ((double) powers.size() * block);
    // The 99th percentile with the interpolation between its two neighbours.
    const double position = .99 * (double) (powers.size() - 1);
    const auto low = powers.begin() + (std::ptrdiff_t) std::floor(position);
    std::nth_element(powers.begin(), low, powers.end());
    const double a = *low;
    std::nth_element(powers.begin(), at, powers.end());
    const double b = *at, p99 = a + (b - a) * (position - std::floor(position));
    out.crest = (float) (10 * std::log10(std::max(p99, 1.e-20) / std::max(mean, 1.e-20)));
    return out;
}

// Impact: the mix's punch on the target's scale is a line of the crest per band; the amount follows target / mix,
// with the reference's gap around "no change" (it either softens by 18 % or more, or lifts by 7 % or more).
float impactAmount(int band, float crest, float target)
{
    constexpr float slope[]{.239f, .102f, .096f, .219f}, offset[]{-.804f, -.281f, -.213f, -1.690f};
    const float mix = std::max(.05f, slope[band] * crest + offset[band]), ratio = target / mix;
    return ratio >= 1 ? std::min(66.7f, 7 + 43 * (ratio - 1)) : std::max(-78.f, -18 - 80 * (1 - ratio));
}

// Third-octave levels of the mid signal in dB, 25 Hz .. 16 kHz.
constexpr int kThirds = 29;
float thirdHz(int i) { return 25.f * std::pow(2.f, (float) i / 3.f); }

std::array<float, kThirds> thirdOctaves(const float* l, const float* r, int frames, double rate)
{
    constexpr int order = 13, size = 1 << order;
    dsp::Fft fft(order);
    std::vector<std::complex<float>> data((size_t) size);
    std::vector<double> power((size_t) size / 2, 0.0);
    int windows = 0;
    for (int start = 0; start + size <= frames; start += size / 2, ++windows)
    {
        for (int i = 0; i < size; ++i)
        {
            const float w = .5f - .5f * std::cos(6.2831853f * (float) i / (float) size);
            data[(size_t) i] = {w * .5f * (l[start + i] + r[start + i]), 0.f};
        }
        fft.transform(data);
        for (int i = 0; i < size / 2; ++i) power[(size_t) i] += std::norm(data[(size_t) i]);
    }
    std::array<float, kThirds> out{};
    for (int b = 0; b < kThirds; ++b)
    {
        const double centre = thirdHz(b), from = centre / 1.122462, to = centre * 1.122462;
        double sum = 0;
        for (int i = std::max(1, (int) std::ceil(from * size / rate)); i < size / 2 && i * rate / size < to; ++i) sum += power[(size_t) i];
        out[(size_t) b] = (float) (10 * std::log10(sum / std::max(1, windows) + 1.e-20));
    }
    return out;
}

// Sonora's neutral tone in third-octave levels: level below 100 Hz, 1.6 dB per octave down to 8 kHz, 4 above.
float neutralTone(float hz, const MasterAssistTarget& t)
{
    float db = hz < 40 ? -12 * std::log2(40 / hz) : hz < 100 ? 0.f : hz < 8000 ? -1.6f * std::log2(hz / 100) : -1.6f * std::log2(80.f) - 4 * std::log2(hz / 8000);
    db += t.bass / (1 + (hz / 120) * (hz / 120));
    if (hz > 8000) db += t.air;
    return db;
}

std::vector<MasterAssistResult::Band> designEq(const std::array<float, kThirds>& mix, const MasterAssistTarget& t)
{
    std::array<float, kThirds> gap{};
    float mixMean = 0, toneMean = 0;
    int count = 0;
    for (int i = 0; i < kThirds; ++i)
        if (thirdHz(i) >= 200 && thirdHz(i) <= 4000)
        {
            mixMean += mix[(size_t) i];
            toneMean += neutralTone(thirdHz(i), t);
            ++count;
        }
    for (int i = 0; i < kThirds; ++i) gap[(size_t) i] = (neutralTone(thirdHz(i), t) - toneMean / (float) count) - (mix[(size_t) i] - mixMean / (float) count);
    const auto mean = [&](float from, float to) {
        float sum = 0;
        int n = 0;
        for (int i = 0; i < kThirds; ++i)
            if (thirdHz(i) >= from && thirdHz(i) <= to) { sum += gap[(size_t) i]; ++n; }
        return n > 0 ? sum / (float) n : 0.f;
    };
    // Half of the distance, never more than the limit: a nudge, like the reference's.
    const auto gain = [](float distance) { return std::clamp(.5f * distance, -kEqLimit, kEqLimit); };
    std::vector<MasterAssistResult::Band> bands;
    const float low = gain(mean(30, 100)), high = gain(mean(8000, 16000));
    if (std::abs(low) >= .25f) bands.push_back({120.f, low, 8.722f, 1});
    // Bells where the middle is furthest from the tone, an octave wide average, at least an octave and a half apart.
    float firstHz = 0;
    for (int pass = 0; pass < 2; ++pass)
    {
        float best = 0, bestHz = 0;
        for (int i = 0; i < kThirds; ++i)
        {
            const float hz = thirdHz(i);
            if (hz < 180 || hz > 6000) continue;
            if (firstHz > 0 && std::abs(std::log2(hz / firstHz)) < 1.5f) continue;
            const float value = mean(hz / 1.42f, hz * 1.42f);
            if (std::abs(value) > std::abs(best)) { best = value; bestHz = hz; }
        }
        if (bestHz <= 0 || std::abs(gain(best)) < (pass == 0 ? .25f : .5f)) break;
        bands.push_back({bestHz, gain(best), .5f, 0});
        firstHz = bestHz;
    }
    if (std::abs(high) >= .25f) bands.push_back({8000.f, high, 8.722f, 2});
    return bands;
}

struct Offline
{
    M device;
    void set(const std::string& id, float value)
    {
        const int index = device.find(id);
        if (index < 0) return;
        const auto& info = device.parameters()[(size_t) index];
        device.setParameter(index, std::clamp(value, info.minValue, info.maxValue));
    }
    // Runs the audio through the device and returns it aligned with the input.
    void render(const std::vector<float>& inL, const std::vector<float>& inR, double rate, std::vector<float>& outL, std::vector<float>& outR)
    {
        constexpr int block = 512;
        device.setBypassed(false);
        device.prepare(rate, block);
        const int frames = (int) inL.size(), latency = device.latencySamples();
        outL.assign((size_t) frames, 0.f);
        outR.assign((size_t) frames, 0.f);
        juce::AudioBuffer<float> buffer(2, block);
        juce::MidiBuffer midi;
        for (int at = 0; at < frames + latency; at += block)
        {
            for (int i = 0; i < block; ++i)
            {
                const int source = at + i;
                buffer.setSample(0, i, source < frames ? inL[(size_t) source] : 0.f);
                buffer.setSample(1, i, source < frames ? inR[(size_t) source] : 0.f);
            }
            device.process(buffer, midi);
            for (int i = 0; i < block; ++i)
                if (const int target = at + i - latency; target >= 0 && target < frames)
                {
                    outL[(size_t) target] = buffer.getSample(0, i);
                    outR[(size_t) target] = buffer.getSample(1, i);
                }
        }
    }
};

float loudnessOf(const std::vector<float>& l, const std::vector<float>& r, double rate)
{
    dsp::LoudnessMeter meter(rate);
    meter.process(l.data(), r.data(), (int) l.size());
    return meter.integrated();
}

void allOff(Offline& o)
{
    for (int i = 0; i < M::moduleCount; ++i) o.device.setParameter(o.device.enableIndex(i), 0.f);
}

void writeMaximizer(Offline& o, float gain)
{
    o.set("MaxOn", 1);
    o.set("MaxMode", 3);
    o.set("MaxStyle", 1);
    o.set("MaxCharacter", 2);
    o.set("MaxCeiling", -.1f);
    o.set("MaxTruePeak", 0);
    o.set("MaxSoftClip", 0);
    o.set("MaxLink", .5f);
    o.set("MaxUpward", 0);
    o.set("MaxGain", gain);
}
} // namespace

std::span<const MasterAssistTarget> masterAssistTargets() { return kTargets; }

std::string MasterAssistResult::summary() const
{
    if (! ok) return error;
    char text[160];
    std::snprintf(text, sizeof(text), "%s: %.1f to %.1f LUFS, gain %+.1f dB", target.c_str(), (double) inputLufs, (double) outputLufs, (double) gain);
    return text;
}

MasterAssistResult masterAssist(const float* left, const float* right, int frames, double rate, int targetIndex, float loudness)
{
    MasterAssistResult result;
    const auto& t = kTargets[(size_t) std::clamp(targetIndex, 0, (int) std::size(kTargets) - 1)];
    result.target = t.name;
    result.targetLufs = loudness <= 0 ? loudness : t.lufs;
    if (left == nullptr || right == nullptr || frames < (int) (rate * 3) || rate < 8000)
    {
        result.error = "the assistant needs at least three seconds of audio";
        return result;
    }
    const std::vector<float> inL(left, left + frames), inR(right, right + frames);
    result.inputLufs = loudnessOf(inL, inR, rate);
    if (result.inputLufs < -50)
    {
        result.error = "too quiet to analyse: play the loudest part of the song";
        return result;
    }

    Offline chain; // everything but the maximizer
    allOff(chain);
    chain.set("EqOn", 1);
    chain.set("EqMode", 0);
    result.eq = designEq(thirdOctaves(left, right, frames, rate), t);
    for (int i = 0; i < 8; ++i) chain.set("Eq" + std::to_string(i + 1) + "On", 0);
    constexpr int slots[]{1, 3, 5, 7}; // low shelf, bells, high shelf
    int bell = 0;
    for (const auto& band : result.eq)
    {
        const auto k = "Eq" + std::to_string(band.shape == 1 ? slots[0] : band.shape == 2 ? slots[3] : slots[1 + bell++]);
        chain.set(k + "On", 1);
        chain.set(k + "Shape", (float) band.shape);
        chain.set(k + "Hz", band.hz);
        chain.set(k + "Q", band.q);
        chain.set(k + "Gain", band.gain);
    }

    chain.set("ImpOn", 1);
    chain.set("ImgOn", 1);
    chain.set("ImgBands", 4);
    for (int i = 0; i < 3; ++i)
    {
        chain.set("ImpX" + std::to_string(i + 1), kSplits[i]);
        chain.set("ImgX" + std::to_string(i + 1), kSplits[i]);
    }
    chain.set("ImpEnvelope", 100);
    chain.set("ImpGlobal", .5f);
    chain.set("ImgAmount", .5f);
    chain.set("ImgStereoizer", 0);
    for (int band = 0; band < 4; ++band)
    {
        const auto measure = measureBand(left, right, frames, rate, band);
        result.impact[band] = impactAmount(band, measure.crest, t.punch[band]);
        result.width[band] = band == 0 ? 0.f : 100 * std::clamp(measure.image / t.image[band - 1] - 1, -1.f, 1.f);
        chain.set("ImpAmount" + std::to_string(band + 1), result.impact[band] * .01f);
        chain.set("ImgWidth" + std::to_string(band + 1), result.width[band] * .01f);
    }

    chain.set("ClarOn", 1);
    chain.set("ClarAmount", .25f);
    chain.set("StabOn", 1);
    chain.set("StabMode", 0);
    chain.set("StabTarget", (float) t.stabilizer);
    chain.set("StabAmount", .25f);
    chain.set("StabSpeed", .5f);
    const int order[M::moduleCount]{M::Eq, M::Imp, M::Img, M::Clar, M::Stab, M::Dyn, M::Lef, M::Exc, M::Max};
    chain.device.setOrder(order);

    // The maximizer's gain: the lowest that brings the processed audio to the target, searched on the audio itself.
    std::vector<float> preL, preR, outL, outR;
    chain.render(inL, inR, rate, preL, preR);
    const auto loudnessAt = [&](float gain) {
        Offline limiter;
        allOff(limiter);
        writeMaximizer(limiter, gain);
        limiter.render(preL, preR, rate, outL, outR);
        return loudnessOf(outL, outR, rate);
    };
    float gain = 0, reached = loudnessAt(0);
    if (reached < result.targetLufs)
    {
        // Loudness grows by less than 1 LU per dB once the limiter works, so the plain difference is the low end.
        constexpr float most = 24;
        float low = std::min(most, result.targetLufs - reached), high = std::min(most, 2 * low + 2), highLoudness = loudnessAt(high);
        if (highLoudness < result.targetLufs && high < most)
        {
            low = high;
            high = most;
            highLoudness = loudnessAt(high);
        }
        for (int i = 0; i < 6 && highLoudness >= result.targetLufs && high - low > .05f; ++i)
        {
            const float mid = .5f * (low + high), value = loudnessAt(mid);
            if (value < result.targetLufs) low = mid;
            else
            {
                high = mid;
                highLoudness = value;
            }
        }
        gain = high;
        reached = highLoudness;
    }
    result.gain = gain;
    result.outputLufs = reached;
    writeMaximizer(chain, result.gain);

    result.values.resize(chain.device.parameters().size());
    for (size_t i = 0; i < result.values.size(); ++i) result.values[i] = chain.device.getParameter((int) i);
    result.ok = true;
    return result;
}

void applyMasterAssist(SonoraMaster& device, const MasterAssistResult& result)
{
    if (! result.ok || result.values.size() != device.parameters().size()) return;
    for (size_t i = 0; i < result.values.size(); ++i) device.setParameter((int) i, result.values[i]);
}
} // namespace sonora::devices
