#include "TestFramework.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsNewSet.h"
#include "io/als/AlsWriter.h"
#include "io/als/AlsTemplates.h"
#include "ui/GridMenu.h"
#include "ui/TrackMenu.h"
#include "ui/widgets/Fader.h"
#include "engine/EngineGraph.h"
#include "engine/Transport.h"
#include "ui/widgets/Buttons.h"
#include "ui/views/ArrangementView.h"
#include "ui/views/SessionView.h"
#include "ui/views/MainLayout.h"
#include "gfx/SkiaCanvasComponent.h"

using namespace sonora;
namespace
{
template <class T> T* find(ui::Widget& widget)
{
    if (auto* match = dynamic_cast<T*>(&widget)) return match;
    for (const auto& child : widget.children()) if (auto* match = find<T>(*child)) return match;
    return nullptr;
}
struct MenuRig
{
    std::unique_ptr<model::Song> song;
    model::EditHistory history;
    ui::UiContext ctx;
    std::unique_ptr<ui::MainLayout> root;
    ui::ArrangementView* arrangement = nullptr;
    MenuRig()
    {
        std::string error;
        auto dom = io::createNewSetDom();
        juce::TemporaryFile file(".als");
        REQUIRE(io::writeAlsDom(*dom, file.getFile(), error));
        auto loaded = io::loadAls(file.getFile()); REQUIRE(loaded); song = std::move(loaded.song);
        song->midiClipTemplate = std::make_shared<const std::string>(io::midiClipTemplate());
        ctx.song = song.get(); ctx.browserVisible = ctx.detailVisible = false;
        ctx.applyEdit = [&](model::EditCommand cmd) { history.perform(*song, std::move(cmd)); };
        root = std::make_unique<ui::MainLayout>(ctx); root->setBounds({0, 0, 1300, 800}); root->layout();
        arrangement = find<ui::ArrangementView>(*root); REQUIRE(arrangement);
    }
    ui::MenuAction action(const std::vector<ui::MenuAction>& actions, const char* name)
    {
        for (const auto& item : actions) if (item.label == name) return item;
        REQUIRE(false); return {};
    }
};
}

TEST_CASE("track context deletion: MIDI audio returns mixed selections Main and recording guards")
{
    for (const int selected : {0, 2, 4})
    {
        MenuRig rig; const auto tracks = rig.song->tracks.size(), returns = rig.song->returns.size();
        rig.ctx.selectedTrack = selected;
        auto item = rig.action(ui::trackContextActions(rig.ctx), "Delete"); REQUIRE(item.enabled); REQUIRE(item.run);
        item.run();
        CHECK(rig.song->tracks.size() == tracks - (selected < 4 ? 1 : 0));
        CHECK(rig.song->returns.size() == returns - (selected == 4 ? 1 : 0));
        CHECK(rig.history.canUndo()); REQUIRE(rig.history.undo(*rig.song));
        CHECK(rig.song->tracks.size() == tracks); CHECK(rig.song->returns.size() == returns);
    }
    MenuRig rig;
    rig.ctx.selectedTrack = 4; rig.ctx.trackSelection = {0, 2, 4, 5};
    auto action = rig.action(ui::trackContextActions(rig.ctx), "Delete"); REQUIRE(action.enabled); action.run();
    CHECK(rig.song->tracks.size() == 2); CHECK(rig.song->returns.empty());
    REQUIRE(rig.history.undo(*rig.song)); rig.ctx.selectTrack(6, false, false);
    CHECK(! rig.action(ui::trackContextActions(rig.ctx), "Delete").enabled);
    rig.ctx.selectTrack(0, false, false); action = rig.action(ui::trackContextActions(rig.ctx), "Delete");
    rig.ctx.recordingRequested = true; action.run(); CHECK(rig.song->tracks.size() == 4);
    CHECK(! rig.action(ui::trackContextActions(rig.ctx), "Delete").enabled);
    rig.ctx.recordingRequested = false; rig.song->tracks[0].id += 10000; action.run(); CHECK(rig.song->tracks.size() == 4);
}

TEST_CASE("track context deletion: header Delete works in both views without deleting a focused clip")
{
    for (const auto view : {ui::MainView::Arrangement, ui::MainView::Session})
    {
        MenuRig rig; rig.ctx.mainView = view; rig.ctx.sessionTrackSelection = true; rig.ctx.selectedTrack = 4; rig.root->layout();
        rig.root->setKeyboardFocus(view == ui::MainView::Arrangement ? (ui::Widget*) rig.arrangement : (ui::Widget*) find<ui::SessionView>(*rig.root));
        ui::KeyEvent key; key.keyCode = juce::KeyPress::backspaceKey;
        REQUIRE(rig.root->dispatchKey(key)); CHECK(rig.song->returns.size() == 1);
    }
}

