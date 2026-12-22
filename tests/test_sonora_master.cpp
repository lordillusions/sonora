// MAS-10. Sonora Master: the maximizer's guarantees, the device's module switches and latency.
#include "TestFramework.h"
#include "devices/DeviceFactory.h"
#include "devices/native/SonoraMaster.h"
#include "devices/native/SonoraMasterAssist.h"
#include "devices/native/SonoraMasterPresets.h"

using namespace sonora;

namespace
{
constexpr int rate = 48000;

// Dense test programme: bass, mids, a high partial and a click train. Peaks around 0.6.
std::vector<float> programme(int n, float gain, double detune)
{
    std::vector<float> x((size_t) n);
    uint32_t seed = 12345;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / rate;
        double v = .3 * std::sin(2 * M_PI * 55 * detune * t) + .15 * std::sin(2 * M_PI * 440 * t + 1)
            + .08 * std::sin(2 * M_PI * 3100 * detune * t) + .12 * std::sin(2 * M_PI * 110 * t) * std::sin(2 * M_PI * 2 * t);
        seed = seed * 1664525u + 1013904223u;
        if (i % 12000 < 200) v += .25 * ((double) (seed >> 8) / 8388608. - 1.) * (1. - (i % 12000) / 200.);
        x[(size_t) i] = gain * (float) v;
    }
    return x;
}

float peakOf(const std::vector<float>& x, size_t from = 0)
{
    float top = 0;
    for (size_t i = from; i < x.size(); ++i) top = std::max(top, std::abs(x[i]));
    return top;
}

double rmsOf(const std::vector<float>& x, size_t from)
{
    double sum = 0;
    for (size_t i = from; i < x.size(); ++i) sum += (double) x[i] * x[i];
    return std::sqrt(sum / (double) (x.size() - from));
}

void runMaximizer(dsp::master::Maximizer& m, std::vector<float>& l, std::vector<float>& r, int block)
{
    for (size_t at = 0; at < l.size(); at += (size_t) block)
        m.process(l.data() + at, r.data() + at, (int) std::min((size_t) block, l.size() - at));
}

void runDevice(devices::DeviceProcessor& device, juce::AudioBuffer<float>& data, int block)
{
    juce::MidiBuffer midi;
    for (int i = 0; i < data.getNumSamples(); i += block)
    {
        juce::AudioBuffer<float> view(data.getArrayOfWritePointers(), data.getNumChannels(), i, std::min(block, data.getNumSamples() - i));
        device.process(view, midi);
    }
}
} // namespace

TEST_CASE("sonora master: every maximizer mode holds the ceiling and gets louder")
{
    using M = dsp::master::Maximizer;
    for (int mode = 0; mode < M::modeCount; ++mode)
        for (int style : {0, 1, 2, 3})
        {
            if (style != 1 && (mode == M::Irc1 || mode == M::Irc2 || mode == M::LowLatency)) continue;
            M m;
            m.p.mode = mode;
            m.p.style = style;
            m.p.gain = 12;
            m.p.ceiling = -1;
            m.p.truePeak = false;
            m.prepare(rate);
            auto l = programme(rate * 2, 1, 1), r = programme(rate * 2, 1, 1.01);
            const double before = rmsOf(l, 24000);
            runMaximizer(m, l, r, 256);
            const float ceiling = std::pow(10.f, -1 / 20.f);
            CHECK(peakOf(l) <= ceiling * 1.0001f);
            CHECK(peakOf(r) <= ceiling * 1.0001f);
            CHECK(rmsOf(l, 24000) > before * 1.5);         // 12 dB in, far less than 12 dB taken away
            CHECK(m.latency() > 0);
            CHECK(m.reduction() >= 0);
        }
}

TEST_CASE("sonora master: maximizer leaves audio under the ceiling alone, delayed by its latency")
{
    using M = dsp::master::Maximizer;
    for (int mode = 0; mode < M::modeCount; ++mode)
        for (bool truePeak : {false, true})
        {
            M m;
            m.p.mode = mode;
            m.p.ceiling = 0;
            m.p.truePeak = truePeak;
            m.prepare(rate);
            const auto dry = programme(rate, .5f, 1);
            auto l = dry, r = dry;
            runMaximizer(m, l, r, 333);
            const int lat = m.latency();
            double worst = 0;
            for (size_t i = 20000; i < l.size(); ++i) worst = std::max(worst, (double) std::abs(l[i] - dry[i - (size_t) lat]));
            CHECK(worst < 2.e-4);
        }
}

