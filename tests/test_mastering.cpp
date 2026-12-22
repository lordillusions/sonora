#include "TestFramework.h"
#include "devices/native/Mastering.h"
#include "engine/MasteringEdit.h"
#include "engine/MasterScan.h"
#include "engine/MasteringMeters.h"
#include "engine/MasterReference.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"

using namespace sonora;

namespace
{
juce::AudioBuffer<float> tone(float frequency, float gain, bool side = false)
{
    juce::AudioBuffer<float> data(2, 48000);
    for (int i = 0; i < 48000; ++i)
    {
        const float v = gain * (float) std::sin(2 * M_PI * frequency * i / 48000.);
        data.setSample(0, i, v);
        data.setSample(1, i, side ? -v : v);
    }
    return data;
}

void run(devices::DeviceProcessor& processor, juce::AudioBuffer<float>& data, int block = 127)
{
    processor.prepare(48000, block);
    juce::MidiBuffer midi;
    for (int i = 0; i < data.getNumSamples(); i += block)
    {
        juce::AudioBuffer<float> view(data.getArrayOfWritePointers(), 2, i, std::min(block, data.getNumSamples() - i));
        processor.process(view, midi);
    }
}
} // namespace

// The separate-device mastering chain these cases were written for (new chains use Sonora Master, MAS-10).
struct ClassicChain
{
    ClassicChain() { sonora::engine::classicMasterChain() = true; }
    ~ClassicChain() { sonora::engine::classicMasterChain() = false; }
};

TEST_CASE("mastering: ordered inserts, undo, partial chain, linked tone and ALS recall")
{
    const ClassicChain classic;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("recording_set.xml"));
    REQUIRE(loaded);
    auto& song = *loaded.song;
    model::EditHistory history;
    const int main = (int) (song.tracks.size() + song.returns.size());
    const size_t n = song.main.devices.size();
    history.perform(song, engine::masteringEdit(song, main));
    REQUIRE(song.main.devices.size() == n + 4);
    CHECK(song.main.devices[n].type == "SonoraMasterEq");
    CHECK(song.main.devices[n + 1].type == "SonoraMasterBus");
    CHECK(song.main.devices[n + 2].type == "SonoraClipper");
    CHECK(song.main.devices[n + 3].type == "SonoraMasterLimiter");
    CHECK(! engine::masteringEdit(song, main).apply);
    history.undo(song);
    CHECK(song.main.devices.size() == n);
    history.redo(song);
    history.perform(song, model::removeDevice(song, main, song.main.devices[n + 2].id));
    history.perform(song, engine::masteringEdit(song, main));
    REQUIRE(song.main.devices[n + 2].type == "SonoraClipper");
    history.perform(song, engine::masteringEdit(song, 0, 2, 3.5f));
    REQUIRE(! song.tracks[0].devices.empty());
    CHECK_NEAR(song.tracks[0].devices.back().param("HighGain", 0), 3.5, .001);
    devices::BuildContext build;
    auto p = devices::createDevice(song.main.devices[n], build);
    REQUIRE(p);
    p->setParameter(11 * devices::MasterEq::Stride + devices::MasterEq::Gain, -3.25f);
    p->setParameter(devices::MasterEq::Slope + 11, 5);
    p->setParameter(23 * devices::MasterEq::Stride + devices::MasterEq::Shape, devices::MasterEq::AllPass);
    devices::captureDeviceState(song.main.devices[n], p.get());
    auto bus = devices::createDevice(song.main.devices[n + 1], build);
    REQUIRE(bus);
    bus->setParameter(devices::MasterBus::Presence, 2.5f);
    bus->setParameter(devices::MasterBus::Air, -1);
    bus->setParameter(devices::MasterBus::Detail, .75f);
    bus->setParameter(devices::MasterBus::Punch, 1.5f);
    devices::captureDeviceState(song.main.devices[n + 1], bus.get());
    juce::TemporaryFile set(".als");
    REQUIRE(io::saveAls(song, set.getFile()).ok);
    auto again = io::loadAls(set.getFile());
    REQUIRE(again && again.song->main.devices.size() == n + 4);
    CHECK_NEAR(again.song->main.devices[n].param("Band12Gain", 0), -3.25, .001);
    CHECK_NEAR(again.song->main.devices[n].param("Band12Slope", 0), 5, .001);
    CHECK_NEAR(again.song->main.devices[n].param("Band24Type", 0), devices::MasterEq::AllPass, .001);
    CHECK_NEAR(again.song->main.devices[n + 1].param("Presence", 0), 2.5, .001);
    CHECK_NEAR(again.song->main.devices[n + 1].param("Air", 0), -1, .001);
    CHECK_NEAR(again.song->main.devices[n + 1].param("Detail", 0), .75, .001);
    CHECK_NEAR(again.song->main.devices[n + 1].param("BassPunch", 0), 1.5, .001);
    CHECK_NEAR(again.song->tracks[0].devices.back().param("HighOn", 0), 1, .001);
}