TEST_CASE("arrangement context: reference order zoom selection insert loop and disabled render commands")
{
    MenuRig rig;
    rig.ctx.arrangementSelection = {true, 4, 12, 0, 1};
    const auto lane = rig.arrangement->lanes()[0];
    ui::MouseEvent point; point.x = 60; point.y = lane.y + 25;
    auto actions = rig.arrangement->gridContextActions(point);
    CHECK(actions[0].label == "Zoom to Time Selection"); CHECK(actions[2].label == "Insert Empty MIDI Clip");
    CHECK(actions[4].label == "Activate Loop");
    CHECK(! rig.action(actions, "Freeze Track").enabled);
    CHECK(! rig.action(actions, "Bounce Track in Place").enabled);
    CHECK(! rig.action(actions, "Bounce to New Track").enabled);
    const double zoom = rig.ctx.pixelsPerBeat;
    rig.action(actions, "Zoom to Time Selection").run(); CHECK(rig.ctx.pixelsPerBeat > zoom); CHECK_NEAR(rig.ctx.scrollBeats, 4, 1e-9);
    actions = rig.arrangement->gridContextActions(point);
    CHECK(actions[0].label == "Zoom Back from Time Selection"); CHECK(actions[0].shortcut == "X");
    actions[0].run(); CHECK_NEAR(rig.ctx.pixelsPerBeat, zoom, 1e-9);
    rig.action(actions, "Insert Empty MIDI Clip").run();
    REQUIRE(rig.song->tracks[0].arrangementClips.size() == 1);
    CHECK_NEAR(rig.song->tracks[0].arrangementClips[0].currentStart, 4, 1e-9);
    CHECK_NEAR(rig.song->tracks[0].arrangementClips[0].currentEnd, 12, 1e-9);
    rig.action(actions, "Activate Loop").run(); CHECK(rig.song->loopOn); CHECK_NEAR(rig.song->loopStart, 4, 1e-9); CHECK_NEAR(rig.song->loopLength, 8, 1e-9);
    actions = rig.arrangement->gridContextActions(point);
    rig.action(actions, "Deactivate Loop").run(); CHECK(! rig.song->loopOn);
    actions = rig.arrangement->gridContextActions(point); rig.ctx.recording = true;
    rig.action(actions, "Insert Empty MIDI Clip").run(); CHECK(rig.song->tracks[0].arrangementClips.size() == 1);
}

TEST_CASE("grid context: inline choice tables five adaptive densities fixed cells and shortcut action state")
{
    juce::ScopedJuceInitialiser_GUI gui;
    ui::GridSettings settings; int changed = 0;
    auto menu = ui::createGridMenu(settings, 4, [&] { ++changed; });
    std::vector<ui::GridChoiceTable*> tables;
    juce::PopupMenu::MenuItemIterator iterator(menu);
    while (iterator.next())
    {
        auto& item = iterator.getItem(); CHECK(! item.subMenu);
        if (auto* table = dynamic_cast<ui::GridChoiceTable*>(item.customComponent.get())) tables.push_back(table);
        if (item.text == "Snap to Grid") { CHECK(item.shortcutKeyDescription == juce::String::fromUTF8("⌘4")); item.action(); CHECK(! settings.snap); }
    }
    REQUIRE(tables.size() == 2);
    int width = 0, height = 0; tables[0]->getIdealSize(width, height); tables[0]->setSize(width, height);
    tables[0]->choose(0); CHECK(settings.density == ui::GridSettings::Density::Widest); CHECK(! settings.fixed);
    tables[0]->choose(4); CHECK(settings.density == ui::GridSettings::Density::Narrowest);
    tables[1]->choose(5); CHECK(settings.fixed); CHECK(settings.fixedIndex == 5); CHECK(changed == 4);
    for (const auto density : {ui::GridSettings::Density::Widest, ui::GridSettings::Density::Wide, ui::GridSettings::Density::Medium, ui::GridSettings::Density::Narrow, ui::GridSettings::Density::Narrowest})
    {
        settings.density = density;
        auto restored = ui::decodeGrid(ui::encodeGrid(settings));
        CHECK(restored.density == density); CHECK(restored.fixedIndex == 5); CHECK(restored.fixed);
    }
    const auto image = ui::renderGridMenuPreview(settings, 4, ui::Theme{}); CHECK(image.isValid());
}