TEST_CASE("sonora master: maximizer Character 0 is a hard clip and block size does not matter")
{
    using M = dsp::master::Maximizer;
    {
        M m;
        m.p.character = 0;
        m.p.gain = 0;
        m.p.ceiling = 0;
        m.p.truePeak = false;
        m.prepare(rate);
        const auto dry = programme(rate, 3, 1);
        auto l = dry, r = dry;
        runMaximizer(m, l, r, 512);
        const int lat = m.latency();
        double worst = 0;
        for (size_t i = (size_t) lat; i < l.size(); ++i)
            worst = std::max(worst, (double) std::abs(l[i] - std::clamp(dry[i - (size_t) lat], -1.f, 1.f)));
        CHECK(worst < 1.e-5);
    }
    for (int mode : {(int) M::Irc1, (int) M::Irc3, (int) M::Irc4})
    {
        std::vector<float> out[2];
        int k = 0;
        for (int block : {64, 509})
        {
            M m;
            m.p.mode = mode;
            m.p.gain = 9;
            m.prepare(rate);
            auto l = programme(rate, 1, 1), r = programme(rate, 1, 1.01);
            runMaximizer(m, l, r, block);
            out[k++] = l;
        }
        double worst = 0;
        for (size_t i = 0; i < out[0].size(); ++i) worst = std::max(worst, (double) std::abs(out[0][i] - out[1][i]));
        CHECK(worst < 1.e-6);
    }
}

TEST_CASE("sonora master: true peak keeps the half-sample points under the ceiling")
{
    using M = dsp::master::Maximizer;
    // fs/4 at 45 degrees: sample peaks are 3 dB below the real peak
    std::vector<float> dry((size_t) rate);
    for (size_t i = 0; i < dry.size(); ++i) dry[i] = 1.4f * (float) std::sin(M_PI * .5 * (double) i + M_PI * .25);
    float sampled[2];
    for (int on = 0; on < 2; ++on)
    {
        M m;
        m.p.ceiling = 0;
        m.p.truePeak = on != 0;
        m.prepare(rate);
        auto l = dry, r = dry;
        runMaximizer(m, l, r, 256);
        sampled[on] = peakOf(l, 24000);
    }
    CHECK(sampled[0] > .98f);
    CHECK(sampled[1] < .73f);        // the sine itself, not its samples, sits at the ceiling
}

TEST_CASE("sonora master: device modules, latency and parameters")
{
    model::Device d;
    d.type = "SonoraMaster";
    auto made = devices::createNative(d);
    auto* master = dynamic_cast<devices::SonoraMaster*>(made.get());
    REQUIRE(master != nullptr);
    CHECK(master->name() == "Sonora Master");
    CHECK(master->find("MaxGain") >= 0);
    CHECK(master->find("Eq1Hz") >= 0);
    CHECK((int) master->uiGroups().size() == devices::SonoraMaster::moduleCount + 1); // the modules and the chain order
    int total = 0;
    for (int i = 0; i < devices::SonoraMaster::moduleCount; ++i) total += master->parameterCount(i);
    CHECK(total + devices::SonoraMaster::moduleCount == (int) master->parameters().size()); // plus one position each

    // as created only the maximizer runs: quiet audio comes out delayed and untouched
    master->setParameter(master->find("MaxCeiling"), 0);
    master->prepare(rate, 512);
    const auto dry = programme(rate, .5f, 1);
    juce::AudioBuffer<float> data(2, rate);
    for (int c = 0; c < 2; ++c) std::copy(dry.begin(), dry.end(), data.getWritePointer(c));
    runDevice(*master, data, 512);
    const int lat = master->latencySamples();
    CHECK(lat > 0);
    double worst = 0;
    for (int i = 20000; i < rate; ++i) worst = std::max(worst, (double) std::abs(data.getSample(0, i) - dry[(size_t) (i - lat)]));
    CHECK(worst < 2.e-4);

    // every module on, pushed: finite, under the ceiling, and the latency grows
    for (int i = 0; i < devices::SonoraMaster::moduleCount; ++i) master->setParameter(master->enableIndex(i), 1);
    master->setParameter(master->find("MaxGain"), 8);
    master->setParameter(master->find("MaxCeiling"), -1);
    for (int c = 0; c < 2; ++c) std::copy(dry.begin(), dry.end(), data.getWritePointer(c));
    runDevice(*master, data, 512);
    CHECK(master->latencySamples() > lat);
    bool finite = true;
    float top = 0;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < rate; ++i)
        {
            const float v = data.getSample(c, i);
            finite = finite && std::isfinite(v);
            top = std::max(top, std::abs(v));
        }
    CHECK(finite);
    CHECK(top <= std::pow(10.f, -1 / 20.f) * 1.0001f);
    CHECK(master->maximizerReduction() >= 0);

    // mono blocks run too
    juce::AudioBuffer<float> mono(1, 4096);
    std::copy(dry.begin(), dry.begin() + 4096, mono.getWritePointer(0));
    runDevice(*master, mono, 512);
    CHECK(std::isfinite(mono.getSample(0, 4000)));
}

