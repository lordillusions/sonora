#include "TestFramework.h"
#include "engine/DjMixer.h"
#include <numbers>

using namespace sonora::engine;

TEST_CASE("DJ: synthetic electronic track, confidence on silence and harmonic scoring")
{
    juce::AudioBuffer<float> audio(1, 240000);
    audio.clear();
    const auto silent = analyseDj(audio, 12000);
    CHECK(silent.root < 0);
    CHECK_NEAR(silent.bpm, 0, .001);
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        const double t = i / 12000.;
        const double phase = 2 * std::numbers::pi * t;
        const double chord = .14 * (std::sin(phase * 220) + std::sin(phase * 261.63) + std::sin(phase * 329.63));
        const double drum = .54 * std::exp(-std::fmod(t, 60. / 128) * 27) * std::sin(phase * 63);
        audio.setSample(0, i, static_cast<float>(chord + drum));
    }
    const auto a = analyseDj(audio, 12000);
    CHECK_NEAR(a.bpm, 128, 1.);
    CHECK(a.root == 9 && a.minor);
    CHECK(a.energy > .25 && a.energy <= 1);
    auto relative = a, distant = a;
    relative.root = 0; relative.minor = false;
    distant.root = 3;
    CHECK(a.compatibility(relative) > a.compatibility(distant));
    distant = a; distant.bpm += 24;
    CHECK(a.compatibility(relative) > a.compatibility(distant));
    distant = a; distant.energy = 0;
    CHECK(a.compatibility(relative) > a.compatibility(distant));
}
namespace
{
std::unique_ptr<DjTrack> constant(double bpm, float v)
{
    auto track = std::make_unique<DjTrack>();
    track->rate = 12000;
    track->analysis.duration = 10;
    track->analysis.bpm = bpm;
    track->audio.setSize(2, 120000);
    for (int ch = 0; ch < 2; ++ch) std::fill_n(track->audio.getWritePointer(ch), 120000, v);
    return track;
}
}
TEST_CASE("DJ: rate conversion and automatic crossfade continue on the next deck without silence or replay")
{
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    mixer.load(0, constant(120, .2f)); mixer.load(1, constant(122, .3f));
    mixer.automatic(true); mixer.play(0);
    juce::AudioBuffer<float> block(2, 256);
    for (int b = 0; b < 1000; ++b)
    {
        block.clear();
        mixer.render(block.getArrayOfWritePointers(), 2, 256, 24000);
        const auto range = block.findMinMax(0, 0, 256);
        CHECK(range.getStart() >= .19f && range.getEnd() <= .37f);
    }
    auto state = mixer.status();
    CHECK(state.finished == 0 && state.lead == 1 && ! state.decks[0].playing && state.decks[1].playing);
    CHECK_NEAR(state.decks[1].speed, 120. / 122, 1.e-6);
    mixer.seek(1, .95);
    mixer.render(block.getArrayOfWritePointers(), 2, 256, 48000);
    CHECK(! mixer.status().fading);
    mixer.load(0, constant(145, .25f));
    mixer.render(block.getArrayOfWritePointers(), 2, 256, 48000);
    CHECK(mixer.status().fading);
    CHECK_NEAR(mixer.status().decks[0].speed, 1., 1.e-6);
    mixer.crossfade(.25);
    CHECK(! mixer.status().automatic && ! mixer.status().fading);
    mixer.cue(1); mixer.trim(0, .5f);
    block.clear(); mixer.render(block.getArrayOfWritePointers(), 2, 256, 48000);
    CHECK_NEAR(block.getSample(0, 20), .125 * std::cos(std::numbers::pi / 8), 1.e-5);
    mixer.stop();
    block.clear(); mixer.render(block.getArrayOfWritePointers(), 2, 256, 48000);
    CHECK_NEAR(block.getMagnitude(0, 256), 0., 1.e-6);
}

