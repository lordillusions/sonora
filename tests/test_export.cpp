// Export / bounce: offline render through the real engine into WAV / AIFF / FLAC / MP3 / Ogg, stems, normalize, mono, tails, cancel.

#include "TestFramework.h"
#include "devices/DeviceFactory.h"
#include "devices/native/Utility.h"
#include "engine/AudioEngine.h"
#include "engine/MasteringEdit.h"
#include "engine/MasterScan.h"
#include "engine/Exporter.h"
#include "io/als/AlsReader.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"

#include <juce_audio_formats/juce_audio_formats.h>

using namespace sonora;

namespace
{
struct ExportRig
{
    juce::ScopedJuceInitialiser_GUI gui;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine engine{host, midi};
    io::AlsLoadResult loaded;
    juce::File dir;

    ExportRig()
    {
        loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml")); // a MIDI clip plays at beats 4..12
        REQUIRE(loaded);
        engine.loadSong(*loaded.song);
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_export_test");
        dir.deleteRecursively();
        REQUIRE(dir.createDirectory());
    }
    ~ExportRig() { dir.deleteRecursively(); }

    engine::ExportResult run(const engine::ExportOptions& options, bool cancelled = false)
    {
        engine::Exporter exporter(engine, *loaded.song);
        std::atomic<float> progress{0.0f};
        std::atomic<bool> cancel{cancelled};
        REQUIRE(engine.beginOffline());
        auto result = exporter.run(options, progress, cancel);
        engine.endOffline();
        return result;
    }
};

struct FileInfo
{
    int channels = 0;
    juce::int64 frames = 0;
    double sampleRate = 0;
    float peak = 0;
    float peakInFirstSeconds = 0; // before the first note at beat 4
};

FileInfo inspect(const juce::File& file, double silentUntilSeconds = 1.5)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    FileInfo info;
    if (reader == nullptr)
        return info;
    info.channels = (int) reader->numChannels;
    info.frames = reader->lengthInSamples;
    info.sampleRate = reader->sampleRate;
    juce::AudioBuffer<float> all(info.channels, (int) info.frames);
    reader->read(&all, 0, (int) info.frames, 0, true, true);
    info.peak = all.getMagnitude(0, (int) info.frames);
    info.peakInFirstSeconds = all.getMagnitude(0, 0, std::min((int) info.frames, (int) (silentUntilSeconds * info.sampleRate)));
    return info;
}
} // namespace

// The separate-device mastering chain these cases were written for (new chains use Sonora Master, MAS-10).
struct ClassicChain
{
    ClassicChain() { sonora::engine::classicMasterChain() = true; }
    ~ClassicChain() { sonora::engine::classicMasterChain() = false; }
};

TEST_CASE("export: the default range ends on the bar after the last clip")
{
    ExportRig rig;
    CHECK_NEAR(engine::Exporter::arrangementEndBeat(*rig.loaded.song), 12.0, 1e-9);
    model::Song empty;
    CHECK_NEAR(engine::Exporter::arrangementEndBeat(empty), 4.0, 1e-9);
}

TEST_CASE("export: Main mix renders the exact range length with silence before the clip and sound after it")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.startBeat = 0.0;
    o.endBeat = 16.0; // 7.5 s at 128 BPM; the MIDI clip starts at beat 4 = 1.875 s
    o.destination = rig.dir.getChildFile("mix.wav");
    o.bitDepth = 24;
    const auto r = rig.run(o);
    REQUIRE(r.ok);
    REQUIRE(r.files.size() == 1);
    const auto info = inspect(o.destination);
    CHECK(info.channels == 2);
    const double expectedFrames = 16.0 * 60.0 / 128.0 * rig.engine.sampleRate();
    CHECK(std::abs((double) info.frames - expectedFrames) <= 2.0);
    CHECK(info.peakInFirstSeconds < 1.0e-4f);
    CHECK(info.peak > 0.01f);
    CHECK_NEAR(r.seconds, 7.5, 0.01);
    CHECK(r.truePeakDb > -60.0f);
    CHECK(r.samplePeakDb <= r.truePeakDb + 0.01f);
    CHECK_NEAR(rig.engine.transport().positionBeats(), 0.0, 1e-9); // the transport is back where it was
}

TEST_CASE("export: Stutter produces identical repeated 32-bit bounces on the same engine")
{
    ExportRig rig;
    auto& song = *rig.loaded.song;
    auto& notes = song.tracks[0].arrangementClips[0].notes;
    REQUIRE(! notes.empty());
    notes.resize(1);
    notes.front().duration = 7;
    auto stutter = devices::nativeDeviceModel("SonoraStutter");
    for (auto& param : stutter.parameters)
    {
        if (param.path == "Auto") param.value = 1;
        if (param.path == "AutoPreset") param.value = 5; // Glitch includes randomized Shatter grains
    }
    song.main.devices = {stutter};
    rig.engine.loadSong(song);
    engine::ExportOptions options;
    options.startBeat = 4;
    options.endBeat = 12;
    options.bitDepth = 32;
    options.dither = false;
    auto render = [&](const char* name) {
        options.destination = rig.dir.getChildFile(name);
        REQUIRE(rig.run(options).ok);
        REQUIRE(inspect(options.destination).peak > 0.001f);
        juce::MemoryBlock data;
        REQUIRE(options.destination.loadFileAsData(data));
        return data;
    };
    const auto first = render("first.wav");
    CHECK(first == render("again.wav"));
    song.main.devices.clear();
    rig.engine.loadSong(song);
    CHECK(first != render("dry.wav"));
}

TEST_CASE("export: start offset, tail, normalize, mono, 16-bit FLAC and AIFF")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.startBeat = 4.0;
    o.endBeat = 8.0;
    o.tailSeconds = 1.0;
    o.normalize = true;
    o.mono = true;
    o.bitDepth = 16;
    o.format = engine::ExportFormat::Flac;
    o.destination = rig.dir.getChildFile("loud");
    auto r = rig.run(o);
    REQUIRE(r.ok);
    REQUIRE(r.files.size() == 1);
    CHECK(r.files[0].file.getFileExtension() == ".flac");
    auto info = inspect(r.files[0].file, 0.0);
    CHECK(info.channels == 1);
    const double expected = (4.0 * 60.0 / 128.0 + 1.0) * rig.engine.sampleRate();
    CHECK(std::abs((double) info.frames - expected) <= 2.0);
    CHECK(info.peak > 0.97f); // normalised to full scale (dither may nudge the last bit)
    CHECK(info.peak <= 1.0f);

    o.format = engine::ExportFormat::Aiff;
    o.normalize = false;
    o.mono = false;
    o.bitDepth = 24;
    o.destination = rig.dir.getChildFile("aiff");
    r = rig.run(o);
    REQUIRE(r.ok);
    info = inspect(r.files[0].file, 0.0);
    CHECK(r.files[0].file.getFileExtension() == ".aif");
    CHECK(info.channels == 2);
    CHECK(info.peak > 0.001f);
}

