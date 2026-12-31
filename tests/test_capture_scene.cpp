// Create > Capture and Insert Scene: the new row holds copies of what is playing, carries on without a break, and every
// scene keeps its own XML in the saved set.
#include "TestFramework.h"
#include "core/Edit.h"
#include "devices/DeviceFactory.h"
#include "engine/AudioEngine.h"
#include "engine/ClipLauncher.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

using namespace sonora;

namespace
{
const juce::XmlElement* sceneElement(const juce::XmlElement& root, int row)
{
    return root.getChildByName("LiveSet")->getChildByName("Scenes")->getChildElement(row);
}

const juce::XmlElement* slotElement(const juce::XmlElement& root, int row)
{
    return root.getChildByName("LiveSet")->getChildByName("Tracks")->getChildByName("MidiTrack")
        ->getChildByName("DeviceChain")->getChildByName("MainSequencer")->getChildByName("ClipSlotList")->getChildElement(row);
}

std::string value(const juce::XmlElement* parent, const char* name)
{
    const auto* child = parent->getChildByName(name);
    return child ? child->getStringAttribute("Value").toStdString() : std::string("<none>");
}

// One MIDI track playing a looping pattern on a native synth, in the first of two scenes.
model::Song pattern()
{
    model::Song song;
    song.tempo = 120.0;
    song.scenes = {{"A", -1, {}, 0}, {"B", -1, {}, 1}};
    model::Track lead;
    lead.id = 30;
    lead.kind = model::TrackKind::Midi;
    auto synth = devices::nativeDeviceModel("Operator");
    synth.id = 1;
    lead.devices.push_back(synth);
    model::Clip clip;
    clip.uid = model::allocateClipUid();
    clip.kind = model::Clip::Kind::Midi;
    clip.currentEnd = 4.0;
    clip.loop = {0.0, 4.0, 0.0, true};
    for (double s = 0.0; s < 4.0; s += 1.0) clip.notes.push_back({s, 0.75, 60 + (int) s, 100.0f});
    lead.slots.resize(2);
    lead.slots[0].clip = clip;
    song.tracks.push_back(lead);
    return song;
}

std::vector<float> render(engine::AudioEngine& eng, int blocks)
{
    std::vector<float> all, l(512), r(512);
    float* out[2] = {l.data(), r.data()};
    for (int b = 0; b < blocks; ++b)
    {
        eng.renderBlock(out, 2, 512);
        all.insert(all.end(), l.begin(), l.end());
        all.insert(all.end(), r.begin(), r.end());
    }
    return all;
}
} // namespace

TEST_CASE("capture and insert scene: the row gets copies of the playing slots and undo removes it")
{
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml")); REQUIRE(loaded);
    auto song = std::move(*loaded.song);
    REQUIRE(song.scenes.size() == 2);
    const auto original = *song.tracks[0].slots[1].clip;
    model::EditHistory history;
    history.perform(song, model::captureAndInsertScene(song, 1, {1, -1}));

    REQUIRE(song.scenes.size() == 3);
    CHECK(song.scenes[1].name.empty());
    CHECK(! song.scenes[1].tempo);
    CHECK(song.scenes[2].name == "Drop");
    REQUIRE(song.tracks[0].slots.size() == 3);
    REQUIRE(song.tracks[0].slots[1].clip);
    CHECK(song.tracks[0].slots[1].clip->uid != original.uid);
    CHECK(song.tracks[0].slots[1].clip->notes.size() == original.notes.size());
    REQUIRE(song.tracks[0].slots[2].clip);
    CHECK(song.tracks[0].slots[2].clip->uid == original.uid);
    CHECK(! song.tracks[1].slots[1].clip); // nothing was playing there

    history.undo(song);
    REQUIRE(song.scenes.size() == 2);
    REQUIRE(song.tracks[0].slots.size() == 2);
    CHECK(song.tracks[0].slots[1].clip->uid == original.uid);
}