TEST_CASE("media menus: render conversion consolidation actions and global shortcuts call shared commands")
{
    MenuRig rig; int rendering = -1, conversion = -1, consolidation = 0; bool freezing = false;
    rig.ctx.renderTrack = [&](int track, bool freeze, bool) { rendering = track; freezing = freeze; };
    rig.ctx.convertAudioToMidi = [&](const auto&, int mode) { conversion = mode; };
    rig.ctx.consolidateSelection = [&] { ++consolidation; };
    rig.ctx.selectedTrack = 2;
    auto actions = ui::trackContextActions(rig.ctx);
    auto freeze = rig.action(actions, "Freeze Track"); REQUIRE(freeze.enabled); freeze.run(); CHECK(rendering == 2); CHECK(freezing);
    auto bounce = rig.action(actions, "Bounce Track in Place"); REQUIRE(bounce.enabled); bounce.run(); CHECK(! freezing);
    model::Clip clip; clip.kind = model::Clip::Kind::Audio; clip.currentStart = 0; clip.currentEnd = 4;
    clip.sourceXml = std::make_shared<const std::string>(io::audioClipTemplate(clip));
    model::insertClip(2, clip, "Audio").apply(*rig.song);
    actions = ui::clipContextActions(rig.ctx, model::ClipLocation::arrangement(2, rig.song->tracks[2].arrangementClips[0].uid));
    for (const auto* name : {"Convert Melody to New MIDI Track", "Convert Harmony to New MIDI Track", "Convert Drums to New MIDI Track", "Slice to New MIDI Track"})
    { auto action = rig.action(actions, name); REQUIRE(action.enabled); action.run(); }
    CHECK(conversion == 3);
    auto merge = rig.action(actions, "Consolidate"); REQUIRE(merge.enabled); merge.run(); CHECK(consolidation == 1);
    rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.clipEditorFocused = false;
    ui::KeyEvent key; key.cmd = true; key.textChar = 'j'; key.keyCode = 'J'; REQUIRE(rig.root->dispatchKey(key)); CHECK(consolidation == 2);
    rig.ctx.clipEditorFocused = true; rig.root->dispatchKey(key); CHECK(consolidation == 2);
    rig.song->tracks[2].frozen = true;
    CHECK(rig.action(ui::trackContextActions(rig.ctx), "Unfreeze Track").enabled);
}
TEST_CASE("audio gestures: fade diamond drags, title-bar edge resize cursor and Option/Shift edge stretch are undoable")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.pixelsPerBeat = 100;
    rig.ctx.laneHeights.resize(7, 100); rig.root->layout();
    model::Clip clip; clip.kind = model::Clip::Kind::Audio; clip.currentStart = 1; clip.currentEnd = 5;
    clip.sampleRate = 44100; clip.lengthSamples = 88200; clip.loop = {0, 2, 0, false}; clip.fadeOut = 2;
    clip.sourceXml = std::make_shared<const std::string>(io::audioClipTemplate(clip));
    model::insertClip(2, clip, "Audio").apply(*rig.song); rig.root->layout();
    const auto lane = rig.arrangement->lanes()[2];
    CHECK(rig.arrangement->cursorAt(493, lane.y + 6) == ui::Cursor::ResizeHorizontal); // UI-45: edges in the title bar
    CHECK(rig.arrangement->cursorAt(493, lane.y + 35) != ui::Cursor::ResizeHorizontal); // the body selects time
    CHECK(rig.arrangement->cursorAt(250, lane.y + 6) == ui::Cursor::Move);   // the rest of the title bar: the hand
    CHECK(rig.arrangement->cursorAt(250, lane.y + 35) == ui::Cursor::Default); // the body: the arrow
    // The diamond is halfway through a two-beat fade, at the displayed curve's gain.
    ui::MouseEvent e; e.x = 400; e.y = lane.y + 13 + (lane.h - 15) * 0.25f;
    rig.arrangement->mouseDown(e); e.y += 20; rig.arrangement->mouseDrag(e); rig.arrangement->mouseUp(e);
    CHECK(rig.song->tracks[2].arrangementClips[0].fadeOutCurve > 0.1); REQUIRE(rig.history.undo(*rig.song));
    e.x = 497; e.y = lane.y + 6; e.alt = true;
    rig.arrangement->mouseDown(e); e.x += 200; rig.arrangement->mouseDrag(e); rig.arrangement->mouseUp(e);
    CHECK_NEAR(rig.song->tracks[2].arrangementClips[0].currentEnd, 7, 1e-9);
    CHECK(rig.song->tracks[2].arrangementClips[0].warped); CHECK_NEAR(rig.ctx.laneHeights[2], 100, 1e-9);
    REQUIRE(rig.history.undo(*rig.song)); CHECK_NEAR(rig.song->tracks[2].arrangementClips[0].currentEnd, 5, 1e-9);
    // Shift on the title-bar edge stretches too; the same drag in the body only selects time.
    e.x = 497; e.y = lane.y + 6; e.alt = false; e.shift = true;
    rig.arrangement->mouseDown(e); e.x += 100; rig.arrangement->mouseDrag(e); rig.arrangement->mouseUp(e);
    CHECK_NEAR(rig.song->tracks[2].arrangementClips[0].currentEnd, 6, 1e-9);
    REQUIRE(rig.history.undo(*rig.song));
    e.x = 497; e.y = lane.y + 60; e.shift = false;
    rig.arrangement->mouseDown(e); e.x += 100; rig.arrangement->mouseDrag(e); rig.arrangement->mouseUp(e);
    CHECK_NEAR(rig.song->tracks[2].arrangementClips[0].currentEnd, 5, 1e-9);
    CHECK(rig.ctx.arrangementSelection.active);
}

