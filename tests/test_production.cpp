#include "TestFramework.h"

#include "control/ProductionEdits.h"
#include "core/TimeUtils.h"
#include "core/Scales.h"
#include "devices/DeviceFactory.h"
#include "engine/AudioEngine.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"
#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"

#include <algorithm>
#include <set>

using namespace sonora;
namespace prod = model::production;

TEST_CASE("production: five bass grooves leave the kick slot free and stay within their subdivisions")
{
    constexpr double offsets[][3] = {{0.25, 0.5, 0.75}, {0.5}, {0.5, 0.75}, {1.0 / 3, 2.0 / 3}, {0.5, 0.75}};
    constexpr size_t hits[] = {3, 1, 2, 2, 2};
    const auto& patterns = control::factoryProductionPresets().bassPatterns;
    REQUIRE(patterns.size() >= std::size(hits));
    for (size_t i = 0; i < std::size(hits); ++i)
    {
        const auto notes = prod::bassNotes(patterns[i], 5, 4);
        REQUIRE(notes.size() == hits[i] * 16);
        for (size_t n = 0; n < notes.size(); ++n)
        {
            const auto& note = notes[n];
            CHECK_NEAR(note.start, static_cast<double>(n / hits[i]) + offsets[i][n % hits[i]], 1e-9);
            CHECK(note.start + note.duration < static_cast<double>(n / hits[i] + 1));
            CHECK(note.pitch == (i == 4 && n % 2 == 1 ? 41 : 29));
            CHECK(note.key != 0);
        }
    }
}

TEST_CASE("production: marker maps preserve existing locators and meter and undo as a single step")
{
    for (const auto& style : control::factoryProductionPresets().styles)
    {
        auto set = io::parseAls(*io::createNewSetDom(), "/tmp/production-markers.als");
        REQUIRE(set);
        auto& song = *set.song;
        song.locators.push_back({16.0, "Original start", 18, {}, false, -1});
        const auto tracks = song.tracks.size();
        auto plan = control::buildProductionEdit(song, style, 16, true, {});
        REQUIRE(plan.command.apply);
        CHECK(plan.skippedLocators == 1);
        CHECK(plan.locatorIds.size() == style.sections.size());
        model::EditHistory history;
        history.perform(song, std::move(plan.command));
        REQUIRE(song.locators.size() == style.sections.size() + 1);
        CHECK(song.locators.front().name == "Original start");
        CHECK(song.locators.front().id == 18);
        CHECK(song.locators.back().name == "End");
        CHECK_NEAR(song.locators.back().time, 16 + style.bars() * 4, 1e-9);
        CHECK(song.tracks.size() == tracks);
        CHECK_NEAR(song.tempo, 120, 1e-9);
        auto duplicate = control::buildProductionEdit(song, style, 16, true, {});
        CHECK(duplicate.errorCode == "region_occupied");
        REQUIRE(history.undo(song));
        REQUIRE(song.locators.size() == 1);
        REQUIRE(history.redo(song));
        song.main.automation[0].points.push_back({64, static_cast<double>(model::encodeTimeSignature(7, 8))});
        CHECK(control::buildProductionEdit(song, style, 16, true, {}).errorCode == "unsupported_meter");
    }
}

