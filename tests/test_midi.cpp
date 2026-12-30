#include "TestFramework.h"

#include "core/FaderCurve.h"
#include "engine/AudioEngine.h"
#include "engine/ControlRouter.h"
#include "io/als/AlsReader.h"
#include "midi/MappingStore.h"
#include "midi/MidiClockOut.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"

#include <juce_events/juce_events.h>

using namespace sonora;
using midi::ControlChange;
using midi::ControlTarget;
using Kind = ControlTarget::Kind;

namespace
{
struct Rig
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine engine{host, midi};
    std::unique_ptr<model::Song> song;

    Rig()
    {
        auto r = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
        song = std::move(r.song);
        engine.loadSong(*song);
    }
};

void pumpMessages() {} // callbacks are posted inline in these tests
} // namespace

TEST_CASE("midi: relative encoder decoding")
{
    CHECK(midi::decodeRelative(midi::MapMode::Relative2sComplement, 1) == 1);
    CHECK(midi::decodeRelative(midi::MapMode::Relative2sComplement, 127) == -1);
    CHECK(midi::decodeRelative(midi::MapMode::RelativeBinaryOffset, 65) == 1);
    CHECK(midi::decodeRelative(midi::MapMode::RelativeBinaryOffset, 60) == -4);
    CHECK(midi::decodeRelative(midi::MapMode::RelativeSignedBit, 3) == 3);
    CHECK(midi::decodeRelative(midi::MapMode::RelativeSignedBit, 0x43) == -3);
    CHECK(midi::mapModeFromLive(0) == midi::MapMode::Absolute);
    CHECK(midi::mapModeFromLive(6) == midi::MapMode::Relative2sComplement);
}

TEST_CASE("midi: events are placed in the block by arrival time")
{
    CHECK(midi::placeInBlock(10.0, 10.0, 512, 48000.0) == 0);
    CHECK(midi::placeInBlock(10.005, 10.0, 512, 48000.0) == 240);
    CHECK(midi::placeInBlock(9.9, 10.0, 512, 48000.0) == 0);     // older than the block: sample 0
    CHECK(midi::placeInBlock(11.0, 10.0, 512, 48000.0) == 511);  // clamps into the block
}

TEST_CASE("midi: mappings survive a JSON round trip, unknown targets are skipped")
{
    std::vector<midi::Mapping> in;
    midi::Mapping a;
    a.channel = 3;
    a.number = 21;
    a.mode = midi::MapMode::RelativeBinaryOffset;
    a.target = {Kind::DeviceParameter, 2, 1, 0, "Bands.0/ParameterA/Freq"};
    in.push_back(a);
    midi::Mapping b;
    b.channel = 10;
    b.isNote = true;
    b.number = 36;
    b.target.kind = Kind::TransportToggle;
    in.push_back(b);

    juce::TemporaryFile tmp(".json");
    REQUIRE(midi::saveMappings(tmp.getFile(), in));
    std::vector<midi::Mapping> out;
    REQUIRE(midi::loadMappings(tmp.getFile(), out));
    REQUIRE(out.size() == 2);
    CHECK(out[0] == in[0]);
    CHECK(out[1] == in[1]);

    CHECK(midi::mappingsFromVar(juce::JSON::parse(R"([{"channel":1,"number":1,"target":{"kind":"FromTheFuture"}}])")).empty());
    std::vector<midi::Mapping> none;
    CHECK(! midi::loadMappings(juce::File("/nonexistent/x.json"), none));
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("a/b"); // absolute on every OS
    CHECK(midi::sidecarFor(folder.getChildFile("My Set.als")) == folder.getChildFile("My Set.sonora.json"));
}

TEST_CASE("midi: mappings stored in the .als are imported")
{
    auto r = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
    REQUIRE(r);
    const auto maps = midi::importLiveMappings(*r.song);
    REQUIRE(maps.size() == 3);
    auto find = [&](Kind k) -> const midi::Mapping* {
        for (const auto& m : maps)
            if (m.target.kind == k)
                return &m;
        return nullptr;
    };
    const auto* vol = find(Kind::TrackVolume);
    REQUIRE(vol != nullptr);
    CHECK(vol->channel == 16); // stored 0-based (15) in the file
    CHECK(vol->number == 7);
    CHECK(vol->target.track == 0);
    const auto* gain = find(Kind::DeviceParameter);
    REQUIRE(gain != nullptr);
    CHECK(gain->target.param == "GlobalGain");
    CHECK(gain->target.device == 1); // second device of the track (EQ Eight)
    CHECK(gain->mode == midi::MapMode::Relative2sComplement);
    const auto* act = find(Kind::TrackActivator);
    REQUIRE(act != nullptr);
    CHECK(act->isNote);
    CHECK(act->number == 36);
}