// ---- MAS-11: presets of the reference suite (files written here, in the format's shape; none is a shipped preset).
namespace
{
std::string chainData(const std::vector<std::string>& names)
{
    juce::MemoryOutputStream bytes;
    bytes.writeByte(0);
    for (const auto& name : names)
    {
        bytes.writeInt((int) name.size());
        bytes.write(name.data(), name.size());
        bytes.writeByte(0);
    }
    return juce::Base64::toBase64(bytes.getData(), bytes.getDataSize()).toStdString();
}

std::string presetXml(const std::string& root, int version, const std::vector<std::string>& chain, const std::string& params)
{
    return "<?xml version=\"1.0\" standalone=\"yes\" ?>\n<" + root + " PresetVer=\"1\" PluginVer=\"" + std::to_string(version)
        + "\" Comments=\"made for the test\">\n<Global Enabled=\"1\"><ExtraBytes ElementID=\"ElementChain\" Data=\"" + chainData(chain)
        + "\" /></Global>\n<Body Enabled=\"1\">" + params + "</Body>\n</" + root + ">\n";
}

std::string param(const char* element, const char* id, double value)
{
    return std::string("<Param ElementID=\"") + element + "\" ParamID=\"" + id + "\" Value=\"" + std::to_string(value) + "\" />";
}

float valueOf(const devices::SonoraMaster& d, const char* id)
{
    const int index = d.find(id);
    REQUIRE(index >= 0);
    return d.getParameter(index);
}
} // namespace

TEST_CASE("sonora master presets: a global preset sets the chain, its order and reports what it cannot carry")
{
    using M = devices::SonoraMaster;
    M d;
    d.setParameter(d.enableIndex(M::Clar), 1.0f); // on before: a global preset switches it off
    const auto xml = presetXml("Ozone10", 100000, {"Maximizer", "Vintage Tape", "Equalizer", "Stereo Imager"},
        param("Maximizer", "Threshold", -4.5) + param("Maximizer", "Margin", -0.3) + param("Maximizer", "Mode", 4) + param("Maximizer", "Character", 3.5)
        + param("Maximizer", "Prevent Intersample Clipping", 1) + param("Maximizer", "Stereo Link", 40)
        + param("Equalizer", "Band 2 Enable", 1) + param("Equalizer", "Band 2 Gain", 2.5) + param("Equalizer", "Band 2 Frequency", 300)
        + param("Equalizer", "Band 7 Enable", 1) + param("Equalizer", "Band 7 Gain", -1.5)
        + param("Stereo Imager", "Band 1 Active", 1) + param("Stereo Imager", "Band 3 Active", 1) + param("Stereo Imager", "Crossover Cutoff 1", 180)
        + param("Stereo Imager", "Crossover Cutoff 3", 9000) + param("Stereo Imager", "Band 2 Width Percent", 30) + param("Stereo Imager", "Band 4 Width Percent", -20)
        + param("Stereo Imager", "Recover Sides Enabled", 1) + param("Clarity", "Amount", 80));
    const auto r = devices::applyMasterPresetXml(d, xml);
    REQUIRE(r.ok);
    CHECK(r.modules == 3);
    CHECK(r.chain.size() == 4);
    CHECK(r.comment == "made for the test");
    CHECK(! r.complete());
    CHECK(r.notes.size() == 2); // Vintage Tape, Recover Sides
    // Maximizer: a threshold is the gain, the old file's mode 4 is the low-latency mode.
    CHECK(std::abs(valueOf(d, "MaxGain") - 4.5f) < 1.0e-4f);
    CHECK(std::abs(valueOf(d, "MaxCeiling") + 0.3f) < 1.0e-4f);
    CHECK(valueOf(d, "MaxMode") == 5.0f);
    CHECK(valueOf(d, "MaxTruePeak") == 1.0f);
    CHECK(std::abs(valueOf(d, "MaxLink") - 0.6f) < 1.0e-4f);
    // Equalizer: the two enabled bands in the first two slots, the second with its own default frequency and shape.
    CHECK(valueOf(d, "Eq1On") == 1.0f);
    CHECK(std::abs(valueOf(d, "Eq1Hz") - 300.0f) < 1.0e-3f);
    CHECK(std::abs(valueOf(d, "Eq1Gain") - 2.5f) < 1.0e-4f);
    CHECK(valueOf(d, "Eq2Shape") == 2.0f);
    CHECK(std::abs(valueOf(d, "Eq2Hz") - 10000.0f) < 1.0e-2f);
    CHECK(valueOf(d, "Eq3On") == 0.0f);
    // Imager: crossovers 1 and 3 make three bands; the region above crossover k is the file's band k + 1.
    CHECK(valueOf(d, "ImgBands") == 3.0f);
    CHECK(std::abs(valueOf(d, "ImgX1") - 180.0f) < 1.0e-3f);
    CHECK(std::abs(valueOf(d, "ImgX2") - 9000.0f) < 1.0e-2f);
    CHECK(std::abs(valueOf(d, "ImgWidth1")) < 1.0e-6f);
    CHECK(std::abs(valueOf(d, "ImgWidth2") - 0.3f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "ImgWidth3") + 0.2f) < 1.0e-5f);
    // The chain: the preset's modules on and first, in its order; Clarity is not in it, so it is off.
    CHECK(d.getParameter(d.enableIndex(M::Clar)) == 0.0f);
    CHECK(d.getParameter(d.enableIndex(M::Max)) == 1.0f);
    int order[M::moduleCount];
    d.order(order);
    CHECK(order[0] == M::Max);
    CHECK(order[1] == M::Eq);
    CHECK(order[2] == M::Img);
    bool seen[M::moduleCount]{};
    for (const int module : order) seen[module] = true;
    for (const bool s : seen) CHECK(s);
}