TEST_CASE("production: starter instruments, sidechain, section clips and groove scenes save portably and undo")
{
    const juce::TemporaryFile temp(".production");
    const auto folder = temp.getFile();
    const auto original = folder.getChildFile("Original");
    const auto destination = folder.getChildFile("Portable");
    // TemporaryFile removes regular temp files. The scratch project has assets and needs recursive cleanup.
    const juce::ScopeGuard cleanup{[folder] { folder.deleteRecursively(); }};
    REQUIRE(original.createDirectory());
    REQUIRE(destination.createDirectory());
    const auto source = original.getChildFile("Starter.als");
    const auto* style = control::factoryProductionPresets().style("progressive_psy");
    REQUIRE(style);
    io::NewSetOptions options;
    options.midiTracks = options.audioTracks = options.returnTracks = 0;
    options.tempo = style->tempo;
    std::string error;
    REQUIRE(io::writeAlsDom(*io::createNewSetDom(options), source, error));
    auto set = io::loadAls(source);
    REQUIRE(set);
    REQUIRE(set.song->tracks.empty());
    CHECK_NEAR(set.song->tempo, style->tempo, 1e-9);
    set.song->scaleRoot = style->root;
    set.song->scaleName = style->scale;
    auto plan = control::buildProductionEdit(*set.song, *style, 0, false, original.getChildFile("Samples/Production"));
    REQUIRE(plan.command.apply);
    model::EditHistory history;
    history.perform(*set.song, std::move(plan.command));
    REQUIRE(set.song->tracks.size() == 8);
    const int kickUid = set.song->tracks[0].arrangementClips[0].uid;
    REQUIRE(history.undo(*set.song));
    CHECK(set.song->tracks.empty());
    CHECK(set.song->locators.empty());
    REQUIRE(history.redo(*set.song));
    CHECK(set.song->tracks[0].arrangementClips[0].uid == kickUid);

    const auto saved = destination.getChildFile("Portable.als");
    io::AlsSaveOptions saveOptions;
    saveOptions.copyProjectSamples = saveOptions.portableReferences = true;
    const auto save = io::saveAls(*set.song, saved, saveOptions);
    if (! save.ok) std::printf("    Production save error: %s\n", save.error.c_str());
    REQUIRE(save.ok);
    REQUIRE(original.deleteRecursively());
    auto reopened = io::loadAls(saved);
    REQUIRE(reopened);
    const auto& song = *reopened.song;
    REQUIRE(song.tracks.size() == 8);
    REQUIRE(song.locators.size() == 11);
    const auto& kick = song.tracks[0];
    const auto& bass = song.tracks[1];
    REQUIRE(kick.devices.size() == 1);
    REQUIRE(kick.devices[0].sampleParts.size() == 1);
    REQUIRE(bass.devices.size() == 2);
    CHECK(bass.devices[1].sidechain.on);
    CHECK(bass.devices[1].sidechain.sourceTrackId == kick.id);
    const auto kickPath = io::resolveSamplePath(song, kick.devices[0].sampleParts[0].sample);
    REQUIRE(! kickPath.empty());
    CHECK(juce::File(kickPath).isAChildOf(destination));
    REQUIRE(song.tracks[2].devices[0].chains.size() == 2);
    CHECK(song.tracks[2].devices[0].chains[0].chokeGroup == 1);
    REQUIRE(song.tracks[6].devices.size() == 1);
    REQUIRE(song.tracks[6].devices[0].chains.size() == 1);
    REQUIRE(song.tracks[6].devices[0].chains[0].devices.size() == 3);
    CHECK(control::productionTrackRole(song, 6) == prod::Role::Atmosphere);
    REQUIRE(bass.slots.size() >= 5);
    for (size_t i = 0; i < 5; ++i)
    {
        REQUIRE(bass.slots[i].clip);
        CHECK(bass.slots[i].clip->name == control::factoryProductionPresets().bassPatterns[i].name);
    }
    for (const auto& track : song.tracks)
        for (const auto& clip : track.arrangementClips)
        {
            CHECK(! clip.notes.empty());
            CHECK(std::ranges::is_sorted(clip.notes, {}, &model::MidiNote::start));
            for (const auto& note : clip.notes) CHECK(note.start + note.duration <= clip.loop.loopEnd);
        }
    for (const auto& locator : song.locators)
        if (locator.name.find("Break") != std::string::npos)
            for (const auto& clip : kick.arrangementClips)
                CHECK(locator.time < clip.currentStart || locator.time >= clip.currentEnd);
}