TEST_CASE("router: volume uses the fader curve, pan/send/buttons/transport work")
{
    Rig rig;
    auto* g = rig.engine.latestGraph();
    auto& ctl = (*g->controls)[0];

    // Absolute volume: position 0.75 -> fader law gain.
    CHECK(engine::applyControl({Kind::TrackVolume, 0, 0, 0, {}}, {0.75f, false, 0, false}, g, rig.engine.transport()));
    CHECK_NEAR(ctl.volume.load(), model::faderPositionToGain(0.75f), 1e-5);
    // Relative: +32 ticks == +0.25 of the travel (128 clicks sweep it, MIDI-11).
    engine::applyControl({Kind::TrackVolume, 0, 0, 0, {}}, {0.0f, true, 32, false}, g, rig.engine.transport());
    CHECK_NEAR(model::faderGainToPosition(ctl.volume.load()), 1.0, 1e-3);

    engine::applyControl({Kind::TrackPan, 0, 0, 0, {}}, {0.0f, false, 0, false}, g, rig.engine.transport());
    CHECK_NEAR(ctl.pan.load(), -1.0, 1e-6);
    engine::applyControl({Kind::TrackSend, 0, 0, 0, {}}, {0.5f, false, 0, false}, g, rig.engine.transport());
    CHECK_NEAR(ctl.sends[0].load(), model::faderPositionToGain(0.5f), 1e-5);
    CHECK(! engine::applyControl({Kind::TrackSend, 0, 0, 7, {}}, {0.5f, false, 0, false}, g, rig.engine.transport())); // no such send
    CHECK(! engine::applyControl({Kind::TrackVolume, 99, 0, 0, {}}, {0.5f, false, 0, false}, g, rig.engine.transport()));

    // Buttons: a note toggles, a CC follows its value.
    CHECK(ctl.active.load());
    engine::applyControl({Kind::TrackActivator, 0, 0, 0, {}}, {1.0f, false, 0, true}, g, rig.engine.transport());
    CHECK(! ctl.active.load());
    engine::applyControl({Kind::TrackActivator, 0, 0, 0, {}}, {1.0f, false, 0, false}, g, rig.engine.transport());
    CHECK(ctl.active.load());
    engine::applyControl({Kind::TrackSolo, 0, 0, 0, {}}, {1.0f, false, 0, false}, g, rig.engine.transport());
    CHECK(ctl.solo.load());

    // Device parameter on the EQ (device index 1): -12..12 dB, normalised 0.75 -> +6 dB.
    ControlTarget gain{Kind::DeviceParameter, 0, 1, 0, "GlobalGain"};
    CHECK(engine::applyControl(gain, {0.75f, false, 0, false}, g, rig.engine.transport()));
    CHECK_NEAR(*engine::readControl(gain, g, rig.engine.transport()), 0.75, 1e-4);
    auto* eq = g->nodes[0].processorForModelDevice[1];
    REQUIRE(eq != nullptr);
    int idx = -1;
    for (size_t i = 0; i < eq->parameters().size(); ++i)
        if (eq->parameters()[i].id == "GlobalGain")
            idx = (int) i;
    CHECK_NEAR(eq->getParameter(idx), 6.0, 1e-3);
    CHECK(! engine::applyControl({Kind::DeviceParameter, 0, 1, 0, "NoSuchParam"}, {0.5f, false, 0, false}, g, rig.engine.transport()));

    // Device on/off and transport.
    engine::applyControl({Kind::DeviceOn, 0, 1, 0, {}}, {0.0f, false, 0, false}, g, rig.engine.transport());
    CHECK(eq->isBypassed());
    CHECK(! rig.engine.transport().isPlaying());
    engine::applyControl({Kind::TransportToggle, 0, 0, 0, {}}, {1.0f, false, 0, true}, g, rig.engine.transport());
    rig.engine.renderBlock(std::array<float*, 2>{std::vector<float>(64).data(), std::vector<float>(64).data()}.data(), 2, 64);
    CHECK(rig.engine.transport().isPlaying());
}

TEST_CASE("midi transport: Stop stops first and returns to the start when pressed again")
{
    engine::Transport transport;
    transport.play();
    transport.seekNow(8.0);
    transport.beginBlock();
    const ControlTarget stop{Kind::TransportStop, 0, 0, 0, {}};
    const ControlChange press{1.0f, false, 0, true};
    engine::applyControl(stop, press, nullptr, transport);
    transport.beginBlock();
    CHECK(! transport.isPlaying());
    CHECK_NEAR(transport.positionBeats(), 8.0, 1e-9);
    engine::applyControl(stop, press, nullptr, transport);
    transport.beginBlock();
    CHECK_NEAR(transport.positionBeats(), 0.0, 1e-9);
}

