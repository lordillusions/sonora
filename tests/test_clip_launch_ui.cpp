#include "TestFramework.h"
#include "engine/ClipLauncher.h"
#include "engine/ControlRouter.h"
#include "gfx/SkiaCanvasComponent.h"
#include "io/als/AlsReader.h"
#include "midi/MappingStore.h"
#include "midi/MidiManager.h"
#include "ui/views/MainLayout.h"
#include "ui/views/SessionView.h"
#include "ui/TrackMenu.h"

using namespace sonora;
namespace
{
struct ClipMapUi
{
    juce::ScopedJuceInitialiser_GUI init;
    midi::MidiManager midi;
    model::Song song;
    engine::SampleCache samples;
    std::unique_ptr<engine::EngineGraph> graph;
    engine::Transport transport;
    ui::UiContext ctx;
    std::unique_ptr<ui::MainLayout> root;
    std::vector<midi::ControlChange> changes;
    ClipMapUi()
    {
        auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml")); REQUIRE(loaded);
        song = std::move(*loaded.song); song.globalQuantisation = 0;
        song.tracks[0].slots[1].clip->launchMode = 1;
        devices::BuildContext context; graph = engine::buildGraph(song, context, samples).graph;
        ctx.song = &song; ctx.controls = graph->controls; ctx.graph = graph.get(); ctx.transport = &transport; ctx.midi = &midi;
        ctx.browserVisible = ctx.detailVisible = ctx.ioVisible = false; ctx.mainView = ui::MainView::Session;
        ctx.mappedControl = [&](const auto& target, const auto& change) {
            changes.push_back(change);
            if (ctx.song) engine::applySessionClipControl(target, change, *ctx.song, graph.get(), transport);
        };
        midi.onControl = ctx.mappedControl;
        midi.postToMessageThread = [](std::function<void()> f) { f(); };
        root = std::make_unique<ui::MainLayout>(ctx); root->setBounds({0, 0, 1200, 700}); root->layout();
    }
    void clickClip(bool right = false)
    {
        ui::MouseEvent e; const auto& m = ctx.theme.metrics;
        ui::SessionView* session = nullptr;
        for (const auto& child : root->children())
            if (auto* view = dynamic_cast<ui::SessionView*>(child.get())) session = view;
        REQUIRE(session);
        const auto origin = session->boundsInRoot();
        e.x = origin.x + 8;
        e.y = origin.y + m.sessionHeaderHeight + 1 + m.sessionSlotHeight * 1.5f; e.right = right;
        root->dispatchMouseDown(e); root->dispatchMouseUp(e);
    }
    bool key(int code, bool command = false)
    {
        ui::KeyEvent event; event.keyCode = code; event.textChar = (uint32_t) code; event.cmd = command;
        return root->dispatchKey(event);
    }
    void assignKey()
    {
        CHECK(key('K', true)); CHECK(ctx.keyMapMode); clickClip();
        REQUIRE(ctx.mapSelection); CHECK(key('J')); CHECK(key('K', true)); CHECK(! ctx.keyMapMode);
    }
};
}

