// Arrangement recording captures what the Session view plays, as in Live: armed tracks or not.
#include "TestFramework.h"
#include "core/Edit.h"
#include "devices/DeviceFactory.h"
#include "engine/AudioEngine.h"
#include "engine/ClipLauncher.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"
#include "ui/RootWidget.h"
#include "ui/views/MainLayout.h"
#include "ui/views/TopBar.h"
#include "ui/widgets/Buttons.h"

#include <juce_events/juce_events.h>

using namespace sonora;

namespace
{
model::Song loopingPattern()
{
    model::Song song;
    song.tempo = 120.0;
    song.scenes = {{"A", -1, {}}};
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
    lead.slots.resize(1);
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
    }
    return all;
}
} // namespace

TEST_CASE("session to arrangement: a looping slot becomes one clip that keeps its place in the loop")
{
    auto song = loopingPattern();
    model::Clip old = *song.tracks[0].slots[0].clip;
    old.uid = model::allocateClipUid();
    old.currentStart = old.time = 0.0;
    old.currentEnd = 32.0;
    song.tracks[0].arrangementClips.push_back(old);
    model::EditHistory history;
    // Launched at beat 2, recorded from beat 8 (6 beats in, so 2 beats into its loop) to beat 16.
    const int uid = song.tracks[0].slots[0].clip->uid;
    history.perform(song, model::recordSessionPerformance(song, {{0, uid, 2.0000208, 8.0000208, 16.0}}));
    const auto& clips = song.tracks[0].arrangementClips;
    REQUIRE(clips.size() == 3);
    CHECK_NEAR(clips[0].currentEnd, 8.0, 1e-9);
    CHECK_NEAR(clips[1].currentStart, 8.0, 1e-9);
    CHECK_NEAR(clips[1].currentEnd, 16.0, 1e-9);
    CHECK_NEAR(clips[1].loop.startRelative, 2.0, 1e-9);
    CHECK(clips[1].notes.size() == 4);
    CHECK_NEAR(clips[2].currentStart, 16.0, 1e-9);
    history.undo(song);
    REQUIRE(song.tracks[0].arrangementClips.size() == 1);
    CHECK_NEAR(song.tracks[0].arrangementClips[0].currentEnd, 32.0, 1e-9);
}

TEST_CASE("session to arrangement: a one-shot ends with its content")
{
    auto song = loopingPattern();
    song.tracks[0].slots[0].clip->loop.enabled = false;
    model::EditHistory history;
    const int uid = song.tracks[0].slots[0].clip->uid;
    // The clip changes slot during the take; it is still found.
    song.tracks[0].slots.insert(song.tracks[0].slots.begin(), model::ClipSlot{});
    history.perform(song, model::recordSessionPerformance(song, {{0, uid, 0.0, 0.0, 12.0}}));
    REQUIRE(song.tracks[0].arrangementClips.size() == 1);
    CHECK_NEAR(song.tracks[0].arrangementClips[0].currentEnd, 4.0, 1e-9);
}

TEST_CASE("session to arrangement: the engine logs what each slot plays, and an armed track keeps sounding")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugins::PluginHost host;
    midi::MidiManager midiManager;
    std::vector<float> output[2];
    for (int armed = 0; armed < 2; ++armed)
    {
        engine::AudioEngine eng(host, midiManager);
        auto song = loopingPattern();
        model::setInputSelection(song.tracks[0], {model::InputKind::Midi, 0, {}});
        eng.loadSong(song);
        juce::TemporaryFile folder;
        std::string error;
        if (armed)
        {
            (*eng.controls())[0].armed.store(true);
            REQUIRE(eng.recorder().start(song, *eng.controls(), folder.getFile(), 44100, error, true));
        }
        eng.sessionLog().start(song.tracks.size());
        engine::launchClip(*eng.latestGraph(), eng.transport(), 0, 0, 0.0);
        output[armed] = render(eng, 300);
        engine::stopTrack(*eng.latestGraph(), eng.transport(), 0, 4.0);
        render(eng, 300);
        engine::launchClip(*eng.latestGraph(), eng.transport(), 0, 0, 4.0);
        render(eng, 400);
        eng.transport().stop();
        render(eng, 4);
        CHECK(eng.sessionLog().ended());
        const auto spans = eng.sessionLog().take();
        REQUIRE(spans.size() == 2);
        CHECK(spans[0].clip == song.tracks[0].slots[0].clip->uid);
        CHECK_NEAR(spans[0].from, 0.0, 1e-9);
        CHECK(spans[0].to > 6.9);
        CHECK_NEAR(spans[0].to, std::round(spans[0].to / 4.0) * 4.0, 1e-3); // stopped on the quantisation
        CHECK(spans[1].from >= spans[0].to - 1e-3);
        CHECK_NEAR(spans[1].launch, spans[1].from, 1e-3);
    }
    float peak = 0.0f;
    for (float v : output[0]) peak = std::max(peak, std::abs(v));
    CHECK(peak > 1e-4f);
    CHECK(output[0] == output[1]); // arming and recording does not silence the clip
}