TEST_CASE("midi manager: learn, roles and routing of simulated input")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    midi::MidiManager mm;
    mm.postToMessageThread = [](std::function<void()> f) { f(); };
    std::vector<std::pair<ControlTarget, ControlChange>> got;
    mm.onControl = [&](const ControlTarget& t, const ControlChange& c) { got.push_back({t, c}); };
    int changed = 0;
    mm.onMappingsChanged = [&] { ++changed; };

    // Learn: the next CC becomes the mapping.
    ControlTarget vol{Kind::TrackVolume, 2, 0, 0, {}};
    mm.beginLearn(vol);
    mm.handleMessage(juce::MidiMessage::controllerEvent(5, 74, 100), false, true);
    pumpMessages();
    REQUIRE(mm.mappings().size() == 1);
    CHECK(mm.mappings()[0].channel == 5);
    CHECK(mm.mappings()[0].number == 74);
    CHECK(changed >= 1);

    // The mapped CC controls the target (and is not forwarded as a track message).
    mm.handleMessage(juce::MidiMessage::controllerEvent(5, 74, 127), true, true);
    pumpMessages();
    REQUIRE(got.size() == 1);
    CHECK(got[0].first == vol);
    CHECK_NEAR(got[0].second.value, 1.0, 1e-6);
    juce::MidiBuffer buf;
    mm.popForAudio(buf, 256, 48000.0);
    CHECK(buf.getNumEvents() == 0);

    // A Remote-only input never reaches the instruments; a Track-only input never maps.
    mm.handleMessage(juce::MidiMessage::noteOn(1, 60, (juce::uint8) 100), false, true);
    mm.popForAudio(buf, 256, 48000.0);
    CHECK(buf.getNumEvents() == 0);
    mm.handleMessage(juce::MidiMessage::controllerEvent(5, 74, 10), true, false);
    pumpMessages();
    CHECK(got.size() == 1);
    mm.popForAudio(buf, 256, 48000.0);
    CHECK(buf.getNumEvents() == 1); // the unmapped-role CC went to the track side

    // Relative mapping and note buttons.
    midi::Mapping rel;
    rel.channel = 1;
    rel.number = 10;
    rel.mode = midi::MapMode::Relative2sComplement;
    rel.target = {Kind::TrackPan, 0, 0, 0, {}};
    mm.addMapping(rel);
    midi::Mapping note;
    note.channel = 1;
    note.isNote = true;
    note.number = 40;
    note.target.kind = Kind::TransportToggle;
    mm.addMapping(note);
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 10, 127), false, true); // -1 tick
    mm.handleMessage(juce::MidiMessage::noteOn(1, 40, (juce::uint8) 100), false, true);
    pumpMessages();
    REQUIRE(got.size() == 3);
    CHECK(got[1].second.relative);
    CHECK(got[1].second.ticks == -1);
    CHECK(got[2].second.trigger);
}

TEST_CASE("midi clock: 24 ticks per beat land on the right samples")
{
    // 100 samples per beat: ticks every 4.1667 samples. Block of 100 samples from beat 0.
    std::vector<int> offsets;
    midi::forEachClockTick(0.0, 100, 100.0, [&](int o) { offsets.push_back(o); });
    CHECK(offsets.size() == 24);
    CHECK(offsets.front() == 0);
    CHECK(offsets[6] == 25); // quarter of a beat
    // A block starting mid-way only gets the ticks inside it.
    offsets.clear();
    midi::forEachClockTick(0.5, 50, 100.0, [&](int o) { offsets.push_back(o); });
    CHECK(offsets.size() == 12);
    CHECK(offsets.front() == 0);
    // Consecutive blocks never duplicate or skip a tick.
    int total = 0;
    for (int b = 0; b < 8; ++b)
        midi::forEachClockTick(b * 0.3, 30, 100.0, [&](int) { ++total; });
    CHECK(total == 58); // ticks in [0, 2.4) beats: ceil(2.4 * 24) = 58
}

