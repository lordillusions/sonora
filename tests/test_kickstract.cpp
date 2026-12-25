// PLG-17: Sonora Kickstract, the 3-band kick extractor.
#include "TestFramework.h"
#include "core/DeviceCatalog.h"
#include "devices/DeviceFactory.h"
#include "devices/native/Kickstract.h"
#include "plugins/SonoraPluginState.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <memory>
#include <random>

using namespace sonora;
namespace
{
using K = devices::Kickstract;
constexpr double kRate = 48000.0;
constexpr float kTwoPi = 6.28318531f;

juce::AudioBuffer<float> run(K& k, const juce::AudioBuffer<float>& input, int block = 512)
{
    juce::AudioBuffer<float> out(input);
    juce::MidiBuffer midi;
    for (int start = 0; start < out.getNumSamples(); start += block)
    {
        const int n = std::min(block, out.getNumSamples() - start);
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 2, start, n);
        k.process(view, midi);
    }
    return out;
}

juce::AudioBuffer<float> sine(float hz, int n, float gain = 0.5f)
{
    juce::AudioBuffer<float> a(2, n);
    for (int s = 0; s < n; ++s)
        for (int ch = 0; ch < 2; ++ch) a.setSample(ch, s, gain * std::sin(kTwoPi * hz * (float) s / (float) kRate));
    return a;
}

float rms(const juce::AudioBuffer<float>& a, int from, int to)
{
    double sum = 0;
    for (int s = from; s < to; ++s) sum += (double) a.getSample(0, s) * a.getSample(0, s);
    return (float) std::sqrt(sum / std::max(1, to - from));
}

float db(float v) { return 20.0f * std::log10(std::max(v, 1e-9f)); }

// A mix: a kick (pitch drop 140 -> 50 Hz, 250 ms decay, a short click) every 500 ms, steady hats (high noise bursts
// every 125 ms) and a 330 Hz pad that never stops.
struct Mix
{
    juce::AudioBuffer<float> all, kickOnly;
    std::vector<int> hits;
};
Mix makeMix(int kicks)
{
    const int period = (int) (0.5 * kRate), n = period * kicks + period / 2;
    Mix m{juce::AudioBuffer<float>(2, n), juce::AudioBuffer<float>(2, n), {}};
    m.all.clear(); m.kickOnly.clear();
    std::mt19937 rng(3);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    float hp = 0, prev = 0;
    for (int s = 0; s < n; ++s)
    {
        const float t = (float) s / (float) kRate;
        const int sinceKick = s % period;
        float kick = 0;
        if (s / period < kicks)
        {
            const float tk = (float) sinceKick / (float) kRate;
            const float phase = kTwoPi * (50.0f * tk + 90.0f * 0.03f * (1.0f - std::exp(-tk / 0.03f)));
            kick = 0.8f * std::exp(-tk / 0.09f) * std::sin(phase) + 0.25f * std::exp(-tk / 0.002f) * noise(rng);
        }
        const float white = noise(rng);
        hp = 0.7f * (hp + white - prev); // crude high-pass for the hats
        prev = white;
        const int sinceHat = (s + period / 8) % (period / 4);
        const float hat = 0.12f * std::exp(-(float) sinceHat / (float) kRate / 0.03f) * hp;
        const float pad = 0.1f * std::sin(kTwoPi * 330.0f * t);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.all.setSample(ch, s, kick + hat + pad);
            m.kickOnly.setSample(ch, s, kick);
        }
    }
    for (int i = 0; i < kicks; ++i) m.hits.push_back(i * period);
    return m;
}

std::unique_ptr<K> prepared()
{
    auto k = std::make_unique<K>();
    k->prepare(kRate, 512);
    return k;
}
} // namespace

TEST_CASE("kickstract: defaults follow the video (150 Hz / 1.5 kHz splits), latency is the lookahead")
{
    auto kOwner = prepared();
    auto& k = *kOwner;
    CHECK_NEAR(k.getParameter(K::LowSplit), 150.0f, 1e-3);
    CHECK_NEAR(k.getParameter(K::HighSplit), 1500.0f, 1e-3);
    CHECK(k.parameters().size() == (size_t) K::NumParams);
    CHECK(k.latencySamples() == (int) std::lround(K::kLookaheadSeconds * kRate));
    k.setParameter(K::HighSplit, 100.0f); // below the low split: kept above it
    CHECK(k.highSplitHz() >= k.lowSplitHz() * 1.25f - 1e-3f);
}