TEST_CASE("production: bass groove inserts at the chosen bar without modifying existing clips")
{
    auto set = io::parseAls(*io::createNewSetDom(), "/tmp/production-groove.als");
    REQUIRE(set);
    auto& song = *set.song;
    song.scaleRoot = 6;
    auto pattern = control::factoryProductionPresets().bass("triplet");
    REQUIRE(pattern);
    auto plan = control::buildBassGrooveEdit(song, *pattern, 0, 32);
    REQUIRE(plan.command.apply);
    model::EditHistory history;
    history.perform(song, std::move(plan.command));
    const auto& clip = song.tracks[0].arrangementClips[0];
    CHECK_NEAR(clip.currentStart, 32, 1e-9);
    CHECK_NEAR(clip.currentEnd, 48, 1e-9);
    CHECK(clip.notes.size() == 32);
    CHECK(clip.notes[0].pitch == 30);
    CHECK(control::buildBassGrooveEdit(song, *pattern, 0, 36).errorCode == "region_occupied");
    CHECK(control::buildBassGrooveEdit(song, *pattern, 0, 33).errorCode == "invalid_request");
    CHECK(control::buildBassGrooveEdit(song, *pattern, 2, 32).errorCode == "incompatible_track");
    REQUIRE(history.undo(song));
    CHECK(song.tracks[0].arrangementClips.empty());
}

TEST_CASE("production: every style starts with audible unclipped drops and climaxes")
{
    const juce::TemporaryFile temp(".production-audio");
    const auto folder = temp.getFile();
    const juce::ScopeGuard cleanup{[folder] { folder.deleteRecursively(); }};
    REQUIRE(folder.createDirectory());
    for (const auto& style : control::factoryProductionPresets().styles)
    {
        io::NewSetOptions options;
        options.midiTracks = options.audioTracks = options.returnTracks = 0;
        options.tempo = style.tempo;
        auto set = io::parseAls(*io::createNewSetDom(options), folder.getChildFile("Starter.als").getFullPathName().toStdString());
        REQUIRE(set);
        set.song->scaleRoot = style.root;
        set.song->scaleName = style.scale;
        auto plan = control::buildProductionEdit(*set.song, style, 0, false, folder.getChildFile("Samples"));
        REQUIRE(plan.command.apply);
        plan.command.apply(*set.song);
        plugins::PluginHost host;
        midi::MidiManager midi;
        engine::AudioEngine engine(host, midi);
        CHECK(engine.loadSong(*set.song).empty());
        juce::AudioBuffer<float> out(2, 512);
        double start = 0;
        for (const auto& section : style.sections)
        {
            if (section.kind == prod::SectionKind::Drop || section.kind == prod::SectionKind::Climax)
            {
                engine.transport().setPosition(start - 4); // include the run-up and any FX tail across the downbeat
                engine.transport().play();
                float peak = 0;
                const auto blocks = static_cast<int>((20.0 * 60.0 / style.tempo) * engine.sampleRate() / out.getNumSamples());
                for (int block = 0; block < blocks; ++block)
                {
                    engine.renderBlock(out.getArrayOfWritePointers(), out.getNumChannels(), out.getNumSamples());
                    peak = std::max(peak, out.getMagnitude(0, out.getNumSamples()));
                }
                std::printf("    %.*s %.*s peak %.2f dBFS\n", static_cast<int>(style.name.size()), style.name.data(),
                            static_cast<int>(section.name.size()), section.name.data(), model::gainToDecibels(peak));
                CHECK(peak > 0.15f);
                CHECK(peak < 0.85f);
            }
            start += section.bars * 4.0;
        }
    }
}

TEST_CASE("production: factory contains four distinct structures per family and sixteen playable bass grooves")
{
    const auto& presets = control::factoryProductionPresets();
    REQUIRE(presets.rejected.empty());
    REQUIRE(presets.styles.size() == 12);
    REQUIRE(presets.bassPatterns.size() == 16);
    for (const auto family : {prod::Family::FullOn, prod::Family::ProgressivePsy, prod::Family::ProgressiveTrance})
    {
        std::set<std::vector<int>> lengths;
        for (const auto& style : presets.styles)
            if (style.family == family)
            {
                std::vector<int> sections;
                for (const auto& section : style.sections) sections.push_back(section.bars);
                CHECK(lengths.insert(sections).second);
            }
        CHECK(lengths.size() == 4);
    }
    for (const auto& groove : presets.bassPatterns)
    {
        const auto notes = prod::bassNotes(groove, 5, 4);
        CHECK(! notes.empty());
        for (const auto& note : notes)
        {
            CHECK(note.start > std::floor(note.start));
            CHECK(note.start + note.duration < std::floor(note.start) + 1);
        }
    }
}