TEST_CASE("midi clock: start/continue/stop/SPP and ticks reach the sink in order")
{
    midi::MidiClockOut clock;
    std::mutex m;
    std::vector<std::vector<int>> got;
    clock.sink = [&](const juce::uint8* b, int n) {
        std::lock_guard lock(m);
        got.push_back({b, b + n});
    };
    clock.setEnabled(true);

    const double t0 = juce::Time::getMillisecondCounterHiRes() * 0.001;
    clock.transportBlock({true, false, 0.0}, t0);           // play from 0 -> Start
    clock.clockSegment(0.0, 0, 100, 100.0, 48000.0, t0);    // 24 ticks within ~2 ms
    clock.transportBlock({false, true, 1.0}, t0 + 0.001);   // stop
    clock.transportBlock({true, false, 2.0}, t0 + 0.002);   // play from beat 2 -> SPP 8 + Continue
    juce::Thread::sleep(120);

    std::lock_guard lock(m);
    REQUIRE(got.size() >= 28);
    CHECK(got[0] == std::vector<int>{0xFA});
    int ticks = 0, stops = 0, conts = 0;
    for (const auto& e : got)
    {
        ticks += e[0] == 0xF8;
        stops += e[0] == 0xFC;
        conts += e[0] == 0xFB;
        if (e[0] == 0xF2)
        {
            REQUIRE(e.size() == 3);
            CHECK(e[1] == 8); // beat 2 == 8 sixteenth notes
        }
    }
    CHECK(ticks == 24);
    CHECK(stops == 1);
    CHECK(conts == 1);
}

#include "core/InputRouting.h"

TEST_CASE("MIDI input: port and channel metadata survive FIFO ordering and bounded variable-size messages")
{
    juce::ScopedJuceInitialiser_GUI init;
    midi::MidiManager manager;
    const auto a = model::midiPortToken("port-a"), b = model::midiPortToken("port-b");
    manager.handleMessage(juce::MidiMessage::noteOn(2, 60, (juce::uint8) 100), true, false, a);
    manager.handleMessage(juce::MidiMessage::noteOn(3, 61, (juce::uint8) 100), true, false, a);
    manager.handleMessage(juce::MidiMessage::noteOn(2, 62, (juce::uint8) 100), true, false, b);
    const uint8_t data[] = {1, 2, 3, 4, 5};
    manager.handleMessage(juce::MidiMessage::createSysExMessage(data, 5), true, false, a);
    midi::InputBlock sources;
    juce::MidiBuffer all, routed;
    all.ensureSize(midi::InputBlock::bufferCapacity);
    routed.ensureSize(midi::InputBlock::bufferCapacity);
    manager.popForAudio(all, 128, 48000, &sources);
    CHECK(all.getNumEvents() == 4);
    sources.addTo(routed, a, 2);
    CHECK(routed.getNumEvents() == 2); // channel 2 note and channel-neutral SysEx from port a
    for (const auto event : routed)
        if (event.numBytes == 3) CHECK(event.data[1] == 60);
    std::vector<uint8_t> huge((size_t) midi::InputBlock::maxBytes, 0);
    manager.handleMessage(juce::MidiMessage::createSysExMessage(huge.data(), (int) huge.size()), true, false, b);
    all.clear();
    manager.popForAudio(all, 128, 48000, &sources);
    CHECK(all.isEmpty());
    CHECK(sources.count == 0);
    CHECK(manager.droppedInputEvents.load() == 1);
}

#include "midi/MidiCapture.h"

TEST_CASE("capture midi: the latest passage becomes notes on whole bars; pauses and earlier takes are left out")
{
    midi::MidiCapture capture;
    CHECK(! capture.available());
    auto on = [](int note, float vel) { return juce::MidiMessage::noteOn(1, note, vel); };
    auto off = [](int note) { return juce::MidiMessage::noteOff(1, note); };

    // an old passage, then a long pause, then the passage we want (transport stopped: wall clock timing at 120 BPM)
    capture.record(on(40, 0.5f), 1.0, 0, false);
    capture.record(off(40), 1.5, 0, false);
    capture.record(on(60, 0.8f), 100.0, 0, false);
    capture.record(off(60), 100.5, 0, false);
    capture.record(on(64, 1.0f), 101.0, 0, false);
    capture.record(off(64), 101.25, 0, false);
    CHECK(capture.available());
    const auto result = capture.take(102.0, 120.0, 4.0);
    REQUIRE(result.has_value());
    REQUIRE(result->notes.size() == 2);
    CHECK(! result->wasPlaying);
    CHECK(result->notes[0].pitch == 60);
    CHECK_NEAR(result->notes[0].start, 0.0, 1e-9);      // free playing starts at the first note
    CHECK_NEAR(result->notes[0].duration, 1.0, 1e-9);    // 0.5 s at 120 BPM
    CHECK(result->notes[1].pitch == 64);
    CHECK_NEAR(result->notes[1].start, 2.0, 1e-9);       // one second later
    CHECK_NEAR(result->notes[1].duration, 0.5, 1e-9);
    CHECK_NEAR(result->length, 4.0, 1e-9);               // rounded up to a whole bar
    CHECK(! capture.available());                         // taking empties the buffer
    CHECK(! capture.take(103.0, 120.0, 4.0).has_value());

    // played while the transport ran: timeline positions, starting on the bar of the first note; a held note is closed at the end
    capture.record(on(48, 0.6f), 10.0, 9.5, true);
    capture.record(off(48), 10.5, 10.5, true);
    capture.record(on(52, 0.6f), 11.0, 11.0, true); // still held
    const auto timeline = capture.take(11.5, 120.0, 4.0);
    REQUIRE(timeline.has_value());
    CHECK(timeline->wasPlaying);
    CHECK_NEAR(timeline->startBeats, 8.0, 1e-9);          // bar containing beat 9.5
    REQUIRE(timeline->notes.size() == 2);
    CHECK_NEAR(timeline->notes[0].start, 1.5, 1e-9);      // 9.5 - 8
    CHECK_NEAR(timeline->notes[0].duration, 1.0, 1e-9);
    CHECK(timeline->notes[1].pitch == 52);
    CHECK_NEAR(timeline->notes[1].start, 3.0, 1e-9);
    CHECK(timeline->notes[1].duration >= 0.25);
    CHECK_NEAR(timeline->length, 4.0, 1e-9);

    // releases of notes held before the passage are dropped
    capture.record(off(70), 20.0, 0, false);
    capture.record(on(61, 0.5f), 20.5, 0, false);
    capture.record(off(61), 21.0, 0, false);
    const auto stray = capture.take(22.0, 120.0, 4.0);
    REQUIRE(stray.has_value());
    CHECK(stray->notes.size() == 1);
}