TEST_CASE("kickstract: with Chop off the three bands sum flat (Linkwitz-Riley)")
{
    for (const float hz : {40.0f, 100.0f, 150.0f, 400.0f, 1500.0f, 4000.0f, 12000.0f})
    {
        auto kOwner = prepared();
    auto& k = *kOwner;
        k.setParameter(K::Chop, 0.0f);
        k.setParameter(K::Punch, 0.0f);
        const auto in = sine(hz, 48000);
        const auto out = run(k, in);
        const float gain = db(rms(out, 24000, 48000)) - db(rms(in, 24000, 48000));
        CHECK_NEAR(gain, 0.0f, 0.1f);
    }
}

TEST_CASE("kickstract: solo picks one band")
{
    auto measure = [](int band, float hz) {
        auto kOwner = prepared();
    auto& k = *kOwner;
        k.setParameter(K::Chop, 0.0f);
        k.setParameter(K::Punch, 0.0f);
        k.setParameter(K::bandParam(band, K::BandSolo), 1.0f);
        const auto in = sine(hz, 48000);
        return db(rms(run(k, in), 24000, 48000)) - db(rms(in, 24000, 48000));
    };
    CHECK(measure(K::Low, 50.0f) > -0.5f);
    CHECK(measure(K::Low, 5000.0f) < -40.0f);
    CHECK(measure(K::Mid, 500.0f) > -1.0f);
    CHECK(measure(K::Mid, 40.0f) < -25.0f);
    CHECK(measure(K::High, 6000.0f) > -0.5f);
    CHECK(measure(K::High, 100.0f) < -40.0f);
}

TEST_CASE("kickstract: finds every kick in a mix and keeps only the kick")
{
    const auto mix = makeMix(8);
    auto kOwner = prepared();
    auto& k = *kOwner;
    k.setParameter(K::Punch, 0.0f);
    const auto out = run(k, mix.all);
    CHECK(k.triggerCount() == 8u);

    const int lat = k.latencySamples();
    float hitError = 0, gapOut = 0, gapIn = 0, kickOut = 0, kickIn = 0;
    for (const int hit : mix.hits)
    {
        // Between kicks (after Length + Fade) only the hats and the pad were there: the gates closed on them.
        const int gapFrom = hit + (int) (0.40 * kRate), gapTo = hit + (int) (0.49 * kRate);
        gapOut += rms(out, gapFrom + lat, gapTo + lat);
        gapIn += rms(mix.all, gapFrom, gapTo);
        // The hit itself: the kick's first 120 ms come through nearly whole.
        const int hitTo = hit + (int) (0.12 * kRate);
        kickOut += rms(out, hit + lat, hitTo + lat);
        kickIn += rms(mix.kickOnly, hit, hitTo);
        hitError = std::max(hitError, std::abs(db(rms(out, hit + lat, hitTo + lat)) - db(rms(mix.kickOnly, hit, hitTo))));
    }
    CHECK(db(gapOut) - db(gapIn) < -40.0f);
    // The click: the first 4 ms of each hit (where the low band has barely started) come through too: the gates are
    // already open there, so the result equals the same mix through the crossover with Chop off (all bands open).
    auto openOwner = prepared();
    openOwner->setParameter(K::Punch, 0.0f);
    openOwner->setParameter(K::Chop, 0.0f);
    const auto mixThroughFilters = run(*openOwner, mix.all);
    float clickError = 0;
    for (const int hit : mix.hits)
    {
        const int from = hit + lat, to = hit + lat + (int) (0.004 * kRate);
        clickError = std::max(clickError, std::abs(db(rms(out, from, to)) - db(rms(mixThroughFilters, from, to))));
    }
    CHECK(clickError < 2.0f);
    CHECK(std::abs(db(kickOut) - db(kickIn)) < 1.5f);
    CHECK(hitError < 2.0f);
}