TEST_CASE("production: data-only custom presets are discovered without following links or accepting extra fields")
{
    const juce::TemporaryFile temp(".production-presets");
    const auto folder = temp.getFile();
    const juce::ScopeGuard cleanup{[folder] { folder.deleteRecursively(); }};
    REQUIRE(folder.createDirectory());
    const juce::String bass = R"json({"version":1,"kind":"bass","mode":"psytrance","id":"custom_bass","name":"Personal Bass","beats":2,
                                    "steps":[{"tick":24,"length":16,"velocity":100,"octave":0},{"tick":84,"length":9,"velocity":92,"octave":1}]})json";
    const juce::String arrangement = R"json({"version":1,"kind":"arrangement","mode":"psytrance","family":"progressive_psy",
        "id":"custom_arrangement","name":"Personal Arrangement","bpm":137.5,"root":6,"scale":1,
        "groove":"custom_bass","peakGroove":"rolling","harmony":[0,0,5,6],
        "sections":[{"name":"Intro","role":"intro","bars":8,"color":4},{"name":"Drop","role":"drop","bars":24,"color":5}]})json";
    const auto write = [&](const char* name, const juce::String& json) {
        return folder.getChildFile(juce::String(name) + ".sonora-production.json").replaceWithText(json);
    };
    REQUIRE(write("1-arrangement", arrangement));
    REQUIRE(write("2-bass", bass));
    REQUIRE(write("3-extra-key", bass.dropLastCharacters(1) + R"json(,"executable":"/tmp/script"})json"));
    REQUIRE(write("4-duplicate", bass.replace("custom_bass", "rolling")));
    REQUIRE(write("5-unknown", arrangement.replace("custom_arrangement", "unknown_groove").replace("custom_bass", "missing")));
    REQUIRE(write("6-deep", juce::String::repeatedString("[", 80) + "0" + juce::String::repeatedString("]", 80)));
    REQUIRE(write("7-large", juce::String::repeatedString("x", 65537)));
    REQUIRE(write("8-overlaps", bass.replace("\"tick\":84", "\"tick\":25")));
    REQUIRE(write("9-kick", bass.replace("\"tick\":84", "\"tick\":48")));
    REQUIRE(folder.getChildFile("ignored.json").replaceWithText(bass.replace("custom_bass", "ignored")));
    auto other = folder.getChildFile("nested");
    REQUIRE(other.createDirectory());
    REQUIRE(other.getChildFile("external.json").replaceWithText(bass.replace("custom_bass", "external")));
    const auto alias = folder.getChildFile("external.sonora-production.json");
    other.getChildFile("external.json").createSymbolicLink(alias, false);

    const auto catalog = control::loadProductionPresets(folder);
    CHECK(catalog.customCount == 2);
    CHECK(catalog.rejected.size() >= 7);
    CHECK(! catalog.bass("ignored"));
    CHECK(! catalog.bass("external"));
    REQUIRE(catalog.bass("custom_bass"));
    const auto* style = catalog.style("custom_arrangement");
    REQUIRE(style);
    CHECK_NEAR(style->tempo, 137.5, 1e-9);
    auto set = io::parseAls(*io::createNewSetDom(), folder.getChildFile("Custom.als").getFullPathName().toStdString());
    REQUIRE(set);
    auto edit = control::buildProductionEdit(*set.song, *style, 0, false, folder.getChildFile("Media"), catalog);
    REQUIRE(edit.command.apply);
    edit.command.apply(*set.song);
    CHECK(set.song->locators.size() == 3);
    const auto& bassTrack = set.song->tracks[5];
    REQUIRE(bassTrack.arrangementClips.size() == 1);
    CHECK(bassTrack.arrangementClips[0].notes.size() == 16);
}