TEST_CASE("session to arrangement: the take is previewed while it records, and matches what is written")
{
    auto song = loopingPattern();
    song.tracks.push_back(song.tracks[0]);
    song.tracks[1].name = "Keys";
    const int uid = song.tracks[0].slots[0].clip->uid;
    const std::vector<model::SessionSpan> spans{{0, uid, 0.0, 0.0, 6.0}};
    const auto preview = model::arrangementTakePreview(song, spans, {{0, -1, 0.0, 0.0, 6.0}, {1, -1, 2.0, 2.0, 6.0}},
                                                       {{1, 64, 100, 3.0, 3.5}, {1, 67, 90, 5.0, -1.0}});
    REQUIRE(preview.size() == 2); // track 1 shows its clip, not also its input
    CHECK(! preview[0].input);
    CHECK_NEAR(preview[0].clip.currentEnd, 6.0, 1e-9);
    CHECK(preview[1].input);
    REQUIRE(preview[1].clip.notes.size() == 2);
    CHECK_NEAR(preview[1].clip.notes[0].start, 1.0, 1e-9);
    CHECK_NEAR(preview[1].clip.notes[1].duration, 1.0, 1e-9); // still held: up to the playhead
    model::EditHistory history;
    history.perform(song, model::recordSessionPerformance(song, spans));
    REQUIRE(song.tracks[0].arrangementClips.size() == 1);
    CHECK_NEAR(song.tracks[0].arrangementClips[0].currentEnd, preview[0].clip.currentEnd, 1e-9);
}

TEST_CASE("session to arrangement: an armed track's notes reach the preview as they are played")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugins::PluginHost host;
    midi::MidiManager midiManager;
    engine::AudioEngine eng(host, midiManager);
    auto song = loopingPattern();
    model::setInputSelection(song.tracks[0], {model::InputKind::Midi, 0, {}});
    eng.loadSong(song);
    (*eng.controls())[0].armed.store(true);
    juce::TemporaryFile folder;
    std::string error;
    REQUIRE(eng.recorder().start(song, *eng.controls(), folder.getFile(), 44100, error, true));
    eng.sessionLog().start(song.tracks.size());
    eng.transport().play();
    render(eng, 10);
    midiManager.handleMessage(juce::MidiMessage::noteOn(1, 60, (juce::uint8) 101), true, false);
    render(eng, 20);
    auto logged = eng.sessionLog().preview();
    REQUIRE(logged.inputs.size() == 1);
    CHECK(logged.inputs[0].to > logged.inputs[0].from);
    REQUIRE(logged.notes.size() == 1);
    CHECK(logged.notes[0].pitch == 60);
    CHECK(logged.notes[0].end < 0.0); // held
    midiManager.handleMessage(juce::MidiMessage::noteOff(1, 60), true, false);
    render(eng, 10);
    logged = eng.sessionLog().preview();
    REQUIRE(logged.notes.size() == 1);
    CHECK(logged.notes[0].end > logged.notes[0].start);
    eng.transport().stop();
    render(eng, 4);
}

TEST_CASE("session to arrangement: the recorded clips survive saving and reopening")
{
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml")); REQUIRE(loaded);
    auto song = std::move(*loaded.song);
    const auto source = *song.tracks[0].slots[1].clip;
    REQUIRE(! source.notes.empty());
    const auto before = song.tracks[0].arrangementClips.size();
    model::EditHistory history;
    history.perform(song, model::recordSessionPerformance(song, {{0, source.uid, 64.0, 64.0, 72.0}}));
    REQUIRE(song.tracks[0].arrangementClips.size() == before + 1);
    juce::TemporaryFile saved{".als"};
    REQUIRE(io::saveAls(song, saved.getFile()).ok);
    auto reopened = io::loadAls(saved.getFile()); REQUIRE(reopened);
    const auto& clips = reopened.song->tracks[0].arrangementClips;
    REQUIRE(clips.size() == before + 1);
    CHECK_NEAR(clips.back().currentStart, 64.0, 1e-9);
    CHECK_NEAR(clips.back().currentEnd, 72.0, 1e-9);
    CHECK(clips.back().notes.size() == source.notes.size());
    REQUIRE(reopened.song->tracks[0].slots[1].clip); // the slot it came from is untouched
}

TEST_CASE("session to arrangement: the Back to Arrangement button lights while a clip holds the track")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugins::PluginHost host;
    midi::MidiManager midiManager;
    engine::AudioEngine eng(host, midiManager);
    auto song = loopingPattern();
    eng.loadSong(song);
    ui::UiContext ctx;
    ctx.song = &song;
    ctx.transport = &eng.transport();
    ctx.graph = eng.latestGraph();
    ctx.backToArrangement = [&] { engine::backToArrangement(*eng.latestGraph()); };
    ui::MainLayout root(ctx);
    root.setBounds({0, 0, 900, 560}); // the smallest window keeps it
    root.layout();
    std::function<ui::IconButton*(ui::Widget&)> find = [&](ui::Widget& widget) -> ui::IconButton* {
        if (auto* button = dynamic_cast<ui::IconButton*>(&widget); button && button->tooltip.rfind("Back to Arrangement", 0) == 0) return button;
        for (const auto& child : widget.children()) if (auto* found = find(*child)) return found;
        return nullptr;
    };
    auto* button = find(root);
    REQUIRE(button);
    CHECK(button->visible);
    CHECK(! button->isOn());
    engine::launchClip(*eng.latestGraph(), eng.transport(), 0, 0, 0.0);
    render(eng, 20);
    CHECK(button->isOn());
    const auto box = button->boundsInRoot();
    ui::MouseEvent e;
    e.x = box.centreX(); e.y = box.centreY();
    root.dispatchMouseDown(e);
    root.dispatchMouseUp(e);
    render(eng, 20);
    CHECK(! button->isOn());
}