TEST_CASE("media jobs: modal processing refuses Finder document and sample drops")
{
    MenuRig rig; int opened = 0; rig.ctx.openFile = [&](const auto&) { ++opened; };
    rig.ctx.exportOpen = true;
    CHECK(! rig.root->dispatchFileDragMove(100, 100, {"/tmp/Sonora.wav"})); CHECK(! rig.ctx.browserDrag);
    CHECK(! rig.root->dispatchFileDrop({}, {"/tmp/Sonora.als"})); CHECK(opened == 0);
    rig.ctx.exportOpen = false; CHECK(rig.root->dispatchFileDrop({}, {"/tmp/Sonora.als"})); CHECK(opened == 1);
}

TEST_CASE("arrangement split: Cmd E uses the clicked insertion cursor and a multi-track time selection")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.pixelsPerBeat = 50;
    model::Clip clip; REQUIRE(model::makeEmptyMidiClip(*rig.song, 0, 16, clip));
    model::insertClip(0, clip, "MIDI").apply(*rig.song); model::insertClip(1, clip, "MIDI").apply(*rig.song); rig.root->layout();
    rig.root->setKeyboardFocus(rig.arrangement);
    ui::MouseEvent event; event.x = 300; event.y = rig.arrangement->lanes()[0].y + 30;
    rig.arrangement->mouseDown(event); rig.arrangement->mouseUp(event);
    ui::KeyEvent key; key.cmd = true; key.keyCode = 'E'; key.textChar = 'e';
    REQUIRE(rig.root->dispatchKey(key)); REQUIRE(rig.song->tracks[0].arrangementClips.size() == 2);
    CHECK_NEAR(rig.song->tracks[0].arrangementClips[1].currentStart, 6, 1e-9);
    REQUIRE(rig.history.undo(*rig.song));
    rig.ctx.arrangementSelection = {true, 4, 8, 0, 1}; REQUIRE(rig.root->dispatchKey(key));
    CHECK(rig.song->tracks[0].arrangementClips.size() == 3); CHECK(rig.song->tracks[1].arrangementClips.size() == 3);
    REQUIRE(rig.history.undo(*rig.song)); rig.ctx.recordingRequested = true; rig.root->dispatchKey(key);
    CHECK(rig.song->tracks[0].arrangementClips.size() == 1);
}