TEST_CASE("session view: dragging a clip by its body moves it to another scene, Cmd/Ctrl copies, undo restores")
{
    ClipMapUi rig;
    model::EditHistory history;
    rig.ctx.applyEdit = [&](model::EditCommand command) { history.perform(rig.song, std::move(command)); };
    ui::SessionView* session = nullptr;
    for (const auto& child : rig.root->children())
        if (auto* view = dynamic_cast<ui::SessionView*>(child.get())) session = view;
    REQUIRE(session);
    const auto& m = rig.ctx.theme.metrics;
    const auto origin = session->boundsInRoot();
    const auto drag = [&](int from, int to, bool command) {
        ui::MouseEvent e;
        e.x = origin.x + 40;
        e.y = origin.y + m.sessionHeaderHeight + 1 + m.sessionSlotHeight * ((float) from + 0.5f);
        rig.root->dispatchMouseDown(e);
        e.y = origin.y + m.sessionHeaderHeight + 1 + m.sessionSlotHeight * ((float) to + 0.5f); e.cmd = command;
        rig.root->dispatchMouseDrag(e); rig.root->dispatchMouseUp(e);
    };
    const auto has = [&](int scene) { return rig.song.tracks[0].slots[(size_t) scene].clip.has_value(); };
    REQUIRE(has(1)); REQUIRE(! has(0));
    drag(1, 0, false); CHECK(has(0)); CHECK(! has(1));
    drag(0, 1, true); CHECK(has(0)); CHECK(has(1));
    history.undo(rig.song); history.undo(rig.song);
    CHECK(! has(0)); CHECK(has(1));

    // Cmd/Ctrl held from the press on: afterwards the copy is selected, not the track (Delete must not delete it).
    ui::MouseEvent held;
    held.cmd = true;
    held.x = origin.x + 40;
    held.y = origin.y + m.sessionHeaderHeight + 1 + m.sessionSlotHeight * 1.5f;
    rig.root->dispatchMouseDown(held);
    held.y = origin.y + m.sessionHeaderHeight + 1 + m.sessionSlotHeight * 0.5f;
    rig.root->dispatchMouseDrag(held); rig.root->dispatchMouseUp(held);
    CHECK(has(0)); CHECK(has(1));
    CHECK(! rig.ctx.sessionTrackSelection);
}

TEST_CASE("session view: Cut, Copy and Paste a clip from the context menu and the keyboard")
{
    ClipMapUi rig;
    model::EditHistory history;
    rig.ctx.applyEdit = [&](model::EditCommand command) { history.perform(rig.song, std::move(command)); };
    ui::SessionView* session = nullptr;
    for (const auto& child : rig.root->children())
        if (auto* view = dynamic_cast<ui::SessionView*>(child.get())) session = view;
    REQUIRE(session);
    const auto has = [&](int scene) { return rig.song.tracks[0].slots[(size_t) scene].clip.has_value(); };
    const auto at = [&](int scene) { return model::ClipLocation::session(0, rig.song.tracks[0].slots[(size_t) scene].clip->uid, scene); };
    const auto action = [](std::vector<ui::MenuAction> actions, const std::string& label) {
        for (auto& a : actions) if (a.label == label) return a;
        return ui::MenuAction{};
    };
    REQUIRE(has(1)); REQUIRE(! has(0));
    CHECK(! action(ui::sessionSlotContextActions(rig.ctx, 0, 0), "Paste").enabled); // nothing copied yet

    auto copy = action(ui::clipContextActions(rig.ctx, at(1)), "Copy");
    REQUIRE(copy.enabled); copy.run();
    auto paste = action(ui::sessionSlotContextActions(rig.ctx, 0, 0), "Paste");
    REQUIRE(paste.enabled); paste.run();
    CHECK(has(0)); CHECK(has(1));
    CHECK(rig.song.tracks[0].slots[0].clip->uid != rig.song.tracks[0].slots[1].clip->uid);

    auto cut = action(ui::clipContextActions(rig.ctx, at(0)), "Cut");
    REQUIRE(cut.enabled); cut.run();
    CHECK(! has(0));

    const auto press = [&](char letter) {
        ui::KeyEvent key;
        key.keyCode = letter; key.textChar = (uint32_t) letter; key.cmd = true;
        return rig.root->dispatchKey(key); // the route a real key press takes
    };
    rig.ctx.selectedTrack = 0; rig.ctx.sessionTrackSelection = false; rig.ctx.selectedSessionScene = 0;
    CHECK(press('v')); CHECK(has(0));
    CHECK(press('x')); CHECK(! has(0));
    rig.ctx.selectedClipTrack = 0; rig.ctx.selectedClipScene = 1; rig.ctx.selectedClipUid = at(1).uid;
    CHECK(press('c'));
    CHECK(press('v')); CHECK(has(0));
}