TEST_CASE("export: stems write one file per track and return, only the playing track has sound, the folder is named safely")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.target = engine::ExportTarget::AllTracks;
    o.startBeat = 0.0;
    o.endBeat = 12.0;
    o.destination = rig.dir.getChildFile("stems");
    o.baseName = "My: Song";
    const auto r = rig.run(o);
    REQUIRE(r.ok);
    REQUIRE(r.files.size() == 3); // 1-Synth, 2-Midi, A-Reverb (not Main)
    CHECK(r.files[0].name == "1-Synth");
    CHECK(r.files[0].file.getFileName() == "My- Song - 01 1-Synth.wav");
    CHECK(inspect(r.files[0].file).peak > 0.01f);
    CHECK(inspect(r.files[1].file).peak < 1.0e-5f);
    CHECK(inspect(r.files[2].file).frames == inspect(r.files[0].file).frames); // all stems have the same length
}

TEST_CASE("export: one track, an empty range and a cancelled run fail cleanly without leaving files")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.target = engine::ExportTarget::SingleTrack;
    o.trackIndex = 0;
    o.endBeat = 8.0;
    o.destination = rig.dir.getChildFile("one.wav");
    auto r = rig.run(o);
    REQUIRE(r.ok);
    CHECK(r.files[0].name == "1-Synth");

    o.trackIndex = 99;
    CHECK(! rig.run(o).ok);

    o.trackIndex = 0;
    o.endBeat = 0.0;
    r = rig.run(o);
    CHECK(! r.ok);
    CHECK(r.error.find("empty") != std::string::npos);

    o.endBeat = 8.0;
    o.destination = rig.dir.getChildFile("cancelled.wav");
    r = rig.run(o, true);
    CHECK(! r.ok);
    CHECK(r.cancelled);
    CHECK(! o.destination.existsAsFile());
}

TEST_CASE("export: auto tail stops after the sound has died away")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.endBeat = 12.0; // the note ends inside the range; the reverb return rings on
    o.autoTail = true;
    o.destination = rig.dir.getChildFile("auto.wav");
    const auto r = rig.run(o);
    REQUIRE(r.ok);
    const double rangeSeconds = 12.0 * 60.0 / 128.0;
    CHECK(r.seconds >= rangeSeconds - 0.01);
    CHECK(r.seconds < rangeSeconds + 30.0 - 0.01); // gave up before the 30 s limit
}

TEST_CASE("export: MP3 CBR and Vorbis VBR round-trip at different bitrates, stereo and mono")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.startBeat = 4.0;
    o.endBeat = 10.0;
    o.tailSeconds = 0.25;
    o.normalize = true;
    for (const auto format : {engine::ExportFormat::Mp3, engine::ExportFormat::Ogg})
    {
        o.format = format;
        o.destination = rig.dir.getChildFile("mix");
        const bool mp3 = format == engine::ExportFormat::Mp3;
        juce::int64 lowSize = 0;
        for (int kbps : {96, 320, 192})
        {
            o.bitrateKbps = kbps;
            o.mono = kbps == 192;
            const auto result = rig.run(o);
            REQUIRE(result.ok);
            REQUIRE(result.files.size() == 1);
            const auto file = result.files.front().file;
            CHECK(file.getFileExtension() == (mp3 ? ".mp3" : ".ogg"));
            const auto info = inspect(file);
            REQUIRE(info.channels == (o.mono ? 1 : 2));
            CHECK_NEAR(info.sampleRate, rig.engine.sampleRate(), 0.1);
            CHECK_NEAR((double) info.frames / info.sampleRate, 3.0625, mp3 ? 0.09 : 0.001);
            CHECK(info.peak > 0.6f);
            if (mp3)
                CHECK_NEAR((double) file.getSize() * 8.0 / result.seconds / 1000.0, (double) kbps, 10.0);
            if (kbps == 96) lowSize = file.getSize();
            if (kbps == 320) CHECK(file.getSize() > lowSize);
        }
    }
}

TEST_CASE("export: compressed stems, single track and rejected bitrate leave existing audio intact")
{
    ExportRig rig;
    engine::ExportOptions o;
    o.startBeat = 4;
    o.endBeat = 6;
    o.format = engine::ExportFormat::Ogg;
    o.target = engine::ExportTarget::AllTracks;
    o.destination = rig.dir.getChildFile("stems");
    const auto stems = rig.run(o);
    REQUIRE(stems.ok);
    REQUIRE(stems.files.size() == 3);
    for (const auto& stem : stems.files)
    {
        CHECK(stem.file.hasFileExtension("ogg"));
        CHECK(inspect(stem.file).frames > 0);
    }

    o.target = engine::ExportTarget::SingleTrack;
    o.trackIndex = 0;
    o.format = engine::ExportFormat::Mp3;
    o.destination = rig.dir.getChildFile("track.mp3");
    REQUIRE(rig.run(o).ok);
    CHECK(inspect(o.destination).peak > 0.01f);
    const auto size = o.destination.getSize();
    o.bitrateKbps = 111;
    CHECK(! rig.run(o).ok);
    CHECK(o.destination.getSize() == size);
}

TEST_CASE("mastering: compensated Main export excludes the playing reference")
{
    ExportRig rig;
    auto& song = *rig.loaded.song;
    const int main = (int) (song.tracks.size() + song.returns.size());
    engine::masteringEdit(song, main).apply(song);
    rig.engine.loadSong(song);
    auto ref = std::make_unique<engine::MasterReference>();
    ref->rate = 48000;
    ref->audio.setSize(2, 48000);
    for (int c = 0; c < 2; ++c) std::fill_n(ref->audio.getWritePointer(c), 48000, .75f);
    rig.engine.reference().install(std::move(ref));
    rig.engine.reference().active = true;
    rig.engine.reference().selected = true;
    engine::ExportOptions options;
    options.startBeat = 0;
    options.endBeat = 16;
    options.destination = rig.dir.getChildFile("master.wav");
    auto result = rig.run(options);
    REQUIRE(result.ok);
    const auto info = inspect(options.destination);
    CHECK_NEAR((double) info.frames, 7.5 * rig.engine.sampleRate(), 2);
    CHECK(info.peakInFirstSeconds < .0001f);
    CHECK(info.peak > .01f);
    CHECK_NEAR(rig.engine.reference().progress.load(), 0, .0001);
}