TEST_CASE("silenced in the mix: switched-off, deactivated and solo-muted tracks; own solo wins (ENG-7)")
{
    MenuRig rig;
    rig.ctx.controls = std::make_shared<engine::ControlBank>((size_t) rig.ctx.numControlTracks());
    auto& bank = *rig.ctx.controls; auto& song = *rig.song;
    REQUIRE(rig.ctx.numTracks() >= 2);
    for (auto& track : song.tracks) track.groupId = -1;
    auto silenced = [&](int i) { return ui::trackSilencedInMix(rig.ctx, i); };
    CHECK(! silenced(0)); CHECK(! silenced(1));
    bank[0].active.store(false);
    CHECK(silenced(0)); CHECK(! silenced(1));
    bank[0].solo.store(true); // the reported case: number button off, S on — it plays, the others do not
    CHECK(! silenced(0)); CHECK(silenced(1));
    for (auto view : {ui::MainView::Arrangement, ui::MainView::Session})
    {
        rig.ctx.mainView = view; rig.root->layout();
        auto activator = [&](int index) {
            ui::TextButton* result = nullptr;
            std::function<void(ui::Widget&)> visit = [&](ui::Widget& widget) {
                if (auto* button = dynamic_cast<ui::TextButton*>(&widget); button && button->midiTarget
                    && button->midiTarget->kind == midi::ControlTarget::Kind::TrackActivator && button->midiTarget->track == index) result = button;
                for (const auto& child : widget.children()) visit(*child);
            };
            visit(*rig.root);
            REQUIRE(result); REQUIRE(result->isSoloMuted); return result;
        };
        CHECK(activator(1)->isSoloMuted()); // lit activator, left out by track 0's solo: drawn white
        CHECK(! activator(0)->isSoloMuted());
    }
    CHECK(ui::Fader::meterColour(0.3f, true) == SkColorSetRGB(0x76, 0x76, 0x76)); // muted: grey at any level
    CHECK(ui::Fader::meterColour(0.3f, false) == SkColorSetRGB(0x00, 0xf7, 0x58));
    song.tracks[0].deactivated = true; // TRK-1: never plays
    CHECK(silenced(0));
    CHECK(! silenced(rig.ctx.numTracks())); // returns are not greyed
}

TEST_CASE("solo buttons: exclusive clicks command additive and the selected-track keyboard action agree")
{
    for (auto view : {ui::MainView::Arrangement, ui::MainView::Session})
    {
        MenuRig rig; rig.ctx.mainView = view;
        rig.ctx.controls = std::make_shared<engine::ControlBank>((size_t) rig.ctx.numControlTracks()); rig.root->layout();
        auto solo = [&](int index) {
            ui::TextButton* result = nullptr;
            std::function<void(ui::Widget&)> visit = [&](ui::Widget& widget) {
                if (auto* button = dynamic_cast<ui::TextButton*>(&widget); button && button->label() == "S" && button->midiTarget
                    && button->midiTarget->track == index) result = button;
                for (const auto& child : widget.children()) visit(*child);
            };
            visit(*(view == ui::MainView::Arrangement ? (ui::Widget*) rig.arrangement : (ui::Widget*) find<ui::SessionView>(*rig.root)));
            REQUIRE(result); return result;
        };
        auto clickSolo = [&](int index, bool additive = false) {
            auto* button = solo(index); ui::MouseEvent event; event.x = button->width() * 0.5f; event.y = button->height() * 0.5f; event.cmd = additive;
            button->mouseDown(event); button->mouseUp(event);
        };
        auto& bank = *rig.ctx.controls;
        clickSolo(0); CHECK(bank[0].solo.load()); clickSolo(1); CHECK(! bank[0].solo.load()); CHECK(bank[1].solo.load());
        clickSolo(2, true); CHECK(bank[1].solo.load()); CHECK(bank[2].solo.load());
        clickSolo(2); CHECK(! bank[1].solo.load()); CHECK(bank[2].solo.load());
        clickSolo(2); CHECK(! bank[2].solo.load());
        clickSolo(0); clickSolo(4, true); CHECK(bank[0].solo.load()); CHECK(bank[4].solo.load()); // return track
        clickSolo(4, true); CHECK(bank[0].solo.load()); CHECK(! bank[4].solo.load());
        rig.ctx.selectedTrack = 1; ui::KeyEvent key; key.textChar = 's'; key.keyCode = 'S';
        REQUIRE(rig.root->keyPressed(key)); CHECK(! bank[0].solo.load()); CHECK(bank[1].solo.load());
        ui::toggleTrackSolo(rig.ctx, rig.ctx.numTracks() + rig.ctx.numReturns()); CHECK(bank[1].solo.load());
    }
}