TEST_CASE("sonora master presets: a module preset sets only its module; newer files; what is not a preset")
{
    using M = devices::SonoraMaster;
    M d;
    d.setParameter(d.enableIndex(M::Eq), 1.0f);
    d.setParameter(d.find("Eq1Gain"), 3.0f);
    const auto xml = presetXml("Ozone9Maximizer", 120000, {"Maximizer"},
        param("Maximizer", "Gain", 6.0) + param("Maximizer", "Mode", 4) + param("Maximizer", "Max Character", 2) + param("Maximizer", "EnableSoftClipping", 1)
        + param("Maximizer", "SoftClipMix", 50));
    const auto r = devices::applyMasterPresetXml(d, xml);
    REQUIRE(r.ok);
    CHECK(r.complete());
    CHECK(valueOf(d, "MaxMode") == 4.0f); // version 12: IRC 5
    CHECK(valueOf(d, "MaxStyle") == 2.0f);
    CHECK(std::abs(valueOf(d, "MaxGain") - 6.0f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "MaxSoftClipMix") - 0.5f) < 1.0e-5f);
    CHECK(valueOf(d, "MaxTruePeak") == 0.0f); // the file's default, not the device's
    CHECK(d.getParameter(d.enableIndex(M::Eq)) == 1.0f);
    CHECK(std::abs(valueOf(d, "Eq1Gain") - 3.0f) < 1.0e-5f);
    int order[M::moduleCount];
    d.order(order);
    for (int i = 0; i < M::moduleCount; ++i) CHECK(order[i] == i);

    CHECK(! devices::applyMasterPresetXml(d, "<Other />").ok);
    CHECK(! devices::applyMasterPresetXml(d, "not xml at all").ok);
    CHECK(! devices::applyMasterPresetXml(d, presetXml("Ozone9", 9030, {"Vintage Limiter"}, "")).ok);
    CHECK(! devices::applyMasterPreset(d, "/nonexistent/preset.xml").ok);
}