TEST_CASE("track mappings: regular returns Main device and send controls follow deletion and undo identities")
{
    std::vector<midi::Mapping> mappings(5);
    mappings[0].target = {Kind::TrackVolume, 1, 0, 0, {}};
    mappings[1].target = {Kind::TrackSend, 0, 0, 1, {}};
    mappings[2].target = {Kind::DeviceParameter, 2, 0, 0, "Gain"};
    mappings[3].target = {Kind::TrackVolume, 4, 0, 0, {}};
    mappings[4].target = {Kind::Tempo, 0, 0, 0, {}};
    const std::vector<int> before{10, 11, 20, 21, -1}, after{10, 21, -1};
    midi::rebindTrackMappings(before, after, {20, 21}, {21}, mappings);
    CHECK(mappings[0].target.track == -1); CHECK(mappings[1].target.index == 0);
    CHECK(mappings[2].target.track == -1); CHECK(mappings[3].target.track == 2);
    CHECK(mappings[4].target.track == 0);
    midi::rebindTrackMappings(after, before, {21}, {20, 21}, mappings);
    CHECK(mappings[0].target.track == 1); CHECK(mappings[1].target.index == 1);
    CHECK(mappings[2].target.track == 2); CHECK(mappings[3].target.track == 4);
    midi::rebindTrackMappings(before, {10, 11, 20, -1}, {20, 21}, {20}, mappings);
    CHECK(mappings[1].target.index == -1); // never redirects B's mapping to A
}

namespace
{
// A hosted plug-in that reports edits from its own window (UI-65), for the Map mode watcher (MIDI-10).
class TouchPlugin final : public devices::DeviceProcessor
{
public:
    explicit TouchPlugin(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            infos_.push_back(devices::makeParam("id" + std::to_string(i), "Param " + std::to_string(i), 0, 1, 0.5f));
            edits_.push_back({});
        }
    }
    std::string name() const override { return "Touch"; }
    bool isHostedPlugin() const override { return true; }
    void prepare(double, int) override {}
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    const std::vector<devices::ParameterInfo>& parameters() const override { return infos_; }
    uint32_t handEditTotal() const override { return total_; }
    HandEdit handEdit(int i) const override { return edits_[(size_t) i]; }
    void edit(int i, bool gesture) { auto& e = edits_[(size_t) i]; ++e.serial; e.gesture = gesture; ++total_; }
    void release(int i) { edits_[(size_t) i].gesture = false; ++total_; }

private:
    std::vector<devices::ParameterInfo> infos_;
    std::vector<HandEdit> edits_;
    uint32_t total_ = 0;
};
} // namespace