TEST_CASE("mastering: eight track links use the assisted EQ responses, persist and undo together")
{
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    auto& song = *loaded.song;
    model::EditHistory history;
    model::ToneGains gains{};
    gains[3] = -1.25f;
    gains[10] = 2.5f;
    const auto n = song.tracks[0].devices.size();
    history.perform(song, engine::distributeTones(song, {3, 10}, gains));
    REQUIRE(song.tracks[0].devices.size() == n + 1);
    REQUIRE(song.tracks[1].devices.size() == 1);
    CHECK_NEAR(song.tracks[0].devices.back().param("LowOn", 1), 0, .001);
    CHECK_NEAR(song.tracks[0].devices.back().param("Point1Gain", 0), -1.25, .001);
    CHECK(! engine::masteringEdit(song, 0, model::toneBands).apply);
    juce::TemporaryFile set(".als");
    REQUIRE(io::saveAls(song, set.getFile()).ok);
    auto again = io::loadAls(set.getFile());
    REQUIRE(again && again.song->tracks.size() == 2 && ! again.song->tracks[1].devices.empty());
    CHECK_NEAR(again.song->tracks[1].devices.back().param("Point8On", 0), 1, .001);
    CHECK_NEAR(again.song->tracks[1].devices.back().param("Point8Gain", 0), 2.5, .001);
    history.undo(song);
    CHECK(song.tracks[0].devices.size() == n);
    CHECK(song.tracks[1].devices.empty());

    engine::MasterPlan plan;
    plan.match = plan.fullChain = true;
    plan.matchGains.fill(3);
    engine::masteringEdit(song, (int) (song.tracks.size() + song.returns.size()), -1, 0, &plan).apply(song);
    devices::MasterEq eq;
    eq.loadFromModel(song.main.devices.front());
    for (int j = 0; j < (int) plan.centres.size(); ++j)
    {
        devices::ToneGroup group;
        const int band = j + model::broadBands;
        group.setParameter(2 * band, 1);
        group.setParameter(2 * band + 1, 3);
        const auto hz = plan.centres[(size_t) j];
        auto audio = tone(hz, .1f);
        run(group, audio);
        const auto f = eq.response(j, 48000);
        CHECK_NEAR(audio.getRMSLevel(0, 24000, 24000) * std::sqrt(2.), .1 * f.magnitudeAt(hz, 48000), .0001);
        for (const double freq : {40., 180., 1000., 7000., 16000.})
            CHECK_NEAR(devices::ToneGroup::filter(band, 48000, 3).magnitudeAt(freq, 48000), f.magnitudeAt(freq, 48000), .0001);
    }
}

TEST_CASE("mastering: cut slopes, band-pass, tilt and all-pass match the displayed transfer")
{
    using E = devices::MasterEq;
    E eq;
    eq.setParameter(E::Stride, 0);
    eq.setParameter(2 * E::Stride, 0);
    eq.setParameter(E::Frequency, 1000);
    eq.setParameter(E::Gain, 6);
    const auto actual = [&](float hz) {
        auto data = tone(hz, .1f);
        run(eq, data);
        const double gain = data.getRMSLevel(0, 24000, 24000) * std::sqrt(2.) / .1;
        CHECK_NEAR(gain, eq.response(0, 48000).magnitudeAt(hz, 48000), .0001);
        return gain;
    };
    for (int shape : {E::LowCut, E::HighCut})
    {
        eq.setParameter(E::Shape, (float) shape);
        double previous = 1;
        for (int slope = 0; slope <= 5; ++slope)
        {
            eq.setParameter(E::Slope, (float) slope);
            CHECK_NEAR(actual(1000), .707, .001);
            const double level = actual(shape == E::LowCut ? 500.f : 2000.f);
            CHECK(level < previous);
            previous = level;
        }
        CHECK(previous < .00002);
    }
    eq.setParameter(E::Shape, E::BandPass);
    CHECK_NEAR(actual(1000), 1., .001);
    CHECK(actual(100) < .15);
    eq.setParameter(E::Shape, E::Tilt);
    CHECK_NEAR(actual(80), std::pow(10., -3. / 20.), .001);
    CHECK_NEAR(actual(10000), std::pow(10., 3. / 20.), .001);
    eq.setParameter(E::Shape, E::AllPass);
    CHECK_NEAR(actual(1000), 1., .001);
    auto phase = tone(1000, .1f);
    run(eq, phase);
    CHECK_NEAR(phase.getSample(0, 24012), -.1, .0001);
}