TEST_CASE("sonora master: module order changes the sound and is always a permutation (MAS-10h)")
{
    using M = devices::SonoraMaster;
    const auto render = [](bool equalizerLast) {
        M d;
        d.setParameter(d.enableIndex(M::Eq), 1.0f);
        d.setParameter(d.find("Eq1On"), 1.0f);
        d.setParameter(d.find("Eq1Gain"), 9.0f);
        d.setParameter(d.find("MaxGain"), 6.0f);
        if (equalizerLast)
        {
            const int order[M::moduleCount]{M::Dyn, M::Stab, M::Clar, M::Imp, M::Lef, M::Exc, M::Img, M::Max, M::Eq};
            d.setOrder(order);
        }
        d.setBypassed(false);
        d.prepare(48000.0, 256);
        juce::AudioBuffer<float> a(2, 48000);
        for (int s = 0; s < a.getNumSamples(); ++s)
            for (int ch = 0; ch < 2; ++ch) a.setSample(ch, s, 0.6f * std::sin(6.2831853f * 50.0f * (float) s / 48000.0f));
        juce::MidiBuffer midi;
        for (int at = 0; at + 256 <= a.getNumSamples(); at += 256)
        {
            juce::AudioBuffer<float> part(a.getArrayOfWritePointers(), 2, at, 256);
            d.process(part, midi);
        }
        return a.getMagnitude(24000, 20000);
    };
    const float limitedLast = render(false), boostedLast = render(true);
    CHECK(limitedLast <= std::pow(10.0f, -1.0f / 20.0f) + 1.0e-4f); // the maximizer ends the chain: under its ceiling
    CHECK(boostedLast > 1.2f);                                       // the boost after it goes over

    M d;
    for (int i = 0; i < M::moduleCount; ++i) d.setParameter(d.positionIndex(i), 4.0f); // all equal: the default order
    int order[M::moduleCount];
    d.order(order);
    for (int i = 0; i < M::moduleCount; ++i) CHECK(order[i] == i);
}

// ---- MAS-12: the one-click assistant.
namespace
{
// A quiet mix: a kick every half second, a noise bed that is wider in the highs.
void quietMix(std::vector<float>& l, std::vector<float>& r, double sampleRate, double seconds, float level)
{
    const int frames = (int) (sampleRate * seconds);
    l.assign((size_t) frames, 0.f);
    r.assign((size_t) frames, 0.f);
    juce::Random random(7);
    float lowL = 0, lowR = 0;
    for (int i = 0; i < frames; ++i)
    {
        const double t = std::fmod((double) i / sampleRate, 0.5);
        const float kick = (float) (std::sin(6.2831853 * 55.0 * t) * std::exp(-t * 14.0));
        const float a = random.nextFloat() * 2 - 1, b = random.nextFloat() * 2 - 1;
        lowL += 0.08f * (a - lowL);
        lowR += 0.08f * (a + 0.3f * b - lowR);
        l[(size_t) i] = level * (0.9f * kick + 1.5f * lowL + 0.10f * a);
        r[(size_t) i] = level * (0.9f * kick + 1.5f * lowR + 0.10f * b);
    }
}
} // namespace