TEST_CASE("kickstract: a descending kick over continuous sub bass keeps its click at the default split")
{
    // PLG-17g. Let the bass settle first. The 150 Hz envelope alone never rises 1.5x on this mix.
    constexpr int period = (int) kRate / 2, hits = 6;
    auto mix = sine(50.0f, period * (hits + 1));
    for (int i = period; i < mix.getNumSamples(); ++i)
    {
        const float t = (float) (i % period) / (float) kRate;
        const float phase = kTwoPi * (50.0f * t + 210.0f * 0.018f * (1.0f - std::exp(-t / 0.018f)));
        const float body = 0.46f * std::sin(phase) * (1.0f - std::exp(-t / 0.001f)) * std::exp(-t / 0.065f);
        const float click = 0.18f * std::sin(kTwoPi * 3300.0f * t) * std::exp(-t / 0.001f);
        for (int ch = 0; ch < 2; ++ch) mix.addSample(ch, i, body + click);
    }

    auto k = prepared();
    k->setParameter(K::Punch, 0.0f);
    const auto out = run(*k, mix, 127);
    CHECK(k->triggerCount() == 1u + hits); // initial bass onset plus the six kicks
    auto open = prepared();
    open->setParameter(K::Punch, 0.0f);
    open->setParameter(K::Chop, 0.0f);
    const auto ref = run(*open, mix);
    for (int i = 1; i <= hits; ++i)
    {
        const int start = period * i + k->latencySamples();
        CHECK_NEAR(db(rms(out, start, start + 192)), db(rms(ref, start, start + 192)), 1.0f);
        CHECK(rms(out, start + 18000, start + 21000) < 1e-6f);
    }
    k->reset();
    k->setParameter(K::Threshold, 0.0f);
    run(*k, mix);
    CHECK(k->triggerCount() == 1u + hits); // cumulative count, no extra hits above 0 dBFS
}

TEST_CASE("kickstract: sustained bass and bright offbeats alone do not reopen the gates")
{
    auto bass = sine(50.0f, (int) kRate * 3);
    for (int i = 0; i < bass.getNumSamples(); ++i)
    {
        const float t = (float) (i % 12000) / (float) kRate;
        const float hat = 0.32f * std::sin(kTwoPi * 6000.0f * t) * std::exp(-t / 0.030f);
        for (int ch = 0; ch < 2; ++ch) bass.addSample(ch, i, hat);
    }
    auto k = prepared();
    const auto out = run(*k, bass);
    CHECK(k->triggerCount() == 1u);
    CHECK(rms(out, (int) kRate, out.getNumSamples()) < 1e-6f);
}

TEST_CASE("kickstract: Removed holds what the gates took out; Input is the delayed input")
{
    const auto mix = makeMix(4);
    auto kOwner = prepared();
    auto& k = *kOwner;
    k.setParameter(K::Listen, (float) K::ListenRemoved);
    const auto removed = run(k, mix.all);
    const int lat = k.latencySamples();
    const int gapFrom = (int) (0.40 * kRate), gapTo = (int) (0.49 * kRate);
    CHECK_NEAR(db(rms(removed, gapFrom + lat, gapTo + lat)), db(rms(mix.all, gapFrom, gapTo)), 1.0f);

    auto plainOwner = prepared();
    auto& plain = *plainOwner;
    plain.setParameter(K::Listen, (float) K::ListenInput);
    const auto delayed = run(plain, mix.all);
    float worst = 0;
    for (int s = 0; s < 10000; ++s) worst = std::max(worst, std::abs(delayed.getSample(0, s + lat) - mix.all.getSample(0, s)));
    CHECK(worst < 1e-6f);
}

TEST_CASE("kickstract: a high threshold and a long retrigger change what counts as a hit")
{
    const auto mix = makeMix(8);
    auto deafOwner = prepared();
    auto& deaf = *deafOwner;
    deaf.setParameter(K::Threshold, 0.0f); // 0 dBFS: the kick never gets there in the low band
    run(deaf, mix.all);
    CHECK(deaf.triggerCount() == 0u);

    auto slowOwner = prepared();
    auto& slow = *slowOwner;
    slow.setParameter(K::Retrigger, 500.0f); // hits come every 500 ms: at most every other one... or each exactly
    run(slow, mix.all);
    CHECK(slow.triggerCount() <= 8u);
    CHECK(slow.triggerCount() >= 4u);
}