TEST_CASE("router: Map mode picks the parameter touched in a plug-in window")
{
    engine::EngineGraph graph;
    graph.nodes.resize(2);
    graph.nodes[1].controlIndex = 4;
    TouchPlugin plugin(20);
    plugin.edit(7, false); // before Map mode: not a touch
    graph.nodes[1].processorForModelDevice = {nullptr, &plugin};

    engine::TouchedParameterWatch watch;
    CHECK(! watch.poll(&graph)); // first look only takes a snapshot
    CHECK(! watch.poll(&graph));

    plugin.edit(3, true); // the user grabs a knob in the plug-in's window
    auto touch = watch.poll(&graph);
    REQUIRE(touch.has_value());
    CHECK(touch->target.kind == Kind::DeviceParameter);
    CHECK(touch->target.track == 4);
    CHECK(touch->target.device == 1);
    CHECK(touch->target.param == "id3");
    CHECK(touch->parameterName == "Param 3");
    plugin.release(3);
    CHECK(! watch.poll(&graph)); // letting go is not a new touch

    plugin.edit(5, false); // plug-ins that report edits without gestures
    touch = watch.poll(&graph);
    REQUIRE(touch.has_value());
    CHECK(touch->target.param == "id5");

    for (int i = 0; i < 12; ++i) plugin.edit(i, false); // a preset load changes many at once
    CHECK(! watch.poll(&graph));

    // The touched parameter becomes a learnable target: the next CC maps to it and then drives the plug-in.
    midi::MidiManager mm;
    mm.postToMessageThread = [](std::function<void()> f) { f(); };
    mm.beginLearn(touch->target);
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 74, 10), true, true);
    REQUIRE(mm.mappings().size() == 1);
    CHECK(mm.mappings()[0].target == touch->target);

    watch.reset();
    plugin.edit(2, true);
    CHECK(! watch.poll(&graph)); // after leaving Map mode the next poll starts from a fresh snapshot
}

TEST_CASE("midi manager: learning from a port without Remote turns Remote on for that port only (UI-113)")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    midi::MidiManager mm;
    mm.postToMessageThread = [](std::function<void()> f) { f(); };
    juce::TemporaryFile settings(".json");
    REQUIRE(settings.getFile().replaceWithText(
        R"({"inputs":[{"id":"ui97-keys","name":"Keys","track":true,"remote":false},)"
        R"({"id":"ui97-hui","name":"HUI","track":true,"remote":false}]})"));
    REQUIRE(mm.loadSettings(settings.getFile()));
    juce::StringArray turnedOn;
    mm.onRemoteTurnedOn = [&](const juce::String& name) { turnedOn.add(name); };
    const auto keys = model::midiPortToken("ui97-keys");
    const auto remoteOf = [&](const char* id) {
        juce::TemporaryFile out(".json");
        REQUIRE(mm.saveSettings(out.getFile()));
        const auto parsed = juce::JSON::parse(out.getFile());
        for (const auto& input : *parsed["inputs"].getArray())
            if (input["id"].toString() == id) return (bool) input["remote"];
        return false;
    };

    // Not learning: a track-only port's CC maps nothing and changes no role.
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 20, 90), true, false, keys);
    CHECK(mm.mappings().empty()); CHECK(turnedOn.isEmpty()); CHECK(! remoteOf("ui97-keys"));

    // Learning: the knob on that port is learned and its Remote role turns on; the other port is untouched.
    ControlTarget vol{Kind::TrackVolume, 0, 0, 0, {}};
    mm.beginLearn(vol);
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 21, 90), true, false, keys);
    REQUIRE(mm.mappings().size() == 1);
    CHECK(mm.mappings()[0].number == 21);
    CHECK(turnedOn == juce::StringArray{"Keys"});
    CHECK(remoteOf("ui97-keys")); CHECK(! remoteOf("ui97-hui"));
}

TEST_CASE("MIDI-11: endless encoders are recognised from their stream, absolute knobs are left alone")
{
    const auto feed = [](std::vector<int> values) {
        midi::EncoderDetector d;
        auto mode = midi::MapMode::Absolute;
        for (int v : values) mode = d.observe(v);
        return mode;
    };
    // Absolute knobs: every value differs from the one before, also when resting at an end.
    CHECK(feed({10, 11, 12, 13, 14, 13, 12}) == midi::MapMode::Absolute);
    CHECK(feed({120, 124, 125, 126, 127, 127, 127, 127}) == midi::MapMode::Absolute);
    CHECK(feed({3, 1, 0, 0, 0, 0}) == midi::MapMode::Absolute);
    // Two's complement (the MiniLab 3 jumping between the ends when read as absolute): 1 up, 127 down.
    CHECK(feed({1, 1, 1}) == midi::MapMode::Relative2sComplement);
    CHECK(feed({1, 1, 1, 2, 127, 127}) == midi::MapMode::Relative2sComplement);
    CHECK(feed({127, 127, 127, 126}) == midi::MapMode::Relative2sComplement);
    // Signed bit: 1 up, 65 down. Binary offset: 65 up, 63 down.
    CHECK(feed({1, 1, 1, 65, 65}) == midi::MapMode::RelativeSignedBit);
    CHECK(feed({65, 65, 65, 66}) == midi::MapMode::RelativeBinaryOffset);
    CHECK(feed({63, 63, 63, 65}) == midi::MapMode::RelativeBinaryOffset);
}