TEST_CASE("mastering: preset apply and undo reach running devices without losing IDs or user bands")
{
    const ClassicChain classic;
    ExportRig rig;
    auto& song = *rig.loaded.song;
    const int main = (int) (song.tracks.size() + song.returns.size());
    engine::masteringEdit(song, main, -2).apply(song);
    auto& eq = song.main.devices.back();
    const int id = eq.id;
    for (auto& p : eq.parameters)
        if (p.path == "Band24Gain") p.value = -3.5;
    eq.enabled = false;
    rig.engine.loadSong(song);
    const auto plan = engine::masterPlan(engine::masterStyles[2], -2);
    model::EditHistory history;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &plan));
    rig.engine.updateTrackDevices(main, song);
    auto& processors = rig.engine.latestGraph()->nodes[(size_t) main].processorForModelDevice;
    REQUIRE(processors.size() == 4);
    CHECK(! processors.front()->isBypassed());
    CHECK_NEAR(processors[0]->getParameter(3), plan.eq[0], .001);
    CHECK_NEAR(processors[1]->getParameter(1), plan.bus[1], .001);
    CHECK_NEAR(processors[2]->getParameter(2), plan.clip[2], .001);
    CHECK_NEAR(processors[3]->getParameter(1), plan.limiter[1], .001);
    CHECK_NEAR(song.main.devices[0].param("Band24Gain", 0), -3.5, .001);
    CHECK(song.main.devices[0].id == id);
    history.undo(song);
    rig.engine.updateTrackDevices(main, song);
    REQUIRE(processors.size() == 1);
    CHECK(processors[0]->isBypassed());
    CHECK_NEAR(processors[0]->getParameter(3), 0, .001);
    history.redo(song);
    rig.engine.updateTrackDevices(main, song);
    REQUIRE(processors.size() == 4);
    CHECK_NEAR(processors[0]->getParameter(3), plan.eq[0], .001);
}

TEST_CASE("mastering: offline whole Arrangement, reference match, output recheck, cancel and export isolation")
{
    const ClassicChain classic;
    ExportRig rig;
    auto& song = *rig.loaded.song;
    const int main = (int) (song.tracks.size() + song.returns.size());
    std::atomic<bool> cancel{false};
    std::atomic<float> progress{0};
    const auto scan = [&](const engine::MasterScanRequest& request) {
        REQUIRE(rig.engine.beginOffline());
        auto result = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        return result;
    };
    // Extend the looping clip well beyond the quick six-second scan.
    song.tracks[0].arrangementClips.front().currentEnd = 28;
    rig.engine.loadSong(song);
    rig.engine.transport().setLoop(true, 4, 1);
    rig.engine.transport().setPosition(5);
    rig.engine.transport().beginBlock();
    auto first = scan({});
    REQUIRE(first.error.empty());
    CHECK_NEAR(first.output.integratedSeconds, 28.0 * 60 / 128, .002);
    CHECK_NEAR(first.output.integratedLufs, first.output.beforeLufs, .01);
    CHECK(first.suggestions.size() == song.tracks.size());
    CHECK(first.suggestions[0] >= 0);
    CHECK(first.suggestions[1] == -1);
    CHECK(rig.engine.transport().loopEnabled());
    CHECK_NEAR(rig.engine.transport().positionBeats(), 5, .001);
    CHECK_NEAR(progress.load(), 1, .001);
    CHECK(song.main.devices.empty());
    engine::MasterScanRequest request;
    request.match = true;
    CHECK(! scan(request).error.empty());
    request.reference = first.output.profile;
    request.targetLufs = first.output.integratedLufs + 4;
    request.ceiling = -1;
    for (size_t i = 0; i < 75; ++i) request.reference.mean[i] *= 2;
    auto result = scan(request);
    REQUIRE(result.error.empty());
    CHECK_NEAR(result.output.integratedLufs, request.targetLufs, .3);
    CHECK(result.output.truePeakDb < -.95f);
    CHECK_NEAR(result.output.beforeLufs, first.output.integratedLufs, .1);
    CHECK(result.plan.match);
    CHECK(result.plan.matchGains[1] > .1f);
    CHECK(song.main.devices.empty());
    model::EditHistory history;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &result.plan));
    rig.engine.updateTrackDevices(main, song);
    REQUIRE(song.main.devices.size() == 2);
    CHECK(song.main.devices.front().type == "SonoraMasterEq");
    CHECK_NEAR(song.main.devices.front().param("Band8Hz", 0), 11500, .1);
    CHECK(song.main.devices.back().type == "SonoraMasterLimiter");
    using AB = engine::MasterComparison;
    rig.engine.monitor().comparison.select(AB::Before, {-16, -30, true});
    auto confirmed = scan({});
    CHECK_NEAR(confirmed.output.integratedLufs, result.output.integratedLufs, .1);
    CHECK_NEAR(confirmed.output.beforeLufs, first.output.integratedLufs, .1);
    engine::ExportOptions options;
    options.endBeat = 28;
    options.destination = rig.dir.getChildFile("master-check.wav");
    auto exported = rig.run(options);
    REQUIRE(exported.ok);
    CHECK_NEAR(exported.integratedLufs, result.output.integratedLufs, .12);
    cancel = true;
    auto cancelled = scan(request);
    CHECK(! cancelled.plan.match);
    CHECK(cancelled.output.integratedLufs < -70);
    CHECK(rig.engine.transport().loopEnabled());
    CHECK(! rig.engine.offlineActive());
    history.undo(song);
    CHECK(song.main.devices.empty());
}