TEST_CASE("insert scene: an empty row that moves what plays below it")
{
    auto song = pattern();
    model::EditHistory history;
    history.perform(song, model::insertScene(song, 0));
    CHECK(history.undoLabel() == "Insert Scene");
    REQUIRE(song.scenes.size() == 3);
    REQUIRE(song.tracks[0].slots.size() == 3);
    CHECK(! song.tracks[0].slots[0].clip);
    CHECK(song.tracks[0].slots[1].clip);
    const auto& shift = *history.nextUndo()->sceneShift;
    CHECK(model::shiftedSlot(shift, true, 0, 0, 0) == 1);
    CHECK(model::shiftedSlot(shift, false, 0, 1, 1) == 0);
}

TEST_CASE("capture and insert scene: playing and queued slots follow their clips")
{
    const model::SceneShift shift{1, {2}};
    CHECK(model::shiftedSlot(shift, true, 0, 2, 2) == 1); // the captured clip: its copy
    CHECK(model::shiftedSlot(shift, true, 0, 3, 3) == 4); // another one below: moved down
    CHECK(model::shiftedSlot(shift, true, 0, 0, 0) == 0); // above the new row
    CHECK(model::shiftedSlot(shift, true, 0, 0, 2) == 3); // queued, not playing: stays with the original
    CHECK(model::shiftedSlot(shift, false, 0, 1, 1) == 2); // undo: back to the original
    CHECK(model::shiftedSlot(shift, false, 0, 4, 4) == 3);
    CHECK(model::shiftedSlot({1, {-1}}, false, 0, 1, 1) == -1); // recorded into the new row afterwards: gone with it
}

TEST_CASE("capture and insert scene: saved sets keep each scene's XML and slot data with its row")
{
    auto text = juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml").loadFileAsString();
    text = text.replace("<Tempo Value=\"140\" /></Scene>", "<Tempo Value=\"140\" /><Annotation Value=\"keep\" /></Scene>");
    text = text.replace("<ClipSlot Id=\"1\"><ClipSlot><Value>", "<ClipSlot Id=\"1\"><HasStop Value=\"false\" /><ClipSlot><Value>");
    juce::TemporaryFile source{".xml"}, saved{".als"}, again{".als"};
    REQUIRE(source.getFile().replaceWithText(text));
    auto loaded = io::loadAls(source.getFile()); REQUIRE(loaded);
    auto song = std::move(*loaded.song);
    model::EditHistory history;
    history.perform(song, model::captureAndInsertScene(song, 1, {1, -1}));
    REQUIRE(io::saveAls(song, saved.getFile()).ok);

    std::string error;
    auto xml = io::readAlsDom(saved.getFile(), error); REQUIRE(xml);
    CHECK(value(sceneElement(*xml, 1), "Annotation") != "keep");
    CHECK(value(sceneElement(*xml, 2), "Annotation") == "keep");
    CHECK(value(sceneElement(*xml, 2), "Name") == "Drop");
    CHECK(value(slotElement(*xml, 1), "HasStop") != "false"); // the new row has its stop button
    CHECK(value(slotElement(*xml, 2), "HasStop") == "false");
    CHECK(sceneElement(*xml, 1)->getIntAttribute("Id") != sceneElement(*xml, 2)->getIntAttribute("Id"));
    auto reopened = io::loadAls(saved.getFile()); REQUIRE(reopened);
    REQUIRE(reopened.song->scenes.size() == 3);
    REQUIRE(reopened.song->tracks[0].slots.size() == 3);
    REQUIRE(reopened.song->tracks[0].slots[1].clip);
    REQUIRE(reopened.song->tracks[0].slots[2].clip);
    CHECK(reopened.song->tracks[0].slots[1].clip->notes.size() == reopened.song->tracks[0].slots[2].clip->notes.size());
    CHECK(reopened.song->tracks[1].slots.size() == 3);

    // Undo after that save, then save over it: the set is back to two scenes, with their own data.
    io::refreshClipIdentities(song);
    song.sourcePath = saved.getFile().getFullPathName().toStdString();
    history.undo(song);
    REQUIRE(io::saveAls(song, again.getFile()).ok);
    xml = io::readAlsDom(again.getFile(), error); REQUIRE(xml);
    CHECK(value(sceneElement(*xml, 1), "Annotation") == "keep");
    CHECK(value(slotElement(*xml, 1), "HasStop") == "false");
    auto back = io::loadAls(again.getFile()); REQUIRE(back);
    REQUIRE(back.song->scenes.size() == 2);
    CHECK(back.song->tracks[0].slots[1].clip);
}