TEST_CASE("mastering: routed EQ, dynamic cut and linked tone response")
{
    using E = devices::MasterEq;
    E eq;
    eq.setParameter(E::Stride + E::Gain, 6);
    eq.setParameter(E::Stride + E::Channel, 2);
    auto mono = tone(1000, .2f);
    run(eq, mono);
    CHECK_NEAR(mono.getMagnitude(12000, 36000), .2, .001);
    auto side = tone(1000, .2f, true);
    run(eq, side);
    CHECK_NEAR(side.getMagnitude(12000, 36000), .399, .002);
    eq.setParameter(E::Stride + E::Range, -8);
    eq.setParameter(E::Stride + E::Threshold, -40);
    side = tone(1000, .2f, true);
    run(eq, side);
    CHECK(eq.dynamicGain(1) < -7.9f);
    CHECK(side.getMagnitude(12000, 36000) < .17f);
    devices::ToneGroup group;
    group.setParameter(0, 1);
    group.setParameter(1, 6);
    auto bass = tone(40, .2f);
    run(group, bass);
    CHECK(bass.getMagnitude(12000, 36000) > .39f);
    run(group, mono);
    CHECK_NEAR(mono.getMagnitude(12000, 36000), .2, .001);
}

TEST_CASE("mastering: aligned bypass, hard and soft clipping, stereo lookahead limiter")
{
    devices::MasterClipper clip;
    devices::MasterLimiter limit;
    for (devices::DeviceProcessor* p : std::initializer_list<devices::DeviceProcessor*>{&clip, &limit})
    {
        auto a = tone(500, .25f);
        p->setBypassed(true);
        run(*p, a);
        CHECK_NEAR(a.getSample(0, p->latencySamples() + 24), .25, .00001);
        p->setBypassed(false);
        a = tone(500, .25f);
        run(*p, a);
        CHECK_NEAR(a.getSample(0, p->latencySamples() + 24), .25, .00001);
    }
    auto loud = tone(500, 2);
    run(clip, loud);
    CHECK_NEAR(loud.getMagnitude(1000, 40000), 1, .0001);
    auto soft = tone(500, 1);
    clip.setParameter(devices::MasterClipper::Knee, 100);
    run(clip, soft);
    CHECK_NEAR(soft.getMagnitude(1000, 40000), .75, .002);
    loud = tone(1000, 2);
    loud.applyGain(1, 0, 48000, .25f);
    limit.setParameter(devices::MasterLimiter::Ceiling, -2);
    run(limit, loud);
    CHECK_NEAR(loud.getMagnitude(0, 48000), .79433, .001);
    CHECK_NEAR(loud.getMagnitude(1, 0, 48000), .19858, .001);
    dsp::LoudnessMeter meter;
    meter.process(loud.getReadPointer(0), loud.getReadPointer(1), 48000);
    CHECK(meter.truePeakDb() < -1.95f);
    CHECK(limit.reduction.load() > 7.9f);
    CHECK(limit.briefPeakWeight() < .01f);
    for (int block : {64, 511})
    {
        auto isolated = tone(500, 1.f);
        isolated.setSample(0, 12000, 1.8f);
        run(limit, isolated, block);
        CHECK(limit.briefPeakWeight() > .95f);
    }
}