TEST_CASE("arrangement A key: shows the automation lane of the selected track only (UI-46)")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.root->layout();
    const auto height = [&](int track) {
        for (const auto& lane : rig.arrangement->lanes()) if (lane.controlIndex == track && lane.takeLaneId < 0) return lane.h;
        return -1.0f;
    };
    const float plain0 = height(0), plain1 = height(1);
    rig.ctx.selectedTrack = 1;
    ui::KeyEvent a; a.textChar = 'a';
    REQUIRE(rig.arrangement->keyPressed(a));
    CHECK(rig.ctx.showsAutomation(1)); CHECK(! rig.ctx.showsAutomation(0));
    CHECK_NEAR(height(1), plain1 + ui::UiContext::automationLaneHeight, 1e-3);
    CHECK_NEAR(height(0), plain0, 1e-3);
    rig.ctx.selectedTrack = 0; REQUIRE(rig.arrangement->keyPressed(a)); // a second track joins
    CHECK(rig.ctx.showsAutomation(0)); CHECK(rig.ctx.showsAutomation(1));
    REQUIRE(rig.arrangement->keyPressed(a)); CHECK(! rig.ctx.showsAutomation(0)); CHECK(rig.ctx.showsAutomation(1));
    rig.ctx.selectedTrack = 1; REQUIRE(rig.arrangement->keyPressed(a));
    CHECK(! rig.ctx.automationVisible); CHECK_NEAR(height(1), plain1, 1e-3);
}

TEST_CASE("arrangement ruler: zoom on the numbers, resize over the loop brace row, speaker on the scrub area, arrow after a scrub")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.pixelsPerBeat = 20; rig.ctx.scrollBeats = 0;
    engine::Transport transport; transport.setLoop(true, 4, 8); transport.beginBlock();
    rig.ctx.transport = &transport; rig.root->layout();
    // UI-68: without locators the play strip sits right under the numbers.
    rig.song->locators.clear(); rig.root->layout();
    CHECK(! rig.arrangement->hasLocatorRow());
    CHECK_NEAR(rig.arrangement->playRowTop(), ui::ArrangementView::kScrubTop, 1e-6);
    CHECK(rig.arrangement->rulerHeight() < rig.ctx.theme.metrics.arrangementRulerHeight);
    CHECK(rig.arrangement->cursorAt(8 * 20, rig.arrangement->braceRowTop() + 6) == ui::Cursor::ResizeHorizontal);
    CHECK(rig.arrangement->cursorAt(8 * 20, rig.arrangement->playRowTop() + 5) == ui::Cursor::Scrub);
    CHECK(rig.arrangement->cursorAt(8 * 20, rig.arrangement->rulerHeight() + 4) == ui::Cursor::Default); // already a lane
    // With a locator: the locator row first, a dedicated play strip, then the brace.
    model::Locator locator; locator.id = 1; locator.time = 16; locator.name = "Drop";
    rig.song->locators.push_back(locator);
    locator.id = 2; locator.time = 4; locator.name = "01 Home";
    rig.song->locators.insert(rig.song->locators.begin(), locator);
    rig.arrangement->tick(); // a locator appearing re-lays the view out
    REQUIRE(rig.arrangement->hasLocatorRow());
    CHECK_NEAR(rig.arrangement->locatorRowTop(), ui::ArrangementView::kScrubTop, 1e-6);
    CHECK(rig.arrangement->braceRowTop() > rig.arrangement->locatorRowTop());
    CHECK_NEAR(rig.arrangement->rulerHeight(), rig.ctx.theme.metrics.arrangementRulerHeight, 1e-6);
    CHECK(rig.arrangement->locatorAt(16 * 20 + 3, rig.arrangement->locatorRowTop() + 6) == 1);
    CHECK(rig.arrangement->locatorAt(16 * 20 + 3, rig.arrangement->braceRowTop() + 6) == -1); // the brace row is below it
    const float y = rig.arrangement->braceRowTop() + 6;
    const float locatorRow = rig.arrangement->locatorRowTop() + 6;
    const float lanes = rig.arrangement->rulerHeight() + 30;
    CHECK(rig.arrangement->cursorAt(4 * 20 + 1, y) == ui::Cursor::ResizeHorizontal);
    CHECK(rig.arrangement->cursorAt(12 * 20 - 1, y) == ui::Cursor::ResizeHorizontal);
    CHECK(rig.arrangement->cursorAt(8 * 20, y) == ui::Cursor::ResizeHorizontal); // the whole brace (owner request)
    CHECK(rig.arrangement->cursorAt(8 * 20, locatorRow) == ui::Cursor::Scrub); // above the brace: the locator row, no brace
    CHECK(rig.arrangement->cursorAt(8 * 20, 24) == ui::Cursor::Zoom);  // the numbers row is the beat-time ruler (UI-62)
    CHECK(rig.arrangement->cursorAt(8 * 20, 8) == ui::Cursor::Default); // the overview strip above it
    CHECK(rig.arrangement->cursorAt(20 * 20, y) == ui::Cursor::Scrub);  // the brace row outside the brace too
    CHECK(rig.arrangement->cursorAt(8 * 20, lanes) == ui::Cursor::Default);
    // Same x as both the locator label and loop. Every pixel in the strip is playable.
    CHECK(rig.arrangement->locatorAt(5 * 20, locatorRow) == 2);
    for (float sy = rig.arrangement->playRowTop(); sy < rig.arrangement->braceRowTop(); ++sy)
        CHECK(rig.arrangement->cursorAt(5 * 20, sy) == ui::Cursor::Scrub);
    ui::MouseEvent play; play.x = 5 * 20; play.y = rig.arrangement->playRowTop() + 5;
    rig.arrangement->mouseDown(play); transport.beginBlock();
    CHECK(transport.isPlaying()); CHECK_NEAR(transport.positionBeats(), 5, 1e-9);
    play.x = 7 * 20; rig.arrangement->mouseDrag(play); rig.arrangement->mouseUp(play); transport.beginBlock();
    CHECK_NEAR(transport.positionBeats(), 7, 1e-9);
    CHECK_NEAR(transport.loopStart(), 4, 1e-9); CHECK_NEAR(transport.loopLength(), 8, 1e-9);
    CHECK(rig.ctx.selectedLocator == -1);
    // A click in the scrub area plays from there; once released, the lanes show the arrow again (it used to stay the speaker).
    ui::MouseEvent click; click.x = 20 * 20; click.y = locatorRow;
    rig.arrangement->mouseDown(click);
    CHECK(rig.arrangement->cursorAt(8 * 20, lanes) == ui::Cursor::Scrub); // while the scrub is held
    rig.arrangement->mouseUp(click);
    CHECK(rig.arrangement->cursorAt(8 * 20, lanes) == ui::Cursor::Default);
    CHECK(rig.arrangement->cursorAt(8 * 20, 24) == ui::Cursor::Zoom);
}