TEST_CASE("capture and insert scene: the audio carries on unchanged through the capture and its undo")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugins::PluginHost host;
    midi::MidiManager midiManager;
    std::vector<float> output[2];
    for (int captured = 0; captured < 2; ++captured)
    {
        engine::AudioEngine eng(host, midiManager);
        auto song = pattern();
        eng.loadSong(song);
        engine::launchClip(*eng.latestGraph(), eng.transport(), 0, 0, 0.0);
        auto append = [&](int blocks) {
            const auto audio = render(eng, blocks);
            output[captured].insert(output[captured].end(), audio.begin(), audio.end());
        };
        append(20); // mid-note
        model::EditHistory history;
        auto refresh = [&](const model::EditCommand& command, bool inserted) {
            const engine::SlotShift shift{*command.sceneShift, inserted, 0};
            eng.updateTrackClips(0, song, false, &shift);
        };
        if (captured)
        {
            history.perform(song, model::captureAndInsertScene(song, 1, {0}));
            refresh(*history.nextUndo(), true);
        }
        append(40);
        if (captured)
        {
            CHECK((*eng.controls())[0].playingSlot.load() == 1);
            refresh(*history.undo(song), false);
        }
        append(200); // past a loop of the clip
        CHECK((*eng.controls())[0].playingSlot.load() == 0);
    }
    float peak = 0.0f;
    for (float v : output[0]) peak = std::max(peak, std::abs(v));
    CHECK(peak > 1e-4f);
    CHECK(output[0] == output[1]);
}

TEST_CASE("capture and insert scene: a warped audio clip carries on without restarting")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugins::PluginHost host;
    midi::MidiManager midiManager;
    juce::TemporaryFile wav{".wav"};
    {
        juce::AudioBuffer<float> tone(1, 96000);
        for (int i = 0; i < tone.getNumSamples(); ++i) tone.setSample(0, i, 0.5f * std::sin((float) i * 0.03f));
        std::unique_ptr<juce::OutputStream> stream = wav.getFile().createOutputStream();
        juce::WavAudioFormat format;
        auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(1).withBitsPerSample(24));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples()));
    }
    std::vector<float> output[2];
    for (int captured = 0; captured < 2; ++captured)
    {
        engine::AudioEngine eng(host, midiManager);
        auto song = pattern();
        auto& track = song.tracks[0];
        track.kind = model::TrackKind::Audio;
        track.devices.clear();
        auto& clip = *track.slots[0].clip;
        clip.kind = model::Clip::Kind::Audio;
        clip.notes.clear();
        clip.sample.absolutePath = wav.getFile().getFullPathName().toStdString();
        clip.warped = true;
        clip.warpMode = model::WarpMode::Tones;
        clip.warpMarkers = {{0.0, 0.0}, {2.0, 4.0}};
        eng.loadSong(song);
        REQUIRE(eng.sampleCache().waitForLoads(5000));
        engine::launchClip(*eng.latestGraph(), eng.transport(), 0, 0, 0.0);
        output[captured] = render(eng, 20);
        if (captured)
        {
            model::EditHistory history;
            history.perform(song, model::captureAndInsertScene(song, 1, {0}));
            const engine::SlotShift shift{*history.nextUndo()->sceneShift, true, 0};
            eng.updateTrackClips(0, song, false, &shift);
        }
        const auto rest = render(eng, 60);
        output[captured].insert(output[captured].end(), rest.begin(), rest.end());
    }
    float peak = 0.0f;
    for (float v : output[0]) peak = std::max(peak, std::abs(v));
    CHECK(peak > 0.1f);
    CHECK(output[0] == output[1]);
}