TEST_CASE("mastering: bus tone preserves sub, lifts treble sustains and backs off on attacks")
{
    using Bus = devices::MasterBus;
    Bus bus;
    auto neutral = tone(12000, .1f);
    const auto input = neutral;
    run(bus, neutral);
    neutral.addFrom(0, 0, input, 0, 0, 48000, -1.f);
    CHECK(neutral.getMagnitude(0, 0, 48000) <= 0.f);
    bus.setParameter(Bus::Presence, 3);
    bus.setParameter(Bus::Air, 3);
    bus.setParameter(Bus::Detail, 2);
    auto bass = tone(55, .2f, true);
    run(bus, bass);
    CHECK_NEAR(bass.getRMSLevel(0, 24000, 24000), .2 / std::sqrt(2.), .001);
    auto pad = tone(700, .01f);
    run(bus, pad);
    const float quiet = pad.getRMSLevel(0, 24000, 24000) / .01f;
    pad = tone(700, .6f);
    run(bus, pad);
    CHECK(pad.getRMSLevel(0, 24000, 24000) / .6f > 1.25f * quiet);
    auto air = input;
    run(bus, air);
    const auto lift = [&](int offset, int count) {
        return 20 * std::log10(air.getRMSLevel(0, offset, count) / input.getRMSLevel(0, offset, count));
    };
    CHECK_NEAR(lift(24, 120), 6, .25);
    CHECK_NEAR(lift(24000, 24000), 8, .4);
    auto again = input;
    run(bus, again, 512);
    again.addFrom(0, 0, air, 0, 0, 48000, -1.f);
    CHECK(again.getMagnitude(0, 0, 48000) < .000001f);
    bus.setBypassed(true);
    auto bypass = input;
    run(bus, bypass);
    bypass.addFrom(0, 0, input, 0, 0, 48000, -1.f);
    CHECK(bypass.getMagnitude(0, 0, 48000) <= 0.f);
}

TEST_CASE("mastering: bass punch increases attack contrast without lifting sustained notes or treble")
{
    using Bus = devices::MasterBus;
    Bus bus;
    CHECK_NEAR(bus.getParameter(Bus::Punch), 0, 0);
    bus.setParameter(Bus::Punch, 1.5f);
    auto input = tone(60, .3f, true);
    input.applyGain(24000, 24000, .35f);
    auto shaped = input;
    run(bus, shaped);
    const auto change = [&](int start, int count) {
        return 20 * std::log10(shaped.getRMSLevel(0, start, count) / input.getRMSLevel(0, start, count));
    };
    CHECK(change(500, 1600) > .6f);
    CHECK_NEAR(change(16000, 8000), 0, .12);
    CHECK(change(25000, 1800) < -.35f);
    auto repeat = input;
    run(bus, repeat, 512);
    repeat.addFrom(0, 0, shaped, 0, 0, 48000, -1.f);
    CHECK(repeat.getMagnitude(0, 0, 48000) < 1.e-6f);
    shaped.addFrom(0, 0, shaped, 1, 0, 48000);
    CHECK(shaped.getMagnitude(0, 0, 48000) < 1.e-6f);
    auto highs = tone(7000, .3f);
    run(bus, highs);
    CHECK_NEAR(highs.getRMSLevel(0, 480, 2400), .3 / std::sqrt(2.), .0002);
}

TEST_CASE("mastering: stronger punch adds weight to the bass attack without raising the sustained level")
{
    using Bus = devices::MasterBus;
    Bus bus;
    auto original = tone(60, .3f);
    auto revised = original;
    bus.setParameter(Bus::Punch, 1.18f);
    run(bus, original);
    bus.setParameter(Bus::Punch, 2.36f);
    run(bus, revised);
    const auto difference = [&](int offset, int count) {
        return 20 * std::log10(revised.getRMSLevel(0, offset, count) / original.getRMSLevel(0, offset, count));
    };
    CHECK(difference(35 * 48, 52 * 48) > .25f);
    CHECK_NEAR(difference(24000, 24000), 0, .05);
}