TEST_CASE("MIDI-11: a learned knob that sends relative steps switches its mapping and moves smoothly")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    midi::MidiManager mm;
    mm.postToMessageThread = [](std::function<void()> f) { f(); };
    std::vector<ControlChange> got;
    mm.onControl = [&](const ControlTarget&, const ControlChange& c) { got.push_back(c); };
    int saved = 0;
    mm.onMappingsChanged = [&] { ++saved; };
    mm.beginLearn({Kind::TrackPan, 0, 0, 0, {}});
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 74, 1), false, true);
    REQUIRE(mm.mappings().size() == 1);
    CHECK(mm.mappings()[0].mode == midi::MapMode::Absolute);
    const int learnedSaves = saved;
    for (int i = 0; i < 6; ++i) mm.handleMessage(juce::MidiMessage::controllerEvent(1, 74, 1), false, true);
    CHECK(mm.mappings()[0].mode == midi::MapMode::Relative2sComplement);
    CHECK(saved == learnedSaves + 1); // stored once, with the set's mappings
    REQUIRE(got.size() == 6);
    CHECK(got.back().relative);
    CHECK(got.back().ticks == 1);
    mm.handleMessage(juce::MidiMessage::controllerEvent(1, 74, 127), false, true);
    CHECK(got.back().relative);
    CHECK(got.back().ticks == -1); // turning back is one click down, not a jump to the top
}

TEST_CASE("MIDI-11: frequency knobs travel logarithmically from MIDI, like on the device face")
{
    const auto freq = devices::makeParam("Filter_Frequency", "Frequency", 20.0f, 20000.0f, 10000.0f, "Hz");
    CHECK_NEAR(engine::parameterFromPosition(freq, 0.0f), 20.0, 1e-3);
    CHECK_NEAR(engine::parameterFromPosition(freq, 0.5f), std::sqrt(20.0 * 20000.0), 0.5); // ~632 Hz at the middle
    CHECK_NEAR(engine::parameterFromPosition(freq, 1.0f), 20000.0, 0.5);
    CHECK_NEAR(engine::parameterPosition(freq, 632.456f), 0.5, 1e-4);
    // Ten clicks up from the bottom stay in the bass instead of jumping to ~1.6 kHz.
    CHECK(engine::parameterFromPosition(freq, 10.0f / 128.0f) < 40.0f);
    const auto gain = devices::makeParam("Gain", "Gain", -35.0f, 35.0f, 0.0f, "dB");
    CHECK_NEAR(engine::parameterFromPosition(gain, 0.5f), 0.0, 1e-5);
    const auto narrow = devices::makeParam("VibratoRate", "Vibrato Rate", 4.0f, 7.5f, 5.5f, "Hz");
    CHECK_NEAR(engine::parameterFromPosition(narrow, 0.5f), 5.75, 1e-5);
}

#include "core/Edit.h"
#include "engine/AutomationCapture.h"

TEST_CASE("MIDI-11: a MIDI knob on an Auto Filter's Freq is recorded by Automation Arm")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager mm;
    engine::AudioEngine engine{host, mm};
    auto r = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
    REQUIRE(r);
    auto& song = *r.song;
    model::Device filter;
    filter.kind = model::DeviceKind::Native;
    filter.type = "AutoFilter2";
    filter.parameters.push_back({"Filter_Frequency", 10000.0, -1, {}});
    model::allocateDeviceIds(song, filter);
    song.tracks[0].devices.push_back(filter);
    const int slot = (int) song.tracks[0].devices.size() - 1;
    const int targetId = song.tracks[0].devices.back().parameters[0].automationTargetId;
    engine.loadSong(song);
    auto* graph = engine.latestGraph();
    REQUIRE(graph != nullptr);
    const ControlTarget knob{Kind::DeviceParameter, 0, slot, 0, "Filter_Frequency"};

    engine::AutomationCapture capture;
    capture.begin();
    engine.transport().setPosition(4.0);
    engine.transport().play();
    capture.poll(song, *graph, 4.0);
    REQUIRE(engine::applyControl(knob, {0.0f, false, 0, false}, graph, engine.transport()));
    capture.poll(song, *graph, 4.1);
    for (int i = 0; i < 20; ++i) engine::applyControl(knob, {0.0f, true, 2, false}, graph, engine.transport());
    capture.poll(song, *graph, 4.2);
    REQUIRE(capture.touched());
    const auto touched = capture.finish(song, *graph, 5.0);
    const model::AutomationEnvelope* lane = nullptr;
    for (const auto& t : touched) if (t.envelope.targetId == targetId) lane = &t.envelope;
    REQUIRE(lane != nullptr);
    CHECK_NEAR(lane->points.back().value, 20.0 * std::pow(1000.0, 40.0 / 128.0), 0.5); // 40 clicks up from 20 Hz: ~173 Hz
}