TEST_CASE("mastering: reference matching keeps partial Main chains and rechecks the committed result")
{
    const ClassicChain classic;
    ExportRig rig;
    auto& song = *rig.loaded.song;
    const int main = (int) (song.tracks.size() + song.returns.size());
    const auto style = engine::masterPlan(engine::masterStyles[2], -2);
    engine::masteringEdit(song, main, -1, 0, &style).apply(song);
    REQUIRE(song.main.devices.size() == 4);
    song.main.devices.erase(song.main.devices.begin());
    const auto original = song.main.devices;
    rig.engine.loadSong(song);
    std::atomic<bool> cancel{false};
    std::atomic<float> progress{0};
    const auto scan = [&](const engine::MasterScanRequest& request) {
        REQUIRE(rig.engine.beginOffline());
        auto result = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        REQUIRE(result.error.empty());
        return result.output;
    };
    const auto start = scan({});
    engine::MasterScanRequest request;
    request.match = true;
    request.targetLufs = start.integratedLufs + 3;
    request.ceiling = -1.5f;
    request.reference = start.profile;
    for (size_t i = 100; i < request.reference.mean.size(); ++i) request.reference.mean[i] *= 2;
    REQUIRE(rig.engine.beginOffline());
    const auto match = engine::scanArrangement(rig.engine, song, request, progress, cancel);
    rig.engine.endOffline();
    REQUIRE(match.error.empty());
    REQUIRE(song.main.devices.size() == 3);
    CHECK_NEAR(scan({}).integratedLufs, start.integratedLufs, .05);
    model::EditHistory history;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &match.plan));
    rig.engine.updateTrackDevices(main, song);
    REQUIRE(song.main.devices.size() == 4);
    CHECK(song.main.devices[0].type == "SonoraMasterEq");
    for (size_t i = 0; i < original.size(); ++i) CHECK(song.main.devices[i + 1].id == original[i].id);
    auto& processors = rig.engine.latestGraph()->nodes[(size_t) main].processorForModelDevice;
    REQUIRE(processors.size() == 4);
    CHECK_NEAR(processors[1]->getParameter(1), style.bus[1], .001);
    CHECK_NEAR(processors[2]->getParameter(0), style.clip[0], .001);
    const auto committed = scan({});
    CHECK_NEAR(committed.integratedLufs, request.targetLufs, .3);
    CHECK_NEAR(committed.integratedLufs, match.output.integratedLufs, .05);
    CHECK_NEAR(committed.beforeLufs, start.beforeLufs, .05);
    history.undo(song);
    rig.engine.updateTrackDevices(main, song);
    CHECK_NEAR(scan({}).integratedLufs, start.integratedLufs, .05);
}

TEST_CASE("mastering: adaptive chain reaches a reference more than 24 LU away and renders the same on Main")
{
    const ClassicChain classic;
    ExportRig rig;
    auto& song = *rig.loaded.song;
    // This fixture automates the track fader at beat 4. Remove that lane
    // so the quiet source stays quiet throughout the regression test.
    std::erase_if(song.tracks[0].automation, [&](const auto& lane) { return lane.targetId == song.tracks[0].mixer.volumeTargetId; });
    song.tracks[0].mixer.volume *= .12;
    rig.engine.loadSong(song);
    auto scan = [&](const engine::MasterScanRequest& request) {
        REQUIRE(rig.engine.beginOffline());
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0};
        auto result = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        REQUIRE(result.error.empty());
        return result;
    };
    const auto baseline = scan({});
    engine::MasterScanRequest request;
    request.assisted = true;
    request.style = 1;
    request.ceiling = -1.1f;
    request.freeMode = true;
    const auto genre = scan(request);
    CHECK_NEAR(genre.output.integratedLufs, genre.targetLufs, .35);
    CHECK(genre.output.truePeakDb <= request.ceiling);
    CHECK(genre.plan.bus[1] > 1);
    request.match = true;
    request.targetLufs = -10;
    request.reference = baseline.output.profile;
    REQUIRE(request.targetLufs - baseline.output.integratedLufs > 24);
    const auto result = scan(request);
    CHECK(result.plan.fullChain);
    CHECK_NEAR(result.output.integratedLufs, request.targetLufs, .35);
    CHECK(result.output.truePeakDb <= request.ceiling);
    CHECK(song.main.devices.empty());
    const int main = (int) (song.tracks.size() + song.returns.size());
    model::EditHistory history;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &result.plan));
    rig.engine.updateTrackDevices(main, song);
    REQUIRE(song.main.devices.size() == 4);
    const auto confirmed = scan({});
    CHECK_NEAR(confirmed.output.integratedLufs, result.output.integratedLufs, .05);
    CHECK_NEAR(confirmed.output.beforeLufs, baseline.output.integratedLufs, .05);
    const auto repeated = scan(request);
    CHECK_NEAR(repeated.output.integratedLufs, result.output.integratedLufs, .05);
    history.undo(song);
    CHECK(song.main.devices.empty());
}