TEST_CASE("mastering: stereo image excludes bass and distinguishes mono, side and hard pan")
{
    auto power = [](float frequency, bool side, bool pan) {
        auto data = tone(frequency, .5f, side);
        if (pan) data.clear(1, 0, 48000);
        engine::MasterSpectrum spectrum;
        spectrum.prepare(48000);
        spectrum.push(data.getReadPointer(0), data.getReadPointer(1), 48000);
        return spectrum.profile().image;
    };
    const auto mono = power(1200, false, false);
    const auto side = power(1200, true, false);
    const auto left = power(1200, false, true);
    CHECK(mono[0] > .1f && mono[1] < 1.e-6f);
    CHECK(side[1] > .1f && side[0] < 1.e-6f);
    CHECK_NEAR(left[0], left[1], .00001);
    CHECK_NEAR(left[0] * 4, mono[0], .00001);
    CHECK(power(55, false, false)[0] < 1.e-6f);
}

TEST_CASE("mastering: stereo FFT includes antiphase bass, normalization respects peak headroom")
{
    auto data = tone(80, .5f, true);
    engine::MasterSpectrum spectrum;
    spectrum.prepare(48000);
    spectrum.push(data.getReadPointer(0), data.getReadPointer(1), 48000);
    CHECK(spectrum.profile().energy[0] > .1f);
    CHECK(spectrum.profile().energy[1] < .001f);
    CHECK_NEAR(engine::spotifyGain(-20, -5), 4, .001);
    CHECK_NEAR(engine::spotifyGain(-10, -.3f), -4, .001);
    CHECK_NEAR(engine::spotifyGain(-200, -200), 0, .001);
    dsp::LoudnessMeter meter;
    for (int i = 0; i < 12; ++i) meter.process(data.getReadPointer(0), data.getReadPointer(1), 48000);
    const float before = meter.integrated();
    data.clear();
    for (int i = 0; i < 12; ++i) meter.process(data.getReadPointer(0), data.getReadPointer(1), 48000);
    CHECK_NEAR(meter.integrated(), before, .1);
}

TEST_CASE("mastering: file reference, transport, seek and smooth monitor-only A/B")
{
    juce::TemporaryFile file(".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out = file.getFile().createOutputStream();
        auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(tone(1000, .5f), 0, 48000));
    }
    juce::CriticalSection lock;
    engine::ReferencePlayer player(lock);
    std::atomic<bool> cancel{false};
    player.install(engine::MasterReference::read(file.getFile(), cancel));
    REQUIRE(player.file());
    CHECK(player.file()->lufs > -10 && player.file()->lufs < -4);
    CHECK(player.file()->profile.energy[1] > .1f);
    juce::AudioBuffer<float> main(2, 4800);
    main.clear();
    player.active = true;
    player.selected = true;
    player.seek = .5f;
    player.render(main.getArrayOfWritePointers(), 2, 4800, 48000, false);
    CHECK_NEAR(main.getMagnitude(0, 4800), 0, .0001);
    player.trimDb = -6;
    player.render(main.getArrayOfWritePointers(), 2, 4800, 48000, true);
    CHECK_NEAR(player.progress.load(), .6, .001);
    CHECK_NEAR(main.getMagnitude(4000, 800), .25, .002);
    main.clear();
    player.selected = false;
    player.render(main.getArrayOfWritePointers(), 2, 4800, 48000, true);
    CHECK_NEAR(main.getMagnitude(500, 4300), 0, .0001);
}

TEST_CASE("mastering: 30-band stereo analyzer and per-pass track classification")
{
    engine::MasterAnalyzer analyzer;
    engine::TrackBandMeter meter;
    uint32_t pass = 0;
    for (int index : {2, 16, 26})
    {
        analyzer.prepare(48000);
        auto data = tone(engine::AnalyzerLevels::centres[(size_t) index], .5f, true);
        analyzer.push(data.getReadPointer(0), data.getReadPointer(1), 48000);
        auto read = analyzer.levels();
        CHECK(std::max_element(read.bands.begin(), read.bands.end()) - read.bands.begin() == index);
        CHECK_NEAR(read.bands[(size_t) index], .125, .006);
        CHECK_NEAR(read.rms[0], .125, .006);
        CHECK_NEAR(read.peak[1], .5, .007);
        meter.listen(++pass);
        CHECK(meter.suggestion(pass) < 0);
        meter.push(data.getReadPointer(0), data.getReadPointer(1), 48000, 48000);
        CHECK(meter.suggestion(pass) == (int) pass - 1);
        meter.listen(0);
    }
    auto silence = tone(60, 0);
    meter.listen(++pass);
    meter.push(silence.getReadPointer(0), silence.getReadPointer(1), 48000, 48000);
    CHECK(meter.suggestion(pass) < 0);
    auto bass = tone(60, .5f), high = tone(10000, .5f);
    meter.listen(++pass);
    meter.push(bass.getReadPointer(0), high.getReadPointer(0), 48000, 48000);
    CHECK(meter.suggestion(pass) < 0);
}