TEST_CASE("kickstract: the last kick is captured for the face")
{
    const auto mix = makeMix(3);
    auto kOwner = prepared();
    auto& k = *kOwner;
    K::KickShape shape;
    CHECK(! k.takeKick(shape, 0));
    run(k, mix.all);
    REQUIRE(k.takeKick(shape, 0));
    CHECK(shape.bins == K::kCaptureBins);
    CHECK(shape.windowMs > 60.0f);
    float low = 0, high = 0, top = 0;
    for (int i = 0; i < shape.bins; ++i)
    {
        low = std::max(low, shape.band[K::Low][(size_t) i]);
        high = std::max(high, shape.band[K::High][(size_t) i]);
        top = std::max(top, shape.outMax[(size_t) i]);
    }
    CHECK(low > 0.3f);   // the body is in the low band
    CHECK(high > 0.0f);  // the click in the high band
    CHECK(top > 0.3f);
    CHECK(! k.takeKick(shape, shape.serial)); // nothing new since
}

TEST_CASE("kickstract: Save WAV freezes one stereo kick independent of Listen, playback and transport resets")
{
    auto k = prepared();
    juce::TemporaryFile temp(".wav");
    REQUIRE(temp.getFile().replaceWithText("untouched"));
    CHECK(! k->sampleReady());
    CHECK(! k->lastSample().writeWav(temp.getFile()));
    CHECK(temp.getFile().loadFileAsString() == "untouched");
    auto input = makeMix(1).all;
    input.applyGain(1, 0, input.getNumSamples(), 0.5f);
    k->setParameter(K::Output, -12);
    k->setParameter(K::Listen, K::ListenRemoved);
    run(*k, input, 127);
    REQUIRE(k->sampleReady());
    const auto frozen = k->lastSample();
    const int n = frozen.audio.getNumSamples();
    // The existing gate advances its 1 ms attack in floating-point steps.
    REQUIRE(std::abs(n - (int) std::lround(0.321 * kRate)) <= 1);
    k->reset();
    CHECK(k->lastSample().audio.getNumSamples() == n);
    k->setParameter(K::Listen, K::ListenKick);
    const auto reference = run(*k, input);
    k->setParameter(K::Output, 18);
    run(*k, makeMix(5).all); // recycle all the slots while the save dialog is up
    const auto loud = k->lastSample();
    REQUIRE(loud.audio.getNumSamples() == n);
    CHECK_NEAR(loud.audio.getMagnitude(0, n), std::pow(10.0, -1.0 / 20), 1e-5);
    REQUIRE(frozen.writeWav(temp.getFile()));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(temp.getFile().createInputStream().release(), true));
    REQUIRE(reader != nullptr);
    CHECK(reader->bitsPerSample == 24 && reader->numChannels == 2);
    CHECK_NEAR(reader->sampleRate, kRate, 0.01);
    REQUIRE(reader->lengthInSamples == n);
    juce::AudioBuffer<float> decoded(2, n);
    REQUIRE(reader->read(&decoded, 0, n, 0, true, true));
    int start = 0;
    while (start < reference.getNumSamples() && std::abs(reference.getSample(0, start)) < 1e-10f) ++start;
    // The opening ramp can start in the delay's leading silence.
    int lead = 0;
    while (lead < n && std::abs(frozen.audio.getSample(0, lead)) < 1e-10f) ++lead;
    start -= lead;
    REQUIRE(start >= 0 && start + n <= reference.getNumSamples());
    for (int ch = 0; ch < 2; ++ch)
        decoded.addFrom(ch, 0, reference, ch, start, n, -1.0f);
    CHECK(decoded.getMagnitude(0, n) < 3e-7f);
}

TEST_CASE("kickstract: never save a partial attack or unchopped mix, taper a retriggered tail")
{
    auto k = prepared();
    const auto input = makeMix(2).all;
    k->setParameter(K::Chop, 0);
    run(*k, input);
    CHECK(! k->sampleReady());
    k->setParameter(K::Chop, 1);
    k->reset();
    k->setParameter(K::bandParam(K::Low, K::BandLength), 950);
    k->setParameter(K::bandParam(K::Low, K::BandFade), 950);
    juce::AudioBuffer<float> first(2, 4800);
    for (int ch = 0; ch < 2; ++ch) first.copyFrom(ch, 0, input, ch, 0, 4800);
    run(*k, first);
    CHECK(! k->sampleReady());
    k->reset();
    run(*k, input);
    const auto sample = k->lastSample();
    const int n = sample.audio.getNumSamples();
    REQUIRE(n > 23000 && n < 25000);
    CHECK(sample.audio.getMagnitude(0, n) > 0.1f);
    CHECK_NEAR(sample.audio.getSample(0, n - 1), 0, 1e-8);
    k->prepare(96000, 256);
    CHECK(! k->sampleReady());
}