TEST_CASE("mastering: project scan separates eight bands, muted routes, nested buses, returns and breaks")
{
    const ClassicChain classic;
    ExportRig rig;
    model::Song song;
    song.tempo = 120;
    constexpr int rate = 44100, frames = rate * 24;
    for (int id : {100, 101, 102})
    {
        auto& bus = song.tracks.emplace_back();
        bus.id = id;
        bus.kind = model::TrackKind::Group;
        if (id == 101) bus.groupId = 100;
        if (id == 102) bus.mixer.speakerOn = false;
    }
    for (size_t i = 0; i < model::masterCentres.size(); ++i)
    {
        const auto file = rig.dir.getChildFile("track-" + juce::String((int) i) + ".wav");
        juce::AudioBuffer<float> pcm(2, frames);
        for (int j = 0; j < frames; ++j)
        {
            const double t = (double) j / rate;
            const double gain = t >= 9 && t < 18 ? (i == 3 ? .025 : 0.) : (i == 0 ? .4 : .055);
            const float value = (float) (gain * std::sin(2 * M_PI * model::masterCentres[i] * t));
            pcm.setSample(0, j, value);
            pcm.setSample(1, j, i == 7 ? -value : value);
        }
        {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::OutputStream> out = file.createOutputStream();
            auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
            REQUIRE(writer && writer->writeFromAudioSampleBuffer(pcm, 0, frames));
        }
        auto& track = song.tracks.emplace_back();
        track.kind = model::TrackKind::Audio;
        track.id = 1 + (int) i;
        if (i < 2) track.groupId = 101;
        if (i == 4) track.mixer.sends = {.25};
        auto& clip = track.arrangementClips.emplace_back();
        clip.kind = model::Clip::Kind::Audio;
        clip.sample.absolutePath = file.getFullPathName().toStdString();
        clip.currentEnd = 48;
        clip.loop.enabled = false;
        clip.loop.loopEnd = 24;
        clip.lengthSamples = frames;
        clip.sampleRate = rate;
    }
    auto muted = song.tracks[3];
    muted.id = 20;
    muted.groupId = 102;
    song.tracks.push_back(muted);
    auto& send = song.returns.emplace_back();
    send.id = 50;
    send.kind = model::TrackKind::Return;
    rig.engine.loadSong(song);
    auto scan = [&](const engine::MasterScanRequest& request) {
        std::atomic<float> progress{0};
        std::atomic<bool> cancel{false};
        REQUIRE(rig.engine.beginOffline());
        auto result = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        REQUIRE(result.error.empty());
        return result;
    };
    const auto raw = scan({});
    const auto& p = raw.project;
    REQUIRE(p.bands.size() == 13 && raw.suggestions.size() == 12);
    CHECK(p.tracks == 8 && p.groups == 2 && p.returns == 1);
    CHECK(p.bassSource == 3);
    CHECK(p.bands[12][4] > .95f);
    CHECK(p.activity[3] < .9f && p.activity[6] > .9f);
    CHECK(raw.suggestions[0] == -1 && raw.suggestions[1] == -1 && raw.suggestions.back() == -1);
    CHECK(p.dense >= 4 && p.breaks >= 2 && p.beforeContrast > 8);
    for (size_t j = 0; j < model::masterCentres.size(); ++j)
    {
        CHECK(raw.suggestions[3 + j] == (int) j + model::broadBands);
        CHECK(p.bands[3 + j][j] > .95f);
        CHECK(raw.output.profile.points[j] > .00001f);
    }
    engine::MasterScanRequest request;
    request.assisted = request.match = true;
    request.reference = request.referenceFocus.profile = raw.output.profile;
    request.ceiling = -1;
    request.targetLufs = -2;
    for (size_t j = 0; j < 80; ++j) request.referenceFocus.profile.mean[j] *= .001f;
    const auto result = scan(request);
    CHECK(result.project.sectionMatch && result.project.protectedDynamics);
    CHECK(result.plan.matchGains[0] >= -.451f && result.plan.matchGains[1] >= -.451f);
    CHECK(result.project.afterContrast > .65f * p.beforeContrast);
    CHECK(result.output.truePeakDb <= request.ceiling);
    CHECK(result.plan.limiter[0] < 12);
    CHECK(song.main.devices.empty());
    for (auto& track : song.tracks) CHECK(track.devices.empty());

    // Hold summed low power and the local EQ spectrum fixed. A louder
    // reference with more upper bass should restore definition without
    // hollowing out the fundamental. Check the rendered balance as well.
    auto contourRequest = request;
    contourRequest.freeMode = true;
    auto& low = contourRequest.referenceFocus.profile;
    low = raw.output.profile;
    const auto same = scan(contourRequest);
    const float lowPower = low.points[0] + low.points[1];
    low.points[0] = low.points[1] = lowPower * .5f;
    const auto shaped = scan(contourRequest);
    CHECK(shaped.plan.matchGains[1] > same.plan.matchGains[1] + .2f);
    CHECK(shaped.plan.matchGains[0] >= -.451f);
    CHECK(shaped.plan.bus[5] < same.plan.bus[5]);
    // Strong upper-bass mismatch can use more than the old 1.5 dB
    // attack cap. A matched or platform-limited reference stays neutral.
    CHECK(shaped.plan.tone[3] > 1.5f && shaped.plan.tone[3] <= 3.f);
    CHECK(shaped.plan.matchGains[1] > .6f);
    CHECK_NEAR(result.plan.tone[3], 0, .001);
    CHECK_NEAR(same.plan.tone[3], 0, .001);
    CHECK(shaped.plan.limiter[2] > same.plan.limiter[2]);
    CHECK(shaped.plan.limiter[2] <= 1.251f * same.plan.limiter[2]);
    CHECK(shaped.output.truePeakDb <= contourRequest.ceiling);
    const auto body = [](const auto& profile) { return profile.points[1] / profile.points[0]; };
    CHECK(body(shaped.output.profile) > body(same.output.profile));
    low.points[0] = 0;
    low.points[1] = lowPower;
    const auto sparse = scan(contourRequest);
    CHECK_NEAR(sparse.plan.matchGains[1], same.plan.matchGains[1], .001);
    CHECK_NEAR(sparse.plan.limiter[2], same.plan.limiter[2], .001);
    CHECK_NEAR(sparse.plan.tone[3], 0, .001);

    // Keep level constant and change only the reference's broad tone.
    request.referenceFocus.profile = raw.output.profile;
    request.targetLufs = raw.output.integratedLufs;
    const auto flat = scan(request);
    for (float gain : flat.plan.tone) CHECK_NEAR(gain, 0, .1);
    auto& ref = request.referenceFocus.profile;
    for (size_t i = 3; i < ref.points.size(); ++i) ref.points[i] *= i < 6 ? 3.f : 8.f;
    const auto brighter = scan(request);
    CHECK(brighter.plan.tone[0] > 2);
    CHECK(brighter.plan.tone[1] > 2);
    CHECK(brighter.plan.tone[2] > .5f);
    const auto ratio = [](const auto& profile) { return profile.points[7] / profile.points[0]; };
    CHECK(ratio(brighter.output.profile) > 2 * ratio(flat.output.profile));
    CHECK(brighter.output.truePeakDb <= request.ceiling);
    model::EditHistory history;
    const auto main = rig.engine.latestGraph()->mainNode;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &brighter.plan));
    REQUIRE(song.main.devices.size() == 4);
    CHECK_NEAR(song.main.devices[1].param("Air", 0), brighter.plan.tone[1], .001);
    rig.engine.updateTrackDevices(main, song);
    const auto committed = scan({});
    CHECK_NEAR(committed.output.integratedLufs, brighter.output.integratedLufs, .05);
    CHECK_NEAR(ratio(committed.output.profile), ratio(brighter.output.profile), .001);
    history.undo(song);
    CHECK(song.main.devices.empty());
}