TEST_CASE("mastering: reference balance, bounded drive, raw presets and reversible distribution")
{
    engine::MasterProfile main, ref;
    main.energy = {.8f, .15f, .05f};
    ref.energy = {.3f, .5f, .2f};
    ref.audible = main.audible = 100;
    for (const auto& style : engine::masterStyles)
    {
        const auto plan = engine::masterPlan(style, -2, -24, -1, -.2f, &main, &ref);
        CHECK(plan.eq[0] < -1 && plan.eq[0] >= -2);
        CHECK(plan.eq[1] > 1 && plan.eq[2] <= 2);
        CHECK(plan.bus[4] < 100);
        CHECK_NEAR(plan.clip[0] + plan.limiter[0], 1, .001);
        CHECK_NEAR(plan.limiter[1], -2.1, .001);
        const auto neutral = engine::masterPlan(style, -1);
        CHECK_NEAR(neutral.eq[0], style.bass, .001);
        CHECK_NEAR(neutral.bus[4], style.width, .001);
    }
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    auto& song = *loaded.song;
    const auto before = song.tracks[0].devices.size();
    model::EditHistory history;
    history.perform(song, engine::distributeTones(song, {0, 2, 2}, {1, 0, -1}));
    REQUIRE(song.tracks[0].devices.size() == before + 1);
    CHECK_NEAR(song.tracks[0].devices.back().param("LowGain", 0), 1, .001);
    CHECK_NEAR(song.tracks[1].devices.back().param("HighGain", 0), -1, .001);
    CHECK(! engine::distributeTones(song, {0, 1}, {}).apply);
    history.undo(song);
    CHECK(song.tracks[0].devices.size() == before);
    CHECK(song.tracks[1].devices.empty());
}

TEST_CASE("mastering: 24-band EQ timing, side filter, compressor, parallel clip and variable attack")
{
    using E = devices::MasterEq;
    E eq;
    eq.setParameter(23 * E::Stride, 1);
    eq.setParameter(23 * E::Stride + E::Range, -6);
    eq.setParameter(23 * E::Stride + E::Threshold, -36);
    eq.setParameter(E::Timing + 46, 1);
    auto data = tone(1000, .4f);
    run(eq, data);
    CHECK(eq.dynamicGain(23) < -5.9f);
    devices::MasterBus bus;
    bus.setParameter(devices::MasterBus::MonoHz, 150);
    auto side = tone(35, .5f, true);
    run(bus, side);
    CHECK(side.getMagnitude(12000, 24000) < .035f);
    data = tone(35, .5f);
    run(bus, data);
    CHECK_NEAR(data.getMagnitude(12000, 24000), .5, .001);
    bus.setParameter(devices::MasterBus::Ratio, 2);
    bus.setParameter(devices::MasterBus::Threshold, -20);
    data = tone(1000, .5f);
    run(bus, data);
    CHECK(bus.reduction.load() > 5);
    devices::MasterClipper clip;
    clip.setParameter(devices::MasterClipper::Knee, 80);
    clip.setParameter(devices::MasterClipper::Curve, 1);
    clip.setParameter(devices::MasterClipper::Drive, 6);
    clip.setParameter(devices::MasterClipper::Mix, 0);
    data = tone(500, .8f);
    run(clip, data);
    CHECK_NEAR(data.getMagnitude(12000, 24000), .8, .001);
    clip.setParameter(devices::MasterClipper::Mix, 100);
    clip.setParameter(devices::MasterClipper::Trim, -6);
    run(clip, data);
    CHECK(data.getMagnitude(12000, 24000) < .50f);
    for (float look : {.25f, 1.5f, 5.f})
    {
        devices::MasterLimiter limiter;
        limiter.setParameter(devices::MasterLimiter::Lookahead, look);
        data.clear();
        data.setSample(0, 1500, 2);
        data.setSample(1, 1500, .5f);
        run(limiter, data, 37);
        CHECK(limiter.latencySamples() == 248);
        CHECK_NEAR(data.getSample(0, 1748), .89125, .001);
        CHECK_NEAR(data.getSample(1, 1748), .22281, .001);
    }
}