TEST_CASE("UI-118: switching a device back on gives its parameter lanes back to their automation")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager mm;
    engine::AudioEngine engine{host, mm};
    auto r = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
    REQUIRE(r);
    auto& song = *r.song;
    model::Device filter;
    filter.kind = model::DeviceKind::Native;
    filter.type = "AutoFilter2";
    model::allocateDeviceIds(song, filter);
    song.tracks[0].devices.push_back(filter);
    const int slot = (int) song.tracks[0].devices.size() - 1;
    engine.loadSong(song);
    auto* graph = engine.latestGraph();
    REQUIRE(graph != nullptr);
    auto& controls = (*graph->controls)[0];
    using K = engine::AutomationBinding::Kind;
    const int param = engine::automationOverrideKey(K::DeviceParam, 3, slot), on = engine::automationOverrideKey(K::DeviceOn, 0, slot);
    const ControlTarget power{Kind::DeviceOn, 0, slot, 0, {}};
    CHECK(engine::applyControl(power, {0.0f, false, 0, false}, graph, engine.transport())); // off
    engine::setAutomationOverridden(controls, param, true);
    engine::setAutomationOverridden(controls, on, true);
    CHECK(engine::applyControl(power, {0.0f, false, 0, false}, graph, engine.transport())); // still off: nothing given back
    CHECK(engine::isAutomationOverridden(controls, param));
    CHECK(engine::applyControl(power, {1.0f, false, 0, false}, graph, engine.transport())); // on again
    CHECK(! engine::isAutomationOverridden(controls, param));
    CHECK(engine::isAutomationOverridden(controls, on)); // the hand chose the device's state: its On lane stays let go
}

TEST_CASE("UI-118: an Auto Filter Freq lane plays without letting go of its knob")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager mm;
    engine::AudioEngine engine{host, mm};
    auto r = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
    REQUIRE(r);
    auto& song = *r.song;
    for (int i = 0; i < 3; ++i)
    {
        model::Device filter;
        filter.kind = model::DeviceKind::Native;
        filter.type = "AutoFilter2";
        filter.enabled = i == 1;
        filter.parameters.push_back({"Filter_Frequency", 1000.0, -1, {}});
        model::allocateDeviceIds(song, filter);
        song.tracks[0].devices.push_back(filter);
    }
    const int slot = (int) song.tracks[0].devices.size() - 2;
    model::AutomationEnvelope lane;
    lane.targetId = song.tracks[0].devices[(size_t) slot].parameters[0].automationTargetId;
    lane.points = {{-63072000.0, 200.0}, {0.0, 200.0}, {16.0, 12000.0}, {32.0, 60.0}};
    song.tracks[0].automation.push_back(lane);
    engine.loadSong(song);
    auto* graph = engine.latestGraph();
    REQUIRE(graph != nullptr);
    std::vector<float> l(512), rr(512);
    float* out[2] = {l.data(), rr.data()};
    engine.transport().setPosition(0.0);
    engine.transport().play();
    for (int b = 0; b < 2000; ++b) engine.renderBlock(out, 2, 512);
    const int key = engine::automationOverrideKey(engine::AutomationBinding::Kind::DeviceParam, 0, slot);
    for (int index = 0; index < 64; ++index)
        CHECK(! engine::isAutomationOverridden((*graph->controls)[0], engine::automationOverrideKey(engine::AutomationBinding::Kind::DeviceParam, index, slot)));
    (void) key;
    CHECK(! engine::automationOverridden(*graph));
}

TEST_CASE("DJ: a controller can learn separate studio and deck functions on the same CC")
{
    juce::ScopedJuceInitialiser_GUI init;
    midi::MidiManager mm;
    mm.postToMessageThread = [](std::function<void()> f) { f(); };
    ControlTarget got;
    mm.onControl = [&](const ControlTarget& t, const ControlChange&) { got = t; };
    const ControlTarget pan{Kind::TrackPan, 3, 0, 0, {}};
    const ControlTarget filter{Kind::Dj, 1, 0, static_cast<int>(midi::DjControl::Filter), {}};
    auto send = [&] { mm.handleMessage(juce::MidiMessage::controllerEvent(2, 16, 92), true, true); };
    mm.beginLearn(pan);
    send();
    mm.setDjMode(true);
    mm.beginLearn(filter);
    send();
    REQUIRE(mm.mappings().size() == 2);
    juce::TemporaryFile tmp(".json");
    REQUIRE(midi::saveMappings(tmp.getFile(), mm.mappings()));
    std::vector<midi::Mapping> restored;
    REQUIRE(midi::loadMappings(tmp.getFile(), restored));
    CHECK(restored == mm.mappings());
    mm.setMappings(restored);
    send();
    CHECK(got == filter);
    mm.setDjMode(false);
    send();
    CHECK(got == pan);
}