TEST_CASE("DJ: phrase plan respects active audio, grid, quiet outro and extreme tempo changes")
{
    DjAnalysis a;
    a.bpm = 120; a.duration = 182; a.intro = 2; a.end = 178; a.outro = 146; a.root = 9;
    auto b = a;
    b.intro = .25; b.bpm = 124;
    const auto p = DjMixer::plan(a, b, 1, 30);
    CHECK(p.matched && p.bars == 16);
    CHECK_NEAR(p.entry, .25, .001);
    CHECK_NEAR(p.start, 146., .001);
    CHECK_NEAR(p.duration, 32., .001);
    CHECK_NEAR(p.speed * b.bpm, 120., .001);
    auto early = DjMixer::plan(a, b, 1, 31.2, true);
    CHECK_NEAR(early.start, 32., .001);
    CHECK(early.bars == 16);
    b.bpm = 155;
    auto cut = DjMixer::plan(a, b, 1, 30);
    CHECK(! cut.matched && cut.duration <= 4.01);
    CHECK_NEAR(cut.speed, 1., .001);
}

TEST_CASE("DJ: pitch lock preserves a tone through a tempo change and effects stay live in auto")
{
    using C = sonora::midi::DjControl;
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    auto tone = constant(125, 0);
    for (int i = 0; i < 120000; ++i)
        for (int ch = 0; ch < 2; ++ch)
            tone->audio.setSample(ch, i, .25f * static_cast<float>(std::sin(440 * 2 * std::numbers::pi * i / 12000)));
    mixer.load(0, constant(120, .1f));
    mixer.load(1, std::move(tone));
    mixer.control(0, C::Auto, {.trigger = true});
    mixer.mixNow();
    juce::AudioBuffer<float> block(2, 36000);
    mixer.render(block.getArrayOfWritePointers(), 2, 36000, 12000);
    REQUIRE(mixer.status().lead == 1);
    CHECK_NEAR(mixer.status().decks[1].speed, .96, .001);
    int crossings = 0;
    for (int i = 24000; i < 36000; ++i)
        if (block.getSample(0, i - 1) <= 0 && block.getSample(0, i) > 0) ++crossings;
    CHECK(std::abs(crossings - 440) <= 3);
    mixer.control(1, C::Filter, {.value = 0});
    mixer.control(1, C::Roll, {.trigger = true});
    mixer.render(block.getArrayOfWritePointers(), 2, 12000, 12000);
    CHECK(mixer.status().automatic && mixer.status().decks[1].roll);
    CHECK_NEAR(mixer.status().decks[1].seconds, 3.84, .001);
    CHECK(block.getMagnitude(10000, 2000) < .05f);
}

TEST_CASE("DJ: echo repeats after half a beat and cue clears the feedback")
{
    using C = sonora::midi::DjControl;
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    auto impulse = constant(120, 0);
    impulse->audio.setSample(0, 0, .5f);
    mixer.load(0, std::move(impulse));
    mixer.control(0, C::Echo, {.value = 1});
    mixer.play(0);
    juce::AudioBuffer<float> block(2, 4000);
    mixer.render(block.getArrayOfWritePointers(), 2, 4000, 12000);
    CHECK_NEAR(block.getSample(0, 3000), .325, .001);
    CHECK_NEAR(block.getSample(1, 3000), 0., .001);
    mixer.cue(0);
    mixer.seek(0, .1);
    mixer.play(0);
    mixer.render(block.getArrayOfWritePointers(), 2, 4000, 12000);
    CHECK_NEAR(block.getMagnitude(0, 4000), 0., .00001);
}

TEST_CASE("DJ: bright offbeat accents do not displace the kick grid on full deck load")
{
    juce::TemporaryFile file(".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream = file.getFile().createOutputStream();
        auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(12000).withNumChannels(1).withBitsPerSample(16));
        REQUIRE(writer);
        juce::AudioBuffer<float> samples(1, 240000);
        for (int i = 0; i < samples.getNumSamples(); ++i)
        {
            const double t = i / 12000.;
            const double beat = t * 128. / 60.;
            const double kick = .55 * std::sin(2 * std::numbers::pi * 65 * t) * std::exp(-10 * std::fmod(beat, 1.));
            const double hat = .65 * std::sin(2 * std::numbers::pi * 3500 * t) * std::exp(-15 * std::fmod(beat + .5, 1.));
            samples.setSample(0, i, static_cast<float>(kick + hat));
        }
        REQUIRE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
    }
    const auto track = readDjTrack(file.getFile(), true);
    REQUIRE(track);
    CHECK_NEAR(track->analysis.bpm, 128., 1.);
    CHECK_NEAR(track->analysis.intro, 0., .025);
}