TEST_CASE("clip mapping UI: real MIDI map click learns a painted Session slot without launching it")
{
    ClipMapUi rig;
    CHECK(rig.key('M', true)); CHECK(rig.ctx.midiMapMode);
    rig.clickClip(); REQUIRE(rig.ctx.mapSelection);
    CHECK(rig.ctx.mapSelection->kind == midi::ControlTarget::Kind::SessionClip);
    CHECK(rig.midi.isLearning()); CHECK(rig.changes.empty());
    rig.midi.handleMessage(juce::MidiMessage::noteOn(2, 40, (juce::uint8) 64), false, true);
    rig.midi.handleMessage(juce::MidiMessage::noteOff(2, 40), false, true);
    CHECK(rig.changes.empty()); REQUIRE(rig.midi.mappings().size() == 1);
    CHECK(rig.key('M', true));
    rig.midi.handleMessage(juce::MidiMessage::noteOn(2, 40, (juce::uint8) 64), true, true);
    REQUIRE(rig.changes.size() == 1); CHECK_NEAR(rig.changes[0].value, 64.0 / 127, 1e-7);
    CHECK((*rig.graph->controls)[0].queuedSlot.load() == 1);
    rig.midi.handleMessage(juce::MidiMessage::noteOff(2, 40), true, true);
    REQUIRE(rig.changes.size() == 2); CHECK(rig.changes[1].released);
    CHECK((*rig.graph->controls)[0].queuedSlot.load() == engine::TrackControls::kQueuedStop);
}

TEST_CASE("clip mapping UI: computer key learn, auto-repeat, release and removal coexist with MIDI mappings")
{
    ClipMapUi rig;
    midi::Mapping mapping; mapping.isNote = true; mapping.number = 40;
    mapping.target = *midi::sessionClipTarget(rig.song, 0, 1); rig.midi.addMapping(mapping);
    rig.assignKey(); REQUIRE(rig.midi.mappings().size() == 2); CHECK(rig.changes.empty());
    CHECK(rig.key('J')); CHECK(rig.key('J')); REQUIRE(rig.changes.size() == 1);
    CHECK(rig.changes[0].trigger); CHECK_NEAR(rig.changes[0].value, 1, 0);
    CHECK(rig.root->dispatchKeyUp('J')); REQUIRE(rig.changes.size() == 2); CHECK(rig.changes.back().released);
    CHECK(! rig.root->dispatchKeyUp('J'));
    CHECK(rig.key('K', true)); rig.clickClip(true);
    REQUIRE(rig.midi.mappings().size() == 1); CHECK(rig.midi.mappings()[0].keyCode == 0);
    CHECK(rig.key('K', true));
    CHECK(! rig.key('J')); CHECK(rig.changes.size() == 2);
}

TEST_CASE("clip mapping UI: typing and modifiers take priority, focus/view/document changes release held keys")
{
    ClipMapUi rig;
    rig.ctx.browserVisible = true; rig.root->layout();
    CHECK(rig.key('F', true));
    rig.assignKey(); // clicking a mapping target also leaves the prior search focus
    CHECK(rig.key('J')); REQUIRE(rig.changes.size() == 1);
    CHECK(rig.root->dispatchKeyUp('J')); REQUIRE(rig.changes.size() == 2);
    rig.changes.clear();
    CHECK(rig.key('F', true)); CHECK(rig.key('J')); CHECK(rig.changes.empty()); // browser search text
    CHECK(rig.key(juce::KeyPress::escapeKey));
    ui::KeyEvent modified; modified.keyCode = 'J'; modified.textChar = 'J'; modified.ctrl = true;
    CHECK(! rig.root->dispatchKey(modified)); CHECK(rig.changes.empty());
    CHECK(rig.key('J')); REQUIRE(rig.changes.size() == 1);
    gfx::SkiaCanvasComponent canvas(*rig.root);
    canvas.focusLost(juce::Component::focusChangedDirectly);
    REQUIRE(rig.changes.size() == 2); CHECK(rig.changes.back().released);
    CHECK(rig.key('J')); CHECK(rig.key(juce::KeyPress::tabKey));
    CHECK(rig.ctx.mainView == ui::MainView::Arrangement);
    REQUIRE(rig.changes.size() == 4); CHECK(rig.changes.back().released);
    CHECK(! rig.key('J')); CHECK(rig.changes.size() == 4);
    CHECK(rig.key(juce::KeyPress::tabKey)); CHECK(rig.key('J'));
    rig.ctx.song = nullptr; rig.root->layout();
    REQUIRE(rig.changes.size() == 6); CHECK(rig.changes.back().released);
    CHECK(rig.root->heldLaunchKeys().empty()); CHECK(! rig.ctx.mapSelection);
}