TEST_CASE("mastering: electronic beat with transients, stereo highs and a breakdown meets measured reference")
{
    ExportRig rig;
    constexpr int rate = 44100, frames = rate * 12;
    const auto source = rig.dir.getChildFile("rhythm.wav");
    juce::AudioBuffer<float> pcm(2, frames);
    // A quiet stereo mix with a changing arrangement, kick crest, offbeat
    // bass, a pitched bed and independent high-frequency transients.
    for (int i = 0; i < frames; ++i)
    {
        const double t = (double) i / rate, beat = std::fmod(t, .5);
        const double kick = std::sin(2 * M_PI * (53 * beat + 4 * (1 - std::exp(-beat * 48)))) * std::exp(-beat * 18);
        const double bass = .24 * std::sin(2 * M_PI * 62 * beat) * std::sin(beat * 2 * M_PI) * std::min(1., beat * 8);
        const double level = t < 2 || (t > 6 && t < 8) ? .24 : 1.;
        for (int ch = 0; ch < 2; ++ch)
        {
            const double hi = .11 * std::sin(2 * M_PI * (8600 + ch * 733) * t) * std::exp(-std::fmod(t, .125) * 65);
            const double pad = .08 * std::sin(2 * M_PI * (440 + ch * 3) * t);
            pcm.setSample(ch, i, (float) (.17 * (level * (kick + bass + hi) + pad)));
        }
    }
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out = source.createOutputStream();
        auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
        REQUIRE(writer && writer->writeFromAudioSampleBuffer(pcm, 0, frames));
    }
    model::Song song;
    song.tempo = 120;
    auto& track = song.tracks.emplace_back();
    track.kind = model::TrackKind::Audio;
    track.id = 1;
    auto& clip = track.arrangementClips.emplace_back();
    clip.kind = model::Clip::Kind::Audio;
    clip.sample.absolutePath = source.getFullPathName().toStdString();
    clip.currentEnd = 24;
    clip.loop.enabled = false;
    clip.loop.loopEnd = 12;
    clip.lengthSamples = frames;
    clip.sampleRate = rate;
    *rig.loaded.song = song;
    rig.engine.loadSong(song);
    std::atomic<float> progress{0};
    std::atomic<bool> cancel{false};
    const auto scan = [&](const engine::MasterScanRequest& request) {
        REQUIRE(rig.engine.beginOffline());
        auto r = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        REQUIRE(r.error.empty());
        return r;
    };
    const auto first = scan({});
    engine::MasterScanRequest request;
    request.assisted = request.match = true;
    request.style = 1;
    request.reference = first.output.profile;
    for (size_t i = 135; i < request.reference.mean.size(); ++i) request.reference.mean[i] *= 1.6f;
    request.targetLufs = -9;
    request.ceiling = -1;
    const auto r = scan(request);
    CHECK_NEAR(r.output.integratedLufs, request.targetLufs, .35);
    CHECK(r.output.truePeakDb <= request.ceiling);
    CHECK(r.output.correlation > .4f);
    CHECK(r.output.loudnessRange > 1);
    CHECK(r.peakReduction[0] < 2.5f);
    CHECK(r.peakReduction[1] > 0);
    CHECK_NEAR(r.requestedCeiling, request.ceiling, .001f);
    model::EditHistory history;
    history.perform(*rig.loaded.song, engine::masteringEdit(*rig.loaded.song, 1, -1, 0, &r.plan));
    rig.engine.updateTrackDevices(1, *rig.loaded.song);
    engine::ExportOptions opts;
    opts.endBeat = 24;
    opts.bitDepth = 32;
    opts.destination = rig.dir.getChildFile("rhythm-master.wav");
    auto exported = rig.run(opts);
    REQUIRE(exported.ok);
    CHECK_NEAR(exported.integratedLufs, r.output.integratedLufs, .05);
    CHECK_NEAR(exported.truePeakDb, r.output.truePeakDb, .05);
}

TEST_CASE("sonora master: the assistant's full master runs through Sonora Master, reaches its target and renders the same on Main")
{
    ExportRig rig;
    auto& song = *rig.loaded.song;
    std::erase_if(song.tracks[0].automation, [&](const auto& lane) { return lane.targetId == song.tracks[0].mixer.volumeTargetId; });
    rig.engine.loadSong(song);
    auto scan = [&](const engine::MasterScanRequest& request) {
        REQUIRE(rig.engine.beginOffline());
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0};
        auto result = engine::scanArrangement(rig.engine, song, request, progress, cancel);
        rig.engine.endOffline();
        REQUIRE(result.error.empty());
        return result;
    };
    const auto baseline = scan({});
    engine::MasterScanRequest request;
    request.assisted = true;
    request.style = 1;
    request.ceiling = -1.1f;
    request.freeMode = true;
    const auto genre = scan(request);
    CHECK(genre.plan.fullChain);
    CHECK_NEAR(genre.output.integratedLufs, genre.targetLufs, .35);
    CHECK(genre.output.integratedLufs > baseline.output.integratedLufs + 1);
    CHECK(genre.output.truePeakDb <= request.ceiling);
    CHECK(song.main.devices.empty());

    const int main = (int) (song.tracks.size() + song.returns.size());
    model::EditHistory history;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &genre.plan));
    REQUIRE(song.main.devices.size() == 2);
    CHECK(song.main.devices[0].type == "SonoraMasterEq");
    CHECK(song.main.devices[1].type == "SonoraMaster");
    CHECK_NEAR(song.main.devices[1].param("MaxGain", -99), genre.plan.clip[0] + genre.plan.limiter[0], .001);
    CHECK_NEAR(song.main.devices[1].param("MaxCeiling", 9), genre.plan.limiter[1], .001);
    CHECK_NEAR(song.main.devices[1].param("Dyn1Ratio", 0), genre.plan.bus[1], .001);
    rig.engine.updateTrackDevices(main, song);
    const auto confirmed = scan({});
    CHECK_NEAR(confirmed.output.integratedLufs, genre.output.integratedLufs, .1);
    CHECK(confirmed.output.truePeakDb <= request.ceiling + .05f);
    CHECK_NEAR(confirmed.output.beforeLufs, baseline.output.integratedLufs, .1);

    // applying a second plan edits the same two devices
    auto louder = genre.plan;
    louder.limiter[0] += 1;
    history.perform(song, engine::masteringEdit(song, main, -1, 0, &louder));
    CHECK(song.main.devices.size() == 2);
    history.undo(song);
    history.undo(song);
    CHECK(song.main.devices.empty());
}