namespace
{
std::unique_ptr<DjTrack> danceDeck(double intro, double bpm, int channel, bool click = false)
{
    juce::TemporaryFile file(".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream = file.getFile().createOutputStream();
        auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(12000).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        juce::AudioBuffer<float> samples(2, 12000 * 110);
        samples.clear();
        for (int i = 0; i < samples.getNumSamples(); ++i)
        {
            const double t = i / 12000.;
            const double phase = 2 * std::numbers::pi * t;
            const double beat = std::fmod(std::max(0., t - intro), 60. / bpm);
            const double pad = .075 * std::sin(phase * 390) + .035 * std::sin(phase * 3600);
            const double rise = click && channel == 1 ? 1. - std::exp(-beat * 60) : 1.;
            const double attack = click ? .38 * std::cos(beat * 2 * std::numbers::pi * 2600) * std::exp(-beat * 1800) : 0.;
            const double body = .61 * std::sin(beat * 2 * std::numbers::pi * 54) * std::exp(-beat * 25);
            const double kick = t < intro ? 0. : attack + body * rise;
            const double isolated = t > 1. && t < 1.1 ? .42 * std::sin(phase * 80) : 0.;
            samples.setSample(channel, i, static_cast<float>(pad * (click ? .1 : 1.) + kick + isolated));
        }
        REQUIRE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
    }
    return readDjTrack(file.getFile(), true);
}
}

TEST_CASE("DJ: Mix Now skips a melodic intro and isolated thump, then holds both decks on the kick for sixteen bars")
{
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    mixer.load(0, danceDeck(3.15, 128, 0));
    mixer.load(1, danceDeck(9.375, 138, 1));
    REQUIRE(mixer.track(0) && mixer.track(1));
    const auto& a = mixer.track(0)->analysis;
    const auto& b = mixer.track(1)->analysis;
    REQUIRE(a.kicks && b.kicks);
    CHECK_NEAR(a.intro, 3.15, .012);
    CHECK_NEAR(b.intro, 9.375, .012);
    CHECK_NEAR(a.bpm, 128., .1);
    CHECK_NEAR(b.bpm, 138., .1);
    mixer.play(0);
    mixer.automatic(true);
    mixer.setMixBars(32);
    const auto full = mixer.status().plan;
    CHECK(full.kickLocked && full.bars == 32);
    CHECK_NEAR(full.duration, 60., .04);
    mixer.setMixBars(16);
    mixer.seek(0, .18);
    mixer.mixNow();
    const auto p = mixer.status().plan;
    CHECK(p.kickLocked && p.bars == 16);
    CHECK(p.start >= 19.8 && p.start < 21.8);
    CHECK_NEAR(std::remainder(p.start - 3.15, 60. / 128), 0., .012);
    CHECK_NEAR(p.entry, 9.375, .012);
    CHECK_NEAR(p.duration, 30., .03);
    juce::AudioBuffer<float> block(2, 120);
    int overlap = 0, bothAudible = 0;
    double worst = 0;
    for (int i = 0; i < 3250; ++i)
    {
        mixer.render(block.getArrayOfWritePointers(), 2, 120, 12000);
        const auto s = mixer.status();
        if (! s.fading) continue;
        ++overlap;
        if (block.getMagnitude(0, 0, 120) > .008f && block.getMagnitude(1, 0, 120) > .008f) ++bothAudible;
        const double from = (s.decks[0].seconds - 3.15) * 128 / 60;
        const double to = (s.decks[1].seconds - 9.375) * 138 / 60;
        worst = std::max(worst, std::abs(std::remainder(from - to, 1.)) * 60 / 128);
    }
    CHECK(worst < .012);
    std::printf("    Overlap %.2f s, both audible %.2f s, worst clock difference %.2f ms\n", overlap * .01, bothAudible * .01, worst * 1000);
    CHECK(overlap >= 2995 && bothAudible > 2200);
    CHECK(mixer.status().lead == 1 && ! mixer.status().fading);
}

TEST_CASE("DJ: bass trades first, followed by mids and air with continuous complementary gains")
{
    float low = 0, mid = 0, high = 0;
    for (int i = 0; i <= 100; ++i)
    {
        const auto a = DjMixer::mixBands(i * .01, false), b = DjMixer::mixBands(i * .01, true);
        CHECK_NEAR(a.low + b.low, 1., .0001);
        CHECK_NEAR(a.mid * a.mid + b.mid * b.mid, 1., .0001);
        CHECK_NEAR(a.high * a.high + b.high * b.high, 1., .0001);
        CHECK(b.low >= low && b.mid >= mid && b.high >= high);
        CHECK(b.low - low < .04f && b.mid - mid < .05f && b.high - high < .05f);
        low = b.low; mid = b.mid; high = b.high;
    }
    const auto first = DjMixer::mixBands(.42, true), second = DjMixer::mixBands(.60, true);
    CHECK(first.low > .7f && first.mid < .55f && first.high < .55f);
    CHECK(second.mid > .75f && second.high < .6f);
}