TEST_CASE("kickstract: the timeline keeps input, kick and removed with a mark per hit")
{
    const auto mix = makeMix(4); // 4 kicks every 500 ms, then 250 ms of hats and pad
    auto kOwner = prepared();
    auto& k = *kOwner;
    k.setParameter(K::Punch, 0.0f);
    CHECK(k.timelineWritten() == 0u);
    run(k, mix.all);
    const auto written = k.timelineWritten();
    const auto expected = (uint64_t) (mix.all.getNumSamples() / std::lround(K::kTimelineBinSeconds * kRate));
    CHECK(written == expected);
    int hits = 0;
    float kickPeak = 0, removedInGaps = 0, inputInGaps = 0;
    for (uint64_t i = 0; i < written; ++i)
    {
        const auto bin = k.timelineBin(i);
        hits += bin.hit ? 1 : 0;
        kickPeak = std::max(kickPeak, bin.max[K::LaneKick]);
        // 400-490 ms after each hit (the bins hold the delayed, aligned signals): the kick is gone, Removed holds the rest.
        const double t = std::fmod((double) i * K::kTimelineBinSeconds - K::kLookaheadSeconds, 0.5);
        if (t > 0.40 && t < 0.49 && (double) i * K::kTimelineBinSeconds < 2.0)
        {
            removedInGaps = std::max(removedInGaps, bin.max[K::LaneRemoved]);
            inputInGaps = std::max(inputInGaps, bin.max[K::LaneInput]);
            CHECK(std::abs(bin.max[K::LaneKick]) < 1e-3f);
        }
    }
    CHECK(hits == 4);
    CHECK(kickPeak > 0.5f);
    CHECK(removedInGaps > 0.1f);
    CHECK_NEAR(removedInGaps, inputInGaps, 0.08f);
}

TEST_CASE("kickstract: punch and drive stay finite and bounded")
{
    const auto mix = makeMix(4);
    auto kOwner = prepared();
    auto& k = *kOwner;
    k.setParameter(K::Punch, 1.0f);
    k.setParameter(K::Drive, 1.0f);
    const auto out = run(k, mix.all);
    float peak = 0;
    bool finite = true;
    for (int s = 0; s < out.getNumSamples(); ++s)
    {
        finite &= std::isfinite(out.getSample(0, s));
        peak = std::max(peak, std::abs(out.getSample(0, s)));
    }
    CHECK(finite);
    CHECK(peak < 1.5f);
    CHECK(peak > 0.1f);
}

TEST_CASE("kickstract: catalog, factory and state round trip")
{
    const auto* entry = model::findCatalogEntry("SonoraKickstract");
    REQUIRE(entry != nullptr);
    CHECK(std::string(entry->displayName) == "Sonora Kickstract");
    CHECK(model::deviceCategory(*entry) == "EQ & Filters");
    const auto d = devices::nativeDeviceModel("SonoraKickstract");
    CHECK(d.parameters.size() == (size_t) K::NumParams);
    CHECK_NEAR(d.param("Split/Low", -1), 150.0, 1e-6);

    K a;
    a.setParameter(K::LowSplit, 90.0f);
    a.setParameter(K::bandParam(K::High, K::BandLength), 7.0f);
    a.setParameter(K::Listen, (float) K::ListenRemoved);
    const auto bytes = plugins::encodeKickstractState(a);
    K b;
    std::string error;
    REQUIRE(plugins::decodeKickstractState(bytes.data(), bytes.size(), b, error));
    for (int i = 0; i < K::NumParams; ++i) CHECK_NEAR(b.getParameter(i), a.getParameter(i), 1e-6);
    CHECK(! plugins::decodeKickstractState("nope", 4, b, error));
}