TEST_CASE("mix check: clean Main, individual stereo losses, kick tails, sections and reversible Utility edits")
{
    ExportRig rig;
    model::Song song;
    song.tempo = 120;
    song.timeSigNumerator = 1;
    song.timeSigDenominator = 4;
    constexpr int rate = 44100, frames = rate * 24;
    const char* names[]{"Kick", "Bass", "Keys", "Wide", "Muted"};
    for (int i = 0; i < 5; ++i)
    {
        auto& track = song.tracks.emplace_back();
        track.id = 10 + i;
        track.name = names[i];
        track.kind = model::TrackKind::Audio;
        track.mixer.speakerOn = i != 4;
        const auto file = rig.dir.getChildFile("mix-" + juce::String(i) + ".wav");
        juce::AudioBuffer<float> pcm(2, frames);
        for (int j = 0; j < frames; ++j)
        {
            const double t = (double) j / rate;
            const double base = t >= 8 && t < 16 ? .05 : .5;
            const double signal = i == 0 ? (std::fmod(t, .5) < .06 ? std::sin(2 * M_PI * 80 * t) : 0.)
                : i == 1 ? .9 * std::sin(2 * M_PI * 43 * t)
                : i == 2 ? .1 * std::sin(2 * M_PI * 850 * t) : .03 * std::sin(2 * M_PI * 65 * t);
            const float v = (float) (base * signal);
            pcm.setSample(0, j, v);
            pcm.setSample(1, j, i == 3 ? -v : v);
        }
        {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::OutputStream> out = file.createOutputStream();
            auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24));
            REQUIRE(writer && writer->writeFromAudioSampleBuffer(pcm, 0, frames));
        }
        auto& clip = track.arrangementClips.emplace_back();
        clip.kind = model::Clip::Kind::Audio;
        clip.sample.absolutePath = file.getFullPathName().toStdString();
        clip.currentEnd = 48;
        clip.loop.enabled = false;
        clip.loop.loopEnd = 24;
        clip.lengthSamples = frames;
        clip.sampleRate = rate;
    }
    auto utility = devices::nativeDeviceModel("StereoGain");
    for (auto& p : utility.parameters) if (p.path == "Gain") p.value = .01;
    model::allocateDeviceIds(song, utility);
    song.main.devices.push_back(utility);
    auto master = devices::nativeDeviceModel("SonoraMaster");
    model::allocateDeviceIds(song, master);
    song.main.devices.push_back(master);
    song.main.mixer.volume = .01f;
    song.main.mixer.pan = 1.f;
    rig.engine.loadSong(song);
    std::atomic<float> progress{0};
    std::atomic<bool> cancel{false};
    engine::MasterScanRequest request;
    request.mixCheck = true;
    REQUIRE(rig.engine.beginOffline());
    const auto scan = engine::scanArrangement(rig.engine, song, request, progress, cancel);
    rig.engine.endOffline();
    REQUIRE(scan.error.empty());
    const auto& report = scan.mix;
    REQUIRE(report.tracks.size() == 5);
    REQUIRE(report.sections.size() == 3);
    CHECK(report.contrast() > 18);
    CHECK(report.quiet == 1);
    CHECK(report.sections.front().subVsMid > 14);
    CHECK(report.main.peak > -5);
    CHECK(report.main.lufs > -22);
    REQUIRE(! report.sections.front().channels.empty());
    CHECK(report.sections.front().channels[0].subShare > .8f);
    CHECK(report.sections.front().channels[0].cut < 0);
    CHECK(report.tracks[1].eqPower[0] > .95f);
    CHECK(report.main.correlation > .9f);
    CHECK_NEAR(report.tracks[1].correlation, 1, .001);
    CHECK_NEAR(report.tracks[1].lowMono, 0, .001);
    CHECK(report.tracks[3].cancellation());
    CHECK(report.tracks[3].lowMono < -60);
    CHECK(report.tracks[3].mono < -60);
    CHECK_NEAR(report.tracks[3].correlation, -1, .001);
    CHECK(! report.tracks[4].audible());
    CHECK(song.main.devices.size() == 2 && song.main.devices.front().enabled);
    REQUIRE(report.pairs.size() == 1);
    const auto& pair = report.pairs.front();
    CHECK(pair.hits >= 20 && pair.gap < 4);
    REQUIRE(! pair.dips.empty());
    CHECK_NEAR(pair.dips.front()[3] - pair.dips.front()[0], .23, .001);
    CHECK(! engine::mixTrim(song, 1, 19, -3).apply);
    CHECK(! engine::mixTrim(song, 5, song.main.id, -3).apply);
    model::EditHistory history;
    auto& bass = song.tracks[1];
    CHECK(report.waveform.size() == 4096 && *std::max_element(report.waveform.begin(), report.waveform.end()) > .4f);
    const auto& quiet = report.sections[1];
    CHECK_NEAR(quiet.beat, 16, .001);
    CHECK_NEAR(quiet.end, 32, .001);
    REQUIRE(quiet.channels.size() == 4); // the muted track is excluded
    REQUIRE(quiet.channels[0].track == 1 && quiet.channels[0].lift > 0);
    CHECK(quiet.channels[1].lift > quiet.channels[0].lift);
    CHECK(quiet.channels.back().lift <= 0); // severe mono cancellation
    for (const auto& lane : report.sections[0].channels) CHECK(lane.lift <= 0);
    CHECK(! engine::mixSectionGain(song, 1, 21, 2, 16, 32).apply);
    CHECK(! engine::mixSectionGain(song, 1, 11, 2, 32, 16).apply);
    history.perform(song, engine::mixSectionGain(song, 1, 11, 2, quiet.beat, quiet.end));
    REQUIRE(bass.devices.size() == 1 && bass.automation.size() == 1);
    CHECK(! engine::mixSectionGain(song, 1, 11, 2, 16, 32).apply);
    const auto& points = bass.automation.front().points;
    REQUIRE(points.size() == 4);
    CHECK_NEAR(points.front().value, 1, .001);
    CHECK_NEAR(points.back().value, 1, .001);
    CHECK_NEAR(points[1].value, std::pow(10., .1), .001);
    rig.engine.updateTrackDevices(1, song);
    REQUIRE(rig.engine.beginOffline());
    const auto raised = engine::scanArrangement(rig.engine, song, request, progress, cancel);
    rig.engine.endOffline();
    REQUIRE(raised.error.empty() && raised.mix.sections.size() == 3);
    CHECK(raised.mix.sections[1].lufs > quiet.lufs + .5f);
    for (size_t i : {0u, 2u}) CHECK_NEAR(raised.mix.sections[i].lufs, report.sections[i].lufs, .02f);
    history.undo(song);
    REQUIRE(bass.devices.empty() && bass.automation.empty());
    history.perform(song, engine::mixSectionGain(song, 1, 11, -1.7f, 0, 16));
    rig.engine.updateTrackDevices(1, song);
    REQUIRE(rig.engine.beginOffline());
    const auto reduced = engine::scanArrangement(rig.engine, song, request, progress, cancel);
    rig.engine.endOffline();
    REQUIRE(reduced.error.empty() && reduced.mix.sections.size() == 3);
    CHECK(reduced.mix.sections[0].subVsMid < report.sections[0].subVsMid - 1.f);
    CHECK_NEAR(reduced.mix.sections[1].subVsMid, report.sections[1].subVsMid, .02f);
    CHECK(! engine::mixSectionGain(song, 1, 11, 1.5f, 0, 16).apply);
    history.undo(song);
    history.perform(song, engine::mixTrim(song, 1, 11, -4, &pair));
    REQUIRE(bass.devices.size() == 1 && bass.automation.size() == 1);
    CHECK(bass.automation.front().points.size() == 4 * pair.dips.size());
    CHECK_NEAR(bass.automation.front().points[1].value, std::pow(10., -.2), .0001);
    rig.engine.updateTrackDevices(1, song);
    REQUIRE(rig.engine.beginOffline());
    const auto ducked = engine::scanArrangement(rig.engine, song, request, progress, cancel);
    rig.engine.endOffline();
    REQUIRE(ducked.error.empty() && ducked.mix.pairs.size() == 1);
    CHECK(ducked.mix.pairs.front().gap > pair.gap + 1);
    CHECK_NEAR(ducked.mix.tracks[0].peak, report.tracks[0].peak, .05f);
    history.undo(song);
    CHECK(bass.devices.empty() && bass.automation.empty());
    history.redo(song);
    CHECK(bass.devices.size() == 1 && bass.automation.size() == 1);
    history.perform(song, engine::mixTrim(song, 1, 11, -3));
    REQUIRE(bass.devices.size() == 2);
    CHECK(bass.devices.back().type == "StereoGain");
    for (const auto& p : bass.devices.back().parameters)
        if (p.path == "Gain") CHECK_NEAR(p.value, std::pow(10., -.15), .0001);
    history.undo(song);
    CHECK(bass.devices.size() == 1 && bass.automation.size() == 1);
}