TEST_CASE("arrangement Follow: scrolling away while playing pauses it; the scrub area or a new start resumes it (UI-53)")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.pixelsPerBeat = 20; rig.ctx.scrollBeats = 0;
    engine::Transport transport; rig.ctx.transport = &transport; rig.root->layout();
    auto playAt = [&](double beat) { transport.seekNow(beat); transport.play(); transport.beginBlock(); };
    auto moveTo = [&](double beat) { transport.seekNow(beat); transport.beginBlock(); rig.arrangement->tick(); };
    CHECK(rig.ctx.followPlayhead); // on by default, like the reference
    playAt(0); rig.arrangement->tick(); REQUIRE(transport.isPlaying());
    moveTo(400); CHECK(rig.ctx.scrollBeats > 300); // the view follows the playhead out of view

    ui::MouseEvent wheel; wheel.x = 100; wheel.y = rig.arrangement->rulerHeight() + 20; wheel.shift = true; wheel.wheelDeltaY = 1.0f;
    rig.arrangement->mouseWheel(wheel); // Shift+wheel: scroll back to look at something else
    CHECK(rig.ctx.followPaused);
    const double looked = rig.ctx.scrollBeats;
    moveTo(800); CHECK_NEAR(rig.ctx.scrollBeats, looked, 1e-9); // no pulling back to the playhead

    ui::MouseEvent click; click.x = 100; click.y = ui::ArrangementView::kScrubTop + 6; // the scrub area (UI-62)
    rig.arrangement->mouseDown(click); rig.arrangement->mouseUp(click);
    CHECK(! rig.ctx.followPaused);

    rig.ctx.followPaused = true; transport.stopNow(); transport.beginBlock(); rig.arrangement->tick();
    playAt(0); rig.arrangement->tick(); CHECK(! rig.ctx.followPaused); // a new start resumes it

    rig.ctx.followPlayhead = false; rig.ctx.scrollBeats = 0;
    moveTo(900); CHECK_NEAR(rig.ctx.scrollBeats, 0.0, 1e-9); // Follow off: the view stays where it is
}

TEST_CASE("bounce to new track: an Arrangement time selection on the track limits the range")
{
    ui::UiContext ctx; ctx.mainView = ui::MainView::Arrangement;
    CHECK(! ctx.bounceSelection(1));
    ctx.arrangementSelection = {true, 2.5, 6, 0, 2};
    REQUIRE(ctx.bounceSelection(1)); CHECK_NEAR(ctx.bounceSelection(1)->first, 2.5, 1e-9); CHECK_NEAR(ctx.bounceSelection(1)->second, 6, 1e-9);
    CHECK(! ctx.bounceSelection(3));                                  // another track: whole track
    ctx.mainView = ui::MainView::Session; CHECK(! ctx.bounceSelection(1)); // Session view ignores it
}