TEST_CASE("mastering: spectral matching is independent of level, regularized and reacts to tilt")
{
    engine::MasterProfile input, ref;
    input.audible = ref.audible = 120;
    input.mean.fill(.01f);
    ref.mean.fill(.1f);
    for (auto gain : engine::matchSpectrum(input, ref, 48000)) CHECK_NEAR(gain, 0, .0001);
    for (size_t i = 0; i < ref.mean.size(); ++i)
        ref.mean[i] = i < 50 ? .2f : i > 140 ? .02f : .1f;
    const auto bands = engine::matchSpectrum(input, ref, 44100);
    CHECK(bands.front() > 2);
    CHECK(bands.back() < -2);
    for (auto gain : bands) CHECK(std::abs(gain) <= 5);
    ref.mean.fill(0);
    for (auto gain : engine::matchSpectrum(input, ref, 48000)) CHECK_NEAR(gain, 0, .0001);
    const auto free = engine::masterPlan(engine::masterStyles[1], 0, -9, -2, .5f, &input, nullptr, true);
    CHECK(free.limiter[0] + free.clip[0] > 0);
    CHECK_NEAR(free.limiter[1], 0, .0001);
    const auto matched = engine::masterPlan(engine::masterStyles[1], -.4f, -18, -6, .5f, &input, &ref, true, -15);
    CHECK_NEAR(matched.limiter[0] + matched.clip[0], 3, .0001);
    CHECK_NEAR(matched.limiter[1], -.4, .0001);
}

TEST_CASE("mastering: A/B aligns the pre-master signal and matches integrated levels without boosting")
{
    using AB = engine::MasterComparison;
    auto trims = AB::matching(-20, -14, -7, -1);
    CHECK(trims.ready);
    CHECK_NEAR(trims.before, 0, .001);
    CHECK_NEAR(trims.after, -6, .001);
    const auto reverse = AB::matching(-9, -13, 1, -.2f);
    CHECK(reverse.before < -3.9f && reverse.after <= 0);
    CHECK(! AB::matching(-200, -9, -200, -1).ready);
    devices::ToneGroup upstream;
    devices::MasterClipper clip;
    devices::MasterLimiter limiter;
    limiter.prepare(48000, 512);
    engine::MasterTap tap;
    tap.prepare({&upstream, &clip, &limiter}, 512);
    CHECK(tap.first == &clip);
    const int latency = clip.latencySamples() + limiter.latencySamples();
    CHECK(tap.delay.delay() == latency);
    juce::AudioBuffer<float> block(2, 512);
    block.clear();
    block.setSample(0, 9, .4f);
    tap.capture(block, 512);
    CHECK_NEAR(tap.before.getSample(0, 9 + latency), .4, .00001);
    CHECK_NEAR(block.getSample(0, 9), .4, .00001);

    AB compare;
    auto dry = tone(1000, .1f);
    auto wet = tone(1000, .19952623f);
    dsp::LoudnessMeter a, b;
    compare.select(AB::Before, {});
    compare.render(wet.getArrayOfWritePointers(), 2, dry, 48000, 48000);
    CHECK_NEAR(wet.getMagnitude(1000, 47000), .199526, .0001);
    compare.select(AB::Before, trims);
    compare.render(wet.getArrayOfWritePointers(), 2, dry, 48000, 48000);
    a.process(wet.getReadPointer(0) + 1000, wet.getReadPointer(1) + 1000, 47000);
    compare.select(AB::After, trims);
    wet = tone(1000, .19952623f);
    compare.render(wet.getArrayOfWritePointers(), 2, dry, 48000, 48000);
    b.process(wet.getReadPointer(0) + 1000, wet.getReadPointer(1) + 1000, 47000);
    CHECK_NEAR(a.integrated(), b.integrated(), .01);
    CHECK_NEAR(wet.getMagnitude(0, 48000), .1, .0001);
    compare.select(AB::Direct, {});
    wet = tone(1000, .19952623f);
    compare.render(wet.getArrayOfWritePointers(), 2, dry, 48000, 48000);
    CHECK_NEAR(wet.getMagnitude(1000, 47000), .199526, .0001);
    CHECK_NEAR(dry.getMagnitude(0, 48000), .1, .0001);
}