TEST_CASE("production: track-wide bass swap preserves the sectional harmony, clips, breaks and audition scenes")
{
    const juce::TemporaryFile temp(".production-rewrite");
    const auto folder = temp.getFile();
    const juce::ScopeGuard cleanup{[folder] { folder.deleteRecursively(); }};
    REQUIRE(folder.createDirectory());
    const auto& catalog = control::factoryProductionPresets();
    const auto* style = catalog.style("progressive_psy");
    const auto* rolling = catalog.bass("rolling");
    REQUIRE(style && rolling);
    io::NewSetOptions options;
    options.audioTracks = options.midiTracks = options.returnTracks = 0;
    const auto file = folder.getChildFile("Bass Swap.als");
    std::string error;
    REQUIRE(io::writeAlsDom(*io::createNewSetDom(options), file, error));
    auto set = io::loadAls(file);
    REQUIRE(set);
    set.song->scaleRoot = style->root;
    set.song->scaleName = style->scale;
    auto templateEdit = control::buildProductionEdit(*set.song, *style, 0, false, folder.getChildFile("Samples"));
    REQUIRE(templateEdit.command.apply);
    auto& song = *set.song;
    templateEdit.command.apply(song);
    auto& bass = song.tracks[1];
    const auto clips = bass.arrangementClips;
    const auto grooveSessionNoteCount = bass.slots[1].clip->notes.size();
    const auto probe = control::replaceTrackBassGroove(song, *rolling, 1, catalog);
    REQUIRE(probe.command.apply);
    CHECK(static_cast<size_t>(probe.clipsChanged) == clips.size());

    model::EditHistory history;
    history.perform(song, probe.command);
    REQUIRE(bass.arrangementClips.size() == clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
    {
        const auto& changed = bass.arrangementClips[i];
        CHECK(changed.uid == clips[i].uid);
        CHECK_NEAR(changed.currentStart, clips[i].currentStart, 1e-9);
        CHECK_NEAR(changed.currentEnd, clips[i].currentEnd, 1e-9);
        CHECK(changed.name.ends_with(" / Rolling (KBBB)"));
        REQUIRE(changed.notes.size() == 48);
        for (int bar = 0; bar < 4; ++bar)
        {
            CHECK_NEAR(changed.notes[static_cast<size_t>(bar * 12)].start, bar * 4.0 + 0.25, 1e-9);
            const auto old = std::find_if(clips[i].notes.begin(), clips[i].notes.end(),
                [bar](const auto& n) { return n.start >= 4 * bar; });
            REQUIRE(old != clips[i].notes.end());
            CHECK(changed.notes[static_cast<size_t>(bar * 12)].pitch == old->pitch);
        }
    }
    CHECK(bass.slots[1].clip->notes.size() == grooveSessionNoteCount);
    CHECK(bass.devices[1].sidechain.sourceTrackId == song.tracks[0].id);
    REQUIRE(history.undo(song));
    CHECK(bass.arrangementClips[0].notes.size() == clips[0].notes.size());
    REQUIRE(history.redo(song));
    const auto output = folder.getChildFile("Changed.als");
    REQUIRE(io::saveAls(song, output).ok);
    const auto reopened = io::loadAls(output);
    REQUIRE(reopened);
    CHECK(reopened.song->tracks[1].arrangementClips[0].notes.size() == 48);
    bass.arrangementClips[0].linkGroup = 1;
    CHECK(control::replaceTrackBassGroove(song, *rolling, 1).errorCode == "linked_clip");
}

TEST_CASE("production: changing key fits all 35 scales and preserves degrees between seven-note modes")
{
    CHECK(prod::changeScalePitch(68, 6, 1, 7, 5) == 68); // F# minor degree 2 becomes G Phrygian degree 2
    CHECK(prod::changeScalePitch(54, 6, 1, 7, 5) == 55);
    CHECK(prod::changeScalePitch(63, 0, 1, 0, 0) == 64);
    CHECK(prod::changeScalePitch(24, 0, 1, 11, 1) == 23); // shortest tonic move
    for (int root = 0; root < 12; ++root)
        for (int scale = 0; scale < static_cast<int>(model::kScales.size()); ++scale)
            for (int note = 0; note <= 127; ++note)
            {
                const auto pitch = prod::changeScalePitch(note, 6, 1, root, scale);
                CHECK(pitch >= 0 && pitch <= 127);
                CHECK(model::inScale(pitch, root, scale));
            }
}

TEST_CASE("production: set key and voice preserve part identities across rename, undo and project save")
{
    const auto& catalog = control::factoryProductionPresets();
    const auto* preset = catalog.style("progressive_psy");
    REQUIRE(preset);
    const juce::TemporaryFile temp(".production-harmony");
    const auto folder = temp.getFile();
    const juce::ScopeGuard cleanup{[folder] { folder.deleteRecursively(); }};
    REQUIRE(folder.createDirectory());
    const auto file = folder.getChildFile("Parts.als");
    std::string error;
    REQUIRE(io::writeAlsDom(*io::createNewSetDom(), file, error));
    auto loaded = io::loadAls(file);
    REQUIRE(loaded);
    auto& song = *loaded.song;
    song.scaleRoot = 6;
    song.scaleName = 1;
    auto plan = control::buildProductionEdit(song, *preset, 0, false, folder.getChildFile("Samples"));
    REQUIRE(plan.command.apply);
    plan.command.apply(song);
    constexpr int kick = 4, bass = 5, lead = 8, arp = 9, pad = 10;
    const auto leadBefore = song.tracks[lead].arrangementClips.front();
    const auto originalBass = song.tracks[bass].arrangementClips.front().notes.front().pitch;
    const auto bassSession = song.tracks[bass].slots.front().clip->notes.front().pitch;
    const auto kickMidi = song.tracks[kick].arrangementClips.front().notes.front().pitch;
    song.tracks[pad].name = "Air on the breakdown";
    CHECK(control::productionTrackRole(song, pad) == prod::Role::Atmosphere);
    CHECK(control::productionVoiceTarget(song, bass, prod::Role::Lead) == lead);

    const bool originalKeyMode = song.inKey;
    model::EditHistory history;
    auto retune = control::setProductionScale(song, 7, 5);
    REQUIRE(retune.command.apply);
    CHECK(retune.clipsChanged > 20);
    history.perform(song, std::move(retune.command));
    CHECK(song.scaleRoot == 7 && song.scaleName == 5 && song.inKey);
    CHECK(song.tracks[kick].arrangementClips.front().notes.front().pitch == kickMidi);
    CHECK(song.tracks[bass].slots.front().clip->notes.front().pitch == bassSession + 1);
    CHECK(song.tracks[bass].arrangementClips.front().notes.front().pitch == originalBass + 1);
    for (const int track : {bass, lead, arp, pad})
        for (const auto& clip : song.tracks[static_cast<size_t>(track)].arrangementClips)
            for (const auto& note : clip.notes) CHECK(model::inScale(note.pitch, 7, 5));
    REQUIRE(history.undo(song));
    CHECK(song.scaleRoot == 6 && song.scaleName == 1 && song.inKey == originalKeyMode);
    REQUIRE(history.redo(song));

    const auto* squelch = control::findProductionVoice("fm_squelch");
    REQUIRE(squelch);
    CHECK(control::setProductionVoice(song, *squelch, arp).errorCode == "incompatible_track");
    auto change = control::setProductionVoice(song, *squelch, lead);
    REQUIRE(change.command.apply);
    CHECK(change.command.devicesChanged);
    history.perform(song, std::move(change.command));
    const auto& leadTrack = song.tracks[lead];
    CHECK(leadTrack.devices[0].displayName == "FM Squelch");
    REQUIRE(leadTrack.devices[0].chains[0].devices.size() == 3);
    const auto& newClip = leadTrack.arrangementClips.front();
    CHECK(newClip.uid == leadBefore.uid);
    CHECK_NEAR(newClip.currentStart, leadBefore.currentStart, 1e-9);
    CHECK_NEAR(newClip.currentEnd, leadBefore.currentEnd, 1e-9);
    CHECK(newClip.notes.size() != leadBefore.notes.size()
          || std::abs(newClip.notes.front().start - leadBefore.notes.front().start) > 1e-9);
    CHECK(leadTrack.arrangementClips.front().scaleRoot == 7);
    for (const auto& note : newClip.notes) CHECK(model::inScale(note.pitch, 7, 5));
    REQUIRE(history.undo(song));
    CHECK(song.tracks[lead].devices[0].displayName == "Glass Hook");
    REQUIRE(history.redo(song));

    const auto saved = folder.getChildFile("Retuned.als");
    const auto write = io::saveAls(song, saved);
    if (! write.ok) std::printf("    production save failed: %s\n", write.error.c_str());
    REQUIRE(write.ok);
    const auto reopened = io::loadAls(saved);
    REQUIRE(reopened);
    CHECK(reopened.song->scaleRoot == 7 && reopened.song->scaleName == 5);
    CHECK(control::productionTrackRole(*reopened.song, pad) == prod::Role::Atmosphere);
    CHECK(reopened.song->tracks[pad].name == "Air on the breakdown");
    CHECK(reopened.song->tracks[lead].devices[0].displayName == "FM Squelch");
    CHECK(control::setProductionScale(*reopened.song, 0, 13).command.apply);
}

TEST_CASE("production: factory lead, arp and atmosphere presets produce distinct audible native renders")
{
    constexpr double sampleRate = 44100;
    constexpr int blockSize = 256;
    const auto voices = control::productionVoices();
    REQUIRE(voices.size() == 12);
    std::set<uint64_t> fingerprints;
    for (const auto& preset : voices)
    {
        std::vector<std::string> buildLog;
        devices::BuildContext context;
        context.sampleRate = sampleRate;
        context.blockSize = blockSize;
        context.log = &buildLog;
        auto device = devices::createDevice(control::productionInstrument(preset), context);
        REQUIRE(device);
        REQUIRE(buildLog.empty());
        device->prepare(sampleRate, blockSize);
        const auto notes = control::productionPhrase(preset, prod::SectionKind::Drop, 6, 1, {0, 0, 5, 6});
        REQUIRE(! notes.empty());

        juce::MidiBuffer events;
        constexpr double framesPerBeat = sampleRate * 60.0 / 138.0;
        for (const auto& note : notes)
        {
            CHECK(model::inScale(note.pitch, 6, 1));
            events.addEvent(juce::MidiMessage::noteOn(1, note.pitch, static_cast<juce::uint8>(note.velocity)),
                            static_cast<int>(std::lround(note.start * framesPerBeat)));
            events.addEvent(juce::MidiMessage::noteOff(1, note.pitch), static_cast<int>(std::lround((note.start + note.duration) * framesPerBeat)));
        }
        juce::AudioBuffer<float> audio(2, blockSize);
        juce::MidiBuffer midi;
        midi.ensureSize(8192);
        float peak = 0;
        uint64_t hash = 1469598103934665603ULL;
        for (int frame = 0; frame < static_cast<int>(16 * framesPerBeat); frame += blockSize)
        {
            midi.clear();
            midi.addEvents(events, frame, blockSize, -frame);
            audio.clear();
            device->process(audio, midi);
            peak = std::max(peak, audio.getMagnitude(0, 0, blockSize));
            for (int sample = 0; sample < blockSize; sample += 13)
            {
                REQUIRE(std::isfinite(audio.getSample(0, sample)));
                const auto q = static_cast<int>(std::lround(audio.getSample(0, sample) * 32768.0));
                hash = (hash ^ static_cast<uint32_t>(q)) * 1099511628211ULL;
            }
        }
        std::printf("    %.*s peak %.2f dBFS\n", static_cast<int>(preset.name.size()), preset.name.data(), model::gainToDecibels(peak));
        CHECK(peak > .018f);
        CHECK(peak < .98f);
        CHECK(fingerprints.insert(hash).second);
    }
}