TEST_CASE("arrangement clip move: dragging an audio clip onto a MIDI track says why it stays")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.pixelsPerBeat = 40; rig.root->layout();
    int audio = -1, midi = -1;
    for (int i = 0; i < (int) rig.song->tracks.size(); ++i)
    {
        if (rig.song->tracks[(size_t) i].kind == model::TrackKind::Audio && audio < 0) audio = i;
        if (rig.song->tracks[(size_t) i].kind == model::TrackKind::Midi && midi < 0) midi = i;
    }
    REQUIRE(audio >= 0); REQUIRE(midi >= 0);
    model::Clip clip; clip.kind = model::Clip::Kind::Audio; clip.currentStart = 0; clip.currentEnd = 4;
    clip.sampleRate = 44100; clip.lengthSamples = 88200; clip.loop = {0, 2, 0, false};
    clip.sourceXml = std::make_shared<const std::string>(io::audioClipTemplate(clip));
    model::insertClip(audio, clip, "Audio").apply(*rig.song); rig.root->layout();
    const auto lanes = rig.arrangement->lanes();
    float audioY = 0, midiY = 0;
    for (const auto& lane : lanes) { if (lane.controlIndex == audio) audioY = lane.y; if (lane.controlIndex == midi) midiY = lane.y; }
    ui::MouseEvent e; e.x = 60; e.y = audioY + 6; // title bar
    rig.arrangement->mouseDown(e); e.y = midiY + 20; rig.arrangement->mouseDrag(e);
    CHECK(rig.ctx.statusText == "Audio clips can only move to audio tracks");
    rig.arrangement->mouseUp(e);
    CHECK(rig.song->tracks[(size_t) audio].arrangementClips.size() == 1);
    CHECK(rig.song->tracks[(size_t) midi].arrangementClips.empty());
}

#include "ui/views/InputControls.h"

TEST_CASE("arrangement track header: the rows of I/O and mixer controls follow the lane height, like the reference")
{
    MenuRig rig; rig.ctx.mainView = ui::MainView::Arrangement; rig.ctx.ioVisible = true;
    std::vector<ui::InputControls*> inputs;
    auto rowsAt = [&](float height) {
        rig.ctx.laneHeights.assign((size_t) rig.ctx.numControlTracks(), height); rig.root->layout();
        inputs.clear();
        auto find = [&](const ui::Widget& widget, auto&& self) -> void {
            for (const auto& child : widget.children())
            {
                if (auto* in = dynamic_cast<ui::InputControls*>(child.get())) inputs.push_back(in);
                self(*child, self);
            }
        };
        find(*rig.arrangement, find);
        REQUIRE(! inputs.empty());
        return inputs.front()->rowCount();
    };
    CHECK(rowsAt(18) == 1);  // folded: one centred row
    CHECK(rowsAt(36) == 2);  // the reference's small height: two rows
    CHECK(rowsAt(70) == 4);  // four rows (input with the type grip, monitor, output type and channel)
    CHECK(rowsAt(87) == 5);  // Sonora's default: every I/O row
    CHECK(rowsAt(200) == 5);
    for (auto* in : inputs) CHECK(in->visible);
}

TEST_CASE("group members name their output like the reference: 3-Group for an automatic name, the name otherwise (UI-69)")
{
    model::Song song;
    model::Track group; group.id = 10; group.kind = model::TrackKind::Group; group.name = "Group"; group.nameIsAutomatic = true;
    model::Track member; member.id = 11; member.kind = model::TrackKind::Audio; member.groupId = 10; member.outputRouting = "AudioOut/GroupTrack";
    model::Track other; other.id = 12; other.kind = model::TrackKind::Audio;
    song.tracks = {other, other, group, member};
    song.tracks[1].id = 13;
    CHECK(ui::trackOutputName(song.tracks[3], &song) == "3-Group");
    song.tracks[2].name = "Drums & Perc"; song.tracks[2].nameIsAutomatic = false;
    CHECK(ui::trackOutputName(song.tracks[3], &song) == "Drums & Perc");
    CHECK(ui::trackOutputName(song.tracks[3]) == "Group");
}