TEST_CASE("DJ: rendered clicks agree across different bass attack times for the full handoff")
{
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    // Hard left and hard right allow the two attacks to be measured in the
    // actual output, including time stretching and EQ, independently of clocks.
    mixer.load(0, danceDeck(.8143, 124, 0, true));
    mixer.load(1, danceDeck(4.2257, 129, 1, true));
    mixer.play(0);
    mixer.seek(0, .25);
    mixer.mixNow();
    const auto p = mixer.status().plan;
    REQUIRE(p.kickLocked && p.bars == 16);
    CHECK_NEAR(p.entry, 4.2257, .001);
    const int frames = static_cast<int>(std::ceil((p.start - 27.5 + p.duration) * 12000));
    juce::AudioBuffer<float> output(2, frames);
    mixer.render(output.getArrayOfWritePointers(), 2, frames, 12000);
    int worst = 0;
    for (int beat = 12; beat <= 52; ++beat)
    {
        const int at = juce::roundToInt((p.start - 27.5 + beat * 60. / 124) * 12000);
        REQUIRE(at > 480 && at + 480 < frames);
        int attack[2]{};
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto* data = output.getReadPointer(ch);
            float strongest = 0;
            for (int i = at - 480; i < at + 480; ++i)
            {
                const float edge = std::abs(data[i] - data[i - 1]);
                if (edge > strongest) { strongest = edge; attack[ch] = i; }
            }
            CHECK(strongest > .02f);
        }
        worst = std::max(worst, std::abs(attack[1] - attack[0]));
    }
    std::printf("    Worst rendered attack difference %.3f ms\n", worst / 12.);
    CHECK(worst <= 12);
}

TEST_CASE("DJ: mid and high matching responds to the local spectrum, independently of manual EQ")
{
    juce::CriticalSection lock;
    DjMixer mixer(lock);
    for (int d = 0; d < 2; ++d)
    {
        auto song = constant(120, .1f);
        song->analysis.level = .1;
        song->spectrumStep = .1;
        song->spectrum.assign(100, {.04f, .04f});
        // The rest of the songs match. Their actual transition regions differ.
        for (int j = 0; j < 30; ++j)
            song->spectrum[static_cast<size_t>(j + (d == 0 ? 60 : 0))] =
                d == 0 ? DjTrack::Spectrum{.02f, .08f} : DjTrack::Spectrum{.08f, .02f};
        mixer.load(d, std::move(song));
    }
    mixer.play(0);
    mixer.seek(0, .6);
    mixer.mixNow();
    const auto p = mixer.status().plan;
    REQUIRE(p.matched);
    const int length = juce::roundToInt(12000 * (p.start - 6. + p.duration * .5));
    juce::AudioBuffer<float> output(2, length);
    mixer.render(output.getArrayOfWritePointers(), 2, length, 12000);
    const auto s = mixer.status();
    REQUIRE(s.fading);
    const auto base = DjMixer::mixBands(s.crossfade, true);
    CHECK(s.mix[1].mid < base.mid * .8f);
    CHECK(s.mix[1].high > base.high * 1.1f);
    CHECK_NEAR(s.mix[1].low, base.low, .0001);
    CHECK_NEAR(s.decks[1].mid, 0., .0001);
    CHECK_NEAR(s.decks[1].high, 0., .0001);
    mixer.render(output.getArrayOfWritePointers(), 2, length, 12000);
    CHECK(! mixer.status().fading);
    CHECK_NEAR(mixer.status().mix[1].mid, 1., .001);
    CHECK_NEAR(mixer.status().mix[1].high, 1., .001);
}

TEST_CASE("DJ: an MP3 that ends a fraction of a second before its declared length still loads")
{
    const auto track = readDjTrack(juce::File(SONORA_TEST_FIXTURES).getChildFile("short_tail.mp3"), true);
    REQUIRE(track);
    CHECK_NEAR(track->analysis.duration, 6., .2);
}