TEST_CASE("sonora master assistant: sets the chain and reaches the target's loudness")
{
    using M = devices::SonoraMaster;
    std::vector<float> l, r;
    quietMix(l, r, 44100.0, 4.0, 0.12f);
    const auto targets = devices::masterAssistTargets();
    REQUIRE(targets.size() >= 2);
    const auto result = devices::masterAssist(l.data(), r.data(), (int) l.size(), 44100.0, 0);
    REQUIRE(result.ok);
    CHECK(result.target == targets[0].name);
    CHECK(result.inputLufs < targets[0].lufs - 3);
    CHECK(result.gain > 3.0f);
    CHECK(std::abs(result.outputLufs - targets[0].lufs) < 0.6f);
    CHECK(result.outputLufs >= targets[0].lufs - 0.05f); // the lowest gain that reaches it
    for (const auto& band : result.eq) CHECK(std::abs(band.gain) <= 1.8f + 1.0e-4f);
    CHECK(result.width[0] == 0.0f);
    for (int i = 0; i < 4; ++i)
    {
        CHECK(result.impact[i] >= -78.0f);
        CHECK(result.impact[i] <= 66.7f + 1.0e-3f);
        CHECK((result.impact[i] <= -18.0f || result.impact[i] >= 7.0f)); // the reference never lands in between
        CHECK(std::abs(result.width[i]) <= 100.0f);
    }

    M d;
    d.setParameter(d.enableIndex(M::Dyn), 1.0f); // a module the assistant does not use goes off
    devices::applyMasterAssist(d, result);
    REQUIRE(result.values.size() == d.parameters().size());
    for (const int module : {M::Eq, M::Imp, M::Img, M::Clar, M::Stab, M::Max}) CHECK(d.getParameter(d.enableIndex(module)) == 1.0f);
    for (const int module : {M::Dyn, M::Lef, M::Exc}) CHECK(d.getParameter(d.enableIndex(module)) == 0.0f);
    int order[M::moduleCount];
    d.order(order);
    CHECK(order[0] == M::Eq);
    CHECK(order[1] == M::Imp);
    CHECK(order[2] == M::Img);
    CHECK(order[3] == M::Clar);
    CHECK(order[4] == M::Stab);
    CHECK(order[M::moduleCount - 1] == M::Max);
    CHECK(valueOf(d, "MaxMode") == 3.0f);
    CHECK(std::abs(valueOf(d, "MaxGain") - result.gain) < 1.0e-4f);
    CHECK(std::abs(valueOf(d, "MaxCeiling") + 0.1f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "StabAmount") - 0.25f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "ClarAmount") - 0.25f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "ImpX1") - 120.0f) < 1.0e-3f);
    CHECK(std::abs(valueOf(d, "ImpAmount2") - result.impact[1] * 0.01f) < 1.0e-5f);
    CHECK(std::abs(valueOf(d, "ImgWidth3") - result.width[2] * 0.01f) < 1.0e-5f);

    // A wanted loudness instead of the target's; a mix that is already louder gets no gain.
    const auto quieter = devices::masterAssist(l.data(), r.data(), (int) l.size(), 44100.0, 0, -14.0f);
    REQUIRE(quieter.ok);
    CHECK(quieter.gain < result.gain);
    CHECK(std::abs(quieter.outputLufs + 14.0f) < 0.6f);
    std::vector<float> loudL, loudR;
    quietMix(loudL, loudR, 44100.0, 4.0, 1.6f);
    const auto loud = devices::masterAssist(loudL.data(), loudR.data(), (int) loudL.size(), 44100.0, (int) targets.size() - 1);
    REQUIRE(loud.ok);
    CHECK(loud.gain == 0.0f);

    // What it cannot analyse.
    CHECK(! devices::masterAssist(l.data(), r.data(), 44100, 44100.0, 0).ok);
    const std::vector<float> silence(44100 * 4, 0.f);
    const auto none = devices::masterAssist(silence.data(), silence.data(), (int) silence.size(), 44100.0, 0);
    CHECK(! none.ok);
    CHECK(! none.error.empty());
    M untouched;
    const float before = untouched.getParameter(untouched.find("MaxGain"));
    devices::applyMasterAssist(untouched, none);
    CHECK(std::abs(untouched.getParameter(untouched.find("MaxGain")) - before) < 1.0e-9f);
}

TEST_CASE("sonora master assistant: the device records its input, from the first sound")
{
    using M = devices::SonoraMaster;
    M d;
    CHECK(d.learnProgress() < 0.0f);
    d.startLearn();                       // before prepare(): nothing to record into
    CHECK(d.learnProgress() < 0.0f);
    d.setBypassed(false);
    d.prepare(8000.0, 256);
    d.startLearn();
    CHECK(d.learnProgress() == 0.0f);
    juce::AudioBuffer<float> block(2, 256);
    juce::MidiBuffer midi;
    block.clear();
    d.process(block, midi);               // silence is not recorded
    CHECK(d.learnProgress() == 0.0f);
    std::vector<float> left, right;
    double learnedRate = 0;
    CHECK(! d.takeLearned(left, right, learnedRate));
    const int total = (int) (8000.0 * M::learnSeconds);
    int sent = 0;
    while (d.learnProgress() < 1.0f && sent < total + 4096)
    {
        for (int i = 0; i < 256; ++i)
        {
            block.setSample(0, i, 0.25f + 0.0001f * (float) ((sent + i) % 100));
            block.setSample(1, i, -0.25f);
        }
        d.process(block, midi);
        sent += 256;
        if (sent == 2560) CHECK((d.learnProgress() > 0.0f && d.learnProgress() < 1.0f));
    }
    CHECK(d.learnProgress() == 1.0f);
    REQUIRE(d.takeLearned(left, right, learnedRate));
    CHECK((int) left.size() == total);
    CHECK(learnedRate == 8000.0);
    CHECK(left[0] == 0.25f);              // the input, before any module
    CHECK(std::abs(left[101] - 0.2501f) < 1.0e-7f);
    CHECK(std::abs(right[(size_t) total - 1] + 0.25f) < 1.0e-9f);
    CHECK(d.learnProgress() < 0.0f);      // back to idle
    d.startLearn();
    d.cancelLearn();
    CHECK(d.learnProgress() < 0.0f);
}