TEST_CASE("mix check: cleanup separates mix edits and tone groups across tracks, returns and Main")
{
    model::Song song;
    song.tracks.resize(2);
    song.returns.resize(1);
    song.tracks[0].id = 10;
    song.tracks[1].id = 11;
    song.returns[0].id = 12;
    model::EditHistory history;
    auto& first = song.tracks.front();
    auto utility = devices::nativeDeviceModel("StereoGain");
    utility.displayName = "Mix Check • My manual trim";
    model::allocateDeviceIds(song, utility);
    first.devices.push_back(utility);
    model::AutomationEnvelope original;
    original.targetId = utility.parameters.front().automationTargetId;
    first.automation.push_back(original);
    for (int i = 0; i < 4; ++i)
        history.perform(song, engine::masteringEdit(song, i, i, -1.f));
    history.perform(song, engine::applyMixAdjustments(song, {{0, 10, -2.f}, {1, 11, -.5f}, {2, 12, -1.f}}));
    history.perform(song, engine::applyMixAdjustments(song, {{0, 10, 1.f, nullptr, 0, 64}, {1, 11, -2.f, nullptr, 0, 64}}));
    CHECK(! engine::applyMixAdjustments(song, {{0, 10, -1.f}}).apply);
    REQUIRE(first.devices.size() == 4 && first.automation.size() == 2);
    REQUIRE(song.tracks.back().devices.size() == 3 && song.tracks.back().automation.size() == 1);
    history.perform(song, engine::removeMixDevices(song, engine::MixCleanup::Utilities));
    CHECK(first.devices.size() == 2 && first.devices[0].displayName == utility.displayName);
    CHECK(first.automation.size() == 1 && first.automation.front().targetId == original.targetId);
    CHECK(song.tracks.back().automation.empty() && song.returns[0].devices.size() == 1);
    history.undo(song);
    REQUIRE(first.devices.size() == 4 && first.automation.size() == 2);
    history.perform(song, engine::removeMixDevices(song, engine::MixCleanup::ToneGroups));
    CHECK(first.devices.size() == 3 && first.automation.size() == 2);
    CHECK(song.returns.front().devices.size() == 1);
    CHECK(song.main.devices.size() == 1);
    history.undo(song);
    CHECK(first.devices.size() == 4);
    song.tracks[1].frozen = true;
    song.returns.front().deactivated = true;
    history.perform(song, engine::removeMixDevices(song, engine::MixCleanup::ToneGroups));
    CHECK(first.devices.size() == 3);
    CHECK(song.tracks[1].devices.size() == 3 && song.returns[0].devices.size() == 2);
}

TEST_CASE("mix check: a stopped insert follows the cursor and ignores stale gain overrides after undo")
{
    ExportRig rig;
    auto& song = *rig.loaded.song;
    auto& track = song.tracks[1];
    auto& engine = rig.engine;
    engine.transport().setLoopEnabled(false);
    engine.transport().setPosition(136);
    float left[128]{}, right[128]{};
    float* audio[]{left, right};
    engine.renderBlock(audio, 2, 128);
    REQUIRE(! engine.transport().isPlaying());
    const auto slot = track.devices.size();
    const auto gain = [&] {
        auto* processor = engine.latestGraph()->nodes[1].processorForModelDevice.at(slot);
        REQUIRE(processor);
        return processor->getParameter(devices::Utility::Gain);
    };
    model::EditHistory history;
    history.perform(song, engine::mixSectionGain(song, 1, track.id, -1.f, 128, 192));
    engine.updateTrackDevices(1, song);
    CHECK_NEAR(gain(), std::pow(10., -.05), .0001);
    const auto key = engine::automationOverrideKey(engine::AutomationBinding::Kind::DeviceParam, devices::Utility::Gain, (int) slot);
    auto& controls = (*engine.latestGraph()->controls)[1];
    engine::setAutomationOverridden(controls, key, true);
    history.undo(song);
    engine.updateTrackDevices(1, song);
    history.redo(song);
    engine.updateTrackDevices(1, song);
    CHECK(! engine::isAutomationOverridden(controls, key));
    CHECK_NEAR(gain(), std::pow(10., -.05), .0001);
    engine.transport().setPosition(196);
    engine.renderBlock(audio, 2, 128);
    CHECK_NEAR(gain(), 1., .0001);
    engine.transport().setPosition(132);
    engine.transport().play();
    engine.renderBlock(audio, 2, 128);
    CHECK_NEAR(gain(), std::pow(10., -.05), .0001);
}
