#include "TestFramework.h"
#include "ui/MixGain.h"

#include "app/AudioOutputWatch.h"
#include "engine/AudioEngine.h"
#include "engine/Exporter.h"
#include "engine/MasterScan.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"
#include "engine/MasteringEdit.h"
#include "engine/MasterMonitor.h"
#include "ui/views/MasteringFaces.h"
#include "ui/views/ProFaceWindow.h"
#include "ui/views/MasteringView.h"
#include "ui/views/DetailView.h"
#include "engine/EngineGraph.h"
#include "engine/Transport.h"
#include "ui/views/DjView.h"
#include "gfx/SkiaCanvasComponent.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "ui/RootWidget.h"
#include "ui/views/MainLayout.h"
#include "ui/views/PianoRoll.h"
#include "ui/views/TopBar.h"
#include "ui/views/SessionView.h"
#include "ui/views/ArrangementView.h"
#include "ui/TrackMenu.h"

#include <juce_core/juce_core.h>

using namespace sonora;

namespace
{
ui::MouseEvent mouseAt(float x, float y)
{
    ui::MouseEvent e;
    e.x = x;
    e.y = y;
    return e;
}

template <typename T>
T* findWidget(ui::Widget& w)
{
    if (auto* hit = dynamic_cast<T*>(&w)) return hit;
    for (auto& child : w.children())
        if (auto* hit = findWidget<T>(*child)) return hit;
    return nullptr;
}

// TopBar children in creation order (see TopBar's constructor).
enum BarChild { Play, Stop, Record, Loop, Metronome, CountIn, PunchIn, PunchOut, Browser,
                Overdub, AutomationArm, AutomationWrite, ReEnable, Capture, SessionRecord, DrawMode, Keyboard, KeyMap };

struct BarRig
{
    model::Song song;
    engine::Transport transport;
    ui::UiContext ctx;
    std::unique_ptr<ui::MainLayout> root;
    ui::TopBar* bar = nullptr;
    model::EditHistory history;

    BarRig()
    {
        auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("minimal_set.xml"));
        REQUIRE(loaded);
        song = *loaded.song;
        transport.setLoop(song.loopOn, song.loopStart, song.loopLength);
        ctx.song = &song;
        ctx.transport = &transport;
        ctx.browserVisible = ctx.detailVisible = false;
        ctx.applyEdit = [this](model::EditCommand c) {
            if (c.devicesChanged)
                changeDevices([&] { history.perform(song, std::move(c)); });
            else
                history.perform(song, std::move(c));
            transport.setLoop(song.loopOn, song.loopStart, song.loopLength);
        };
        root = std::make_unique<ui::MainLayout>(ctx);
        root->setBounds({0, 0, 1440, 900});
        root->layout();
        juce::TemporaryFile image(".png");
        REQUIRE(gfx::renderToPng(*root, 1440, 900, 1.0f, image.getFile().getFullPathName().toStdString()));
        bar = findWidget<ui::TopBar>(*root);
        REQUIRE(bar != nullptr);
    }
    void changeDevices(auto change)
    {
        // Match AppController::beginDeviceEdit. Even when Detail is hidden, the
        // status bar paints its device overview and must release old addresses.
        ctx.song = nullptr;
        root->layout();
        change();
        ctx.song = &song;
        root->layout();
    }

    void click(size_t child)
    {
        const auto b = bar->children()[child]->boundsInRoot();
        root->dispatchMouseDown(mouseAt(b.centreX(), b.centreY()));
        root->dispatchMouseUp(mouseAt(b.centreX(), b.centreY()));
    }
};
} // namespace

// The separate-device mastering chain these cases were written for (new chains use Sonora Master, MAS-10).
struct ClassicChain
{
    ClassicChain() { sonora::engine::classicMasterChain() = true; }
    ~ClassicChain() { sonora::engine::classicMasterChain() = false; }
};

TEST_CASE("arrangement workflow: drag time selection, Cmd+L, Return then Space starts at the loop beginning")
{
    BarRig rig;
    auto* arrangement = findWidget<ui::ArrangementView>(*rig.root); REQUIRE(arrangement);
    const auto bounds = arrangement->boundsInRoot();
    const float y = bounds.y + arrangement->rulerHeight() + 20;
    auto at = [&](double beat) { return mouseAt(bounds.x + (float) ((beat - rig.ctx.scrollBeats) * rig.ctx.pixelsPerBeat), y); };
    rig.root->dispatchMouseDown(at(20)); rig.root->dispatchMouseDrag(at(28)); rig.root->dispatchMouseUp(at(28));
    CHECK(rig.ctx.arrangementSelection.active);
    REQUIRE(rig.root->dispatchKey({.textChar = 'l', .cmd = true}));
    CHECK(rig.song.loopOn); CHECK_NEAR(rig.song.loopStart, 20, 1e-9); CHECK_NEAR(rig.song.loopLength, 8, 1e-9);
    rig.transport.setPosition(26); rig.transport.beginBlock();
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::returnKey}));
    auto reset = rig.transport.beginBlock(); CHECK(! reset.playing); CHECK_NEAR(reset.position, 20, 1e-9);
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::spaceKey}));
    auto start = rig.transport.beginBlock(); CHECK(start.playing); CHECK_NEAR(start.position, 20, 1e-9);

    // Loop switch off with a different time selection: Return still goes to the loop brace's start.
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::spaceKey})); rig.transport.beginBlock();
    rig.transport.setLoopEnabled(false);
    rig.root->dispatchMouseDown(at(24)); rig.root->dispatchMouseDrag(at(30)); rig.root->dispatchMouseUp(at(30));
    CHECK(rig.ctx.arrangementSelection.active); CHECK(rig.ctx.arrangementSelection.start > 20.5);
    rig.transport.setPosition(30); rig.transport.beginBlock();
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::returnKey}));
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::spaceKey}));
    auto again = rig.transport.beginBlock(); CHECK(again.playing); CHECK_NEAR(again.position, 20, 1e-9);
}

TEST_CASE("view selectors: right-side icon buttons switch and carry hover tooltips; track Cmd+D routes separately")
{
    BarRig rig;
    for (const auto& child : rig.bar->children())
        if (const auto* text = dynamic_cast<ui::TextButton*>(child.get()))
            CHECK(text->label() != "Back to Arr.");
    ui::IconButton* session = nullptr; ui::IconButton* arrangement = nullptr;
    for (const auto& child : rig.root->children())
        if (auto* icon = dynamic_cast<ui::IconButton*>(child.get()))
        {
            if (icon->icon() == ui::IconButton::Icon::SessionView) session = icon;
            if (icon->icon() == ui::IconButton::Icon::ArrangementView) arrangement = icon;
        }
    REQUIRE(session); REQUIRE(arrangement);
    CHECK(session->tooltip == "Session View"); CHECK(arrangement->tooltip == "Arrangement View");
    CHECK(session->bounds().x > rig.root->width() - 60);
    CHECK_NEAR(session->bounds().y, arrangement->bounds().y, 1e-6);
    CHECK(session->bounds().y < rig.ctx.theme.metrics.controlBarHeight);
    CHECK(session->bounds().right() < arrangement->bounds().x);
    const auto b = session->boundsInRoot();
    rig.root->dispatchMouseDown(mouseAt(b.centreX(), b.centreY())); rig.root->dispatchMouseUp(mouseAt(b.centreX(), b.centreY()));
    CHECK(rig.ctx.mainView == ui::MainView::Session);
    int duplicates = 0; rig.ctx.duplicateSelectedTracks = [&] { ++duplicates; };
    rig.ctx.sessionTrackSelection = true; rig.ctx.selectedClipUid = -1;
    REQUIRE(rig.root->dispatchKey({.textChar = 'd', .cmd = true})); CHECK(duplicates == 1);
    rig.ctx.sessionTrackSelection = false; // a track picked from an empty slot or its lane still duplicates
    REQUIRE(rig.root->dispatchKey({.textChar = 'd', .cmd = true})); CHECK(duplicates == 2);
    rig.ctx.selectedClipUid = rig.song.tracks[0].slots[0].clip ? rig.song.tracks[0].slots[0].clip->uid : 12345;
    rig.root->dispatchKey({.textChar = 'd', .cmd = true}); CHECK(duplicates == 2); // a selected clip owns Cmd+D
}

TEST_CASE("control bar tools: overdub, automation arm, draw mode, computer keyboard, session record, capture and re-enable")
{
    BarRig rig;
    auto& x = rig.ctx;
    CHECK(! x.arrangementOverdub);
    rig.click(Overdub);
    CHECK(x.arrangementOverdub);
    rig.click(Overdub);
    CHECK(! x.arrangementOverdub);

    CHECK(x.automationArm); // Live starts with automation arm on
    rig.click(AutomationArm);
    CHECK(! x.automationArm);
    rig.click(AutomationArm);
    CHECK(x.automationArm);

    // UI-77: Automation Write mode's button (the app hook when set, else the flag itself)
    CHECK(! x.automationWriteMode);
    rig.click(AutomationWrite);
    CHECK(x.automationWriteMode);
    bool hooked = false;
    x.setAutomationWriteMode = [&](bool on) { hooked = true; x.automationWriteMode = on; };
    rig.click(AutomationWrite);
    CHECK(hooked); CHECK(! x.automationWriteMode);

    CHECK(! x.drawMode);
    rig.click(DrawMode);
    CHECK(x.drawMode);
    rig.click(DrawMode);
    CHECK(! x.drawMode);

    // the computer keyboard and Session clip key mapping exclude each other
    x.keyMapMode = true;
    rig.click(Keyboard);
    CHECK(x.computerKeyboard);
    CHECK(! x.keyMapMode);
    rig.click(Keyboard);
    CHECK(! x.computerKeyboard);

    int sessionRecords = 0, captures = 0, reEnables = 0;
    x.toggleSessionRecording = [&] { ++sessionRecords; x.recording = true; x.recordingIsSession = true; };
    rig.click(SessionRecord);
    CHECK(sessionRecords == 1);

    // Capture MIDI and Re-Enable are inert until there is something to capture / re-enable
    x.captureMidi = [&] { ++captures; };
    rig.click(Capture);
    CHECK(captures == 0);
    bool available = true;
    x.captureMidiAvailable = [&] { return available; };
    rig.click(Capture);
    CHECK(captures == 1);
    available = false;
    rig.click(Capture);
    CHECK(captures == 1);

    bool overridden = false;
    x.reEnableAutomation = [&] { ++reEnables; overridden = false; };
    x.automationOverridden = [&] { return overridden; };
    rig.click(ReEnable);
    CHECK(reEnables == 0);
    overridden = true;
    rig.click(ReEnable);
    CHECK(reEnables == 1);
    CHECK(! overridden);
}

TEST_CASE("control bar tools: the Key and MIDI buttons enter the mapping modes, punch icons and loop fields edit the loop")
{
    BarRig rig;
    auto& x = rig.ctx;
    rig.click(KeyMap);
    CHECK(x.keyMapMode);
    rig.click(KeyMap);
    CHECK(! x.keyMapMode);
    const auto midiX = 1440.0f - 8.0f - 54.0f - 20.0f, barY = 15.0f; // MIDI box before the view buttons
    rig.root->dispatchMouseDown(mouseAt(midiX, barY));
    rig.root->dispatchMouseUp(mouseAt(midiX, barY));
    CHECK(x.midiMapMode);
    rig.root->dispatchMouseDown(mouseAt(midiX, barY));
    rig.root->dispatchMouseUp(mouseAt(midiX, barY));
    CHECK(! x.midiMapMode);

    rig.click(PunchIn);
    CHECK(rig.song.punchIn);
    rig.click(PunchOut);
    CHECK(rig.song.punchOut);

    // Loop start / length: drag a field up to raise it by a step (left third = bars). The edit is one undo step.
    const double length = rig.transport.loopLength(), start = rig.transport.loopStart();
    const auto lengthBox = rig.bar->children()[PunchOut]->boundsInRoot();
    const float fx = lengthBox.right() + 2 + 8.0f, fy = lengthBox.centreY(); // left third of the length box
    rig.root->dispatchMouseDown(mouseAt(fx, fy));
    rig.root->dispatchMouseDrag(mouseAt(fx, fy - 12.0f)); // two 6 px steps up
    rig.root->dispatchMouseUp(mouseAt(fx, fy - 12.0f));
    CHECK_NEAR(rig.transport.loopLength(), length + 2 * 4.0, 1e-9);
    CHECK_NEAR(rig.song.loopLength, length + 8.0, 1e-9);
    CHECK_NEAR(rig.transport.loopStart(), start, 1e-9);
    rig.history.undo(rig.song);
    CHECK_NEAR(rig.song.loopLength, length, 1e-9);

    const auto startBox = rig.bar->children()[PunchIn]->boundsInRoot();
    const float sx = startBox.x - 2 - 8.0f; // right third of the start box = sixteenths
    rig.root->dispatchMouseDown(mouseAt(sx, fy));
    rig.root->dispatchMouseDrag(mouseAt(sx, fy - 6.0f));
    rig.root->dispatchMouseUp(mouseAt(sx, fy - 6.0f));
    CHECK_NEAR(rig.transport.loopStart(), start + 0.25, 1e-9);
}

TEST_CASE("computer MIDI keyboard: letters play notes, held keys do not repeat, Z/X/C/V change octave and velocity")
{
    BarRig rig;
    auto& x = rig.ctx;
    struct Played { int note, velocity; bool on; };
    std::vector<Played> played;
    x.computerKeyboardNote = [&](int note, int velocity, bool on) { played.push_back({note, velocity, on}); };
    ui::KeyEvent a;
    a.keyCode = 'A';
    a.textChar = 'a';
    rig.root->dispatchKey(a);
    CHECK(played.empty()); // off by default: 'a' is the automation shortcut

    x.computerKeyboard = true;
    CHECK(rig.root->dispatchKey(a));
    REQUIRE(played.size() == 1);
    CHECK(played[0].note == 60); // C3 in Live's naming
    CHECK(played[0].velocity == 100);
    CHECK(played[0].on);
    rig.root->dispatchKey(a); // OS key repeat
    CHECK(played.size() == 1);
    ui::KeyEvent w; w.keyCode = 'W'; w.textChar = 'w';
    rig.root->dispatchKey(w);
    REQUIRE(played.size() == 2);
    CHECK(played[1].note == 61);
    CHECK(rig.root->dispatchKeyUp('A'));
    REQUIRE(played.size() == 3);
    CHECK(played[2].note == 60);
    CHECK(! played[2].on);
    CHECK(rig.root->heldLaunchKeys().size() == 1); // W is still down

    ui::KeyEvent z; z.keyCode = 'Z'; z.textChar = 'z';
    rig.root->dispatchKey(z);
    CHECK(x.computerKeyboardOctave == 2);
    ui::KeyEvent v; v.keyCode = 'V'; v.textChar = 'v';
    rig.root->dispatchKey(v);
    CHECK(x.computerKeyboardVelocity == 120); // +20, clamped at 127
    rig.root->dispatchKey(v);
    CHECK(x.computerKeyboardVelocity == 127);
    ui::KeyEvent k; k.keyCode = 'K'; k.textChar = 'k';
    played.clear();
    rig.root->dispatchKey(k);
    REQUIRE(played.size() == 1);
    CHECK(played[0].note == 2 * 12 + 24 + 12); // octave 2: C0 base 48... K is the C an octave above A
    CHECK(played[0].velocity == 127);
    rig.root->releaseMappedKeys(); // focus loss releases everything that sounds
    CHECK(rig.root->heldLaunchKeys().empty());
    CHECK(! played.back().on);

    // Cmd+key combinations stay shortcuts
    ui::KeyEvent cmdA = a; cmdA.cmd = true;
    played.clear();
    rig.root->dispatchKey(cmdA);
    CHECK(played.empty());
}

TEST_CASE("draw mode: dragging in the note editor paints a note per grid cell, clicking a note removes it, B toggles the mode")
{
    BarRig rig;
    auto& x = rig.ctx;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.song = *loaded.song;
    x.detailVisible = true;
    x.detailTab = ui::DetailTab::Clip;
    x.mainView = ui::MainView::Arrangement;
    x.selectedClipTrack = 0;
    x.selectedClipUid = rig.song.tracks[0].arrangementClips[0].uid;
    rig.root->layout();
    juce::TemporaryFile image(".png");
    REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1.0f, image.getFile().getFullPathName().toStdString()));
    auto* roll = findWidget<ui::PianoRoll>(*rig.root);
    REQUIRE(roll != nullptr);
    auto& clip = rig.song.tracks[0].arrangementClips[0];
    const size_t before = clip.notes.size();
    const auto area = roll->boundsInRoot();
    const double ppb = roll->view.pixelsPerBeat;
    auto xAt = [&](double beat) { return area.x + 40.0f + (float) ((beat - roll->view.scrollBeats) * ppb); };
    auto yAt = [&](int pitch) { return area.y + roll->noteAreaBounds().y + (float) ((roll->view.topPitch - pitch) * roll->view.rowHeight) + 5.0f; };

    ui::KeyEvent b; b.keyCode = 'B'; b.textChar = 'b';
    rig.root->dispatchMouseDown(mouseAt(xAt(3.1), yAt(60) + 60)); // focus the editor on empty space first
    rig.root->dispatchMouseUp(mouseAt(xAt(3.1), yAt(60) + 60));
    rig.root->dispatchKey(b);
    CHECK(x.drawMode);

    const double cell = ui::gridBeats(x.clipGrid, ppb, 4.0); // the adaptive grid follows the newly fitted clip zoom
    rig.root->dispatchMouseDown(mouseAt(xAt(5.0) + 1, yAt(62)));
    rig.root->dispatchMouseDrag(mouseAt(xAt(5.0 + 3 * cell) + 1, yAt(62))); // across four cells, fast
    rig.root->dispatchMouseUp(mouseAt(xAt(5.0 + 3 * cell) + 1, yAt(62)));
    REQUIRE(clip.notes.size() == before + 4);
    int found = 0;
    for (const auto& n : clip.notes)
        if (n.pitch == 62 && n.start >= 5.0 - 1e-9 && n.start < 6.0 - 1e-9) { ++found; CHECK_NEAR(n.duration, cell, 1e-9); }
    CHECK(found == 4);

    // clicking one of the painted notes removes it
    rig.root->dispatchMouseDown(mouseAt(xAt(5.0 + cell) + 3, yAt(62)));
    rig.root->dispatchMouseUp(mouseAt(xAt(5.0 + cell) + 3, yAt(62)));
    CHECK(clip.notes.size() == before + 3);
    rig.history.undo(rig.song);
    rig.history.undo(rig.song);
    CHECK(clip.notes.size() == before);

    rig.root->dispatchKey(b);
    CHECK(! x.drawMode);
}

#include "ui/views/BrowserPanel.h"

TEST_CASE("browser: Up/Down walk the samples and audition them, the content-column headphone button turns preview off and on")
{
    ui::UiContext ctx;
    ctx.detailVisible = false;
    ctx.browserPlaces = {"/tmp/Samples"};
    ctx.browserFiles = {{"/tmp/Samples/a.wav", false}, {"/tmp/Samples/b.wav", false}, {"/tmp/Samples/c.wav", false}};
    std::string previewed = "(none)";
    ctx.previewSample = [&](const std::string& path) { previewed = path; };
    ctx.openBrowserFolder = [&](const std::string& path) { ctx.browserFolder = path; };
    ui::MainLayout root(ctx);
    root.setBounds({0, 0, 1200, 700});
    root.layout();
    ui::BrowserPanel* browser = findWidget<ui::BrowserPanel>(root);
    REQUIRE(browser != nullptr);
    const auto origin = browser->boundsInRoot();
    auto click = [&](float x, float y) {
        root.dispatchMouseDown(mouseAt(origin.x + x, origin.y + y));
        root.dispatchMouseUp(mouseAt(origin.x + x, origin.y + y));
    };
    const auto place = browser->sidebarRowBounds(ui::BrowserPanel::Splice + 1); // the custom Place
    click(place.centreX(), place.centreY());
    const auto first = browser->listRowBounds(0);
    click(first.centreX(), first.centreY());
    CHECK(previewed == "/tmp/Samples/a.wav");

    ui::KeyEvent down; down.keyCode = juce::KeyPress::downKey;
    ui::KeyEvent up; up.keyCode = juce::KeyPress::upKey;
    root.dispatchKey(down);
    CHECK(previewed == "/tmp/Samples/b.wav");
    root.dispatchKey(down);
    CHECK(previewed == "/tmp/Samples/c.wav");
    root.dispatchKey(down); // stays on the last row
    CHECK(previewed == "/tmp/Samples/c.wav");
    root.dispatchKey(up);
    CHECK(previewed == "/tmp/Samples/b.wav");
    CHECK(ctx.selectedTrack == 0); // the arrows belong to the browser, they did not select another track

    // The headphone button belongs to the list column and moves with the browser splitter.
    const auto button = browser->previewButton();
    const auto footer = browser->previewFooter();
    CHECK_NEAR(footer.x, ctx.theme.metrics.browserSidebarWidth, 0.01);
    CHECK(button.x > footer.x);
    CHECK(button.right() < footer.right());
    CHECK(footer.w < browser->width());
    click(button.centreX(), button.centreY());
    CHECK(previewed.empty());
    root.dispatchKey(up);
    CHECK(previewed.empty()); // walking the list is silent now
    click(button.centreX(), button.centreY());
    CHECK(previewed == "/tmp/Samples/a.wav"); // switching it on auditions the selected sample again
}

TEST_CASE("tempo field: double-click and type a value, Enter commits, Escape cancels, the wheel nudges it, dragging still works")
{
    BarRig rig;
    auto& x = rig.ctx;
    const float cx = 8 + 26 + 10 + 36 + 2 + 27, cy = 15.0f; // the tempo box right of the tap box
    auto typeKey = [&](char c) { ui::KeyEvent k; k.textChar = (uint32_t) c; rig.root->dispatchKey(k); };
    auto special = [&](int code) { ui::KeyEvent k; k.keyCode = code; rig.root->dispatchKey(k); };
    ui::MouseEvent dbl = mouseAt(cx, cy);
    dbl.clicks = 2;
    rig.root->dispatchMouseDown(dbl);
    rig.root->dispatchMouseUp(dbl);
    for (char c : std::string("98.5")) typeKey(c);
    special(juce::KeyPress::returnKey);
    CHECK_NEAR(rig.transport.tempo(), 98.5, 1e-9);
    CHECK_NEAR(rig.song.tempo, 98.5, 1e-9); // one undoable edit
    rig.history.undo(rig.song);
    CHECK_NEAR(rig.song.tempo, 128.0, 1e-9);

    // typing replaces, letters are ignored while typing, Escape leaves the value alone
    rig.transport.setTempo(120.0);
    rig.root->dispatchMouseDown(dbl);
    rig.root->dispatchMouseUp(dbl);
    for (char c : std::string("1a4b0")) typeKey(c);
    special(juce::KeyPress::escapeKey);
    CHECK_NEAR(rig.transport.tempo(), 120.0, 1e-9);
    // out-of-range entries clamp
    rig.root->dispatchMouseDown(dbl);
    rig.root->dispatchMouseUp(dbl);
    for (char c : std::string("5")) typeKey(c);
    special(juce::KeyPress::returnKey);
    CHECK_NEAR(rig.transport.tempo(), 20.0, 1e-9);

    // mouse wheel over the field: up raises, Shift is fine
    rig.transport.setTempo(100.0);
    ui::MouseEvent wheel = mouseAt(cx, cy);
    wheel.wheelDeltaY = 0.1f;
    rig.root->dispatchMouseWheel(wheel);
    CHECK(rig.transport.tempo() > 100.5);
    const double before = rig.transport.tempo();
    wheel.shift = true;
    rig.root->dispatchMouseWheel(wheel);
    CHECK(rig.transport.tempo() > before);
    CHECK(rig.transport.tempo() < before + 0.2);

    // while typing, letters are not shortcuts (the computer keyboard / automation key stay quiet)
    x.automationVisible = false;
    rig.root->dispatchMouseDown(dbl);
    rig.root->dispatchMouseUp(dbl);
    typeKey('a');
    CHECK(! x.automationVisible);
    special(juce::KeyPress::escapeKey);
}

#include "gfx/Brand.h"
#include "ui/views/PreferencesPanel.h"
#include "ui/views/ArrangementView.h"

TEST_CASE("Settings: category sidebar routes real controls and modal clipping prevents hidden actions")
{
    ui::UiContext ctx;
    ctx.preferencesOpen = true;
    ui::MainLayout root(ctx); root.setBounds({0, 0, 1000, 700});
    auto* settings = findWidget<ui::PreferencesPanel>(root); REQUIRE(settings);
    juce::TemporaryFile file(".png");
    auto draw = [&] { REQUIRE(gfx::renderToPng(root, 1000, 700, 1, file.getFile().getFullPathName().toStdString())); };
    auto click = [&](const std::string& label) {
        draw(); const auto r = settings->controlBounds(label); REQUIRE(! r.isEmpty());
        root.dispatchMouseDown(mouseAt(r.centreX(), r.centreY())); root.dispatchMouseUp(mouseAt(r.centreX(), r.centreY()));
    };
    draw();
    const auto frame = findWidget<ui::ArrangementView>(root)->boundsInRoot();
    const auto settingsImage = juce::ImageFileFormat::loadFrom(file.getFile());
    // No focus frame over the panel: its column matches the pixels beside it. UI-63: the panel is the prompts' dark one
    // whatever the theme.
    const int frameY = (int) settings->panelRect().bottom() - 10;
    const auto underFrame = settingsImage.getPixelAt((int) frame.x + 1, frameY), beside = settingsImage.getPixelAt((int) frame.x + 6, frameY);
    CHECK(std::abs(underFrame.getRed() - beside.getRed()) <= 2); CHECK(std::abs(underFrame.getGreen() - beside.getGreen()) <= 2);
    CHECK(underFrame.getRed() < 0x30 && underFrame.getGreen() < 0x30 && underFrame.getBlue() < 0x30);
    {
        // Hover lifts a button like the prompt's (buttonHot), and leaving the panel drops it again.
        const auto r = settings->controlBounds("Reset Zoom"); REQUIRE(! r.isEmpty());
        auto fillAt = [&] { draw(); return juce::ImageFileFormat::loadFrom(file.getFile()).getPixelAt((int) r.x + 4, (int) r.centreY()).getARGB(); };
        CHECK(fillAt() == gfx::brand::panel::button);
        root.dispatchMouseMove(mouseAt(r.centreX(), r.centreY())); CHECK(fillAt() == gfx::brand::panel::buttonHot);
        root.dispatchMouseExit(); CHECK(fillAt() == gfx::brand::panel::button);
    }
    int scans = 0, auScans = 0, retries = 0, folder = -1, config = 0;
    ctx.setUiZoom = [&](float zoom) { ctx.uiZoom = zoom; };
    click("Zoom In"); CHECK_NEAR(ctx.uiZoom, 1.1, 1e-6);
    click("Reset Zoom"); CHECK_NEAR(ctx.uiZoom, 1, 1e-6);
    click("Computer MIDI Keyboard"); CHECK(ctx.computerKeyboard);
    ctx.useBuiltinTheme = [&](bool dark) { ctx.theme.useBuiltin(dark); };
    click("Theme & Colors"); CHECK(ctx.settingsPage == (int) ui::PreferencesPanel::Tab::Theme);
    click("Dark"); CHECK(ctx.theme.sourceName == "Built-in Dark");
    click("Light"); CHECK(ctx.theme.sourceName == "Built-in Light");
    ctx.showAudioSettings = [&] { ++config; };
    click("Audio"); click("Channel Configuration"); CHECK(config == 1);
    ctx.midiInputRows = [] { return std::vector<ui::UiContext::MidiInputRow>{{"a", "Controller", true, false}}; };
    ctx.setMidiInputRoles = [&](const std::string& id, bool track, bool remote) { CHECK(id == "a"); CHECK(track); CHECK(remote); ++config; };
    click("Tempo & MIDI"); click("Remote a"); CHECK(config == 2);
    ctx.chooseLibraryFolder = [&](bool packs) { folder = packs ? 1 : 0; };
    click("Library"); click("Location of User Library"); CHECK(folder == 0);
    click("Folder for Packs"); CHECK(folder == 1);
    ctx.scanPlugins = [&] { ++scans; }; ctx.scanAudioUnits = [&] { ++auScans; }; ctx.clearFailedPlugins = [&] { ++retries; };
    click("Plug-Ins"); click("Rescan Plug-Ins"); CHECK(scans == 1);
    click("Scan Audio Units"); CHECK(auScans == 1);
    click("Retry Failed Plug-Ins"); CHECK(retries == 1); CHECK(auScans == 2);
    ctx.scanning = true; draw(); CHECK(settings->controlBounds("Rescan Plug-Ins").isEmpty());
    ctx.scanning = false;
    ctx.failedPlugins.assign(100, "/tmp/failed.vst3"); draw();
    const auto panel = settings->panelRect();
    ui::MouseEvent wheel = mouseAt(panel.right() - 80, panel.centreY()); wheel.wheelDeltaY = -100;
    root.dispatchMouseWheel(wheel); draw(); CHECK(settings->controlBounds("Retry Failed Plug-Ins").isEmpty());
    // A category switch resets the content scroll without losing the sidebar or executing off-screen buttons.
    click("Display & Input"); draw(); CHECK(! settings->controlBounds("Zoom In").isEmpty()); CHECK(retries == 1);
    root.dispatchMouseDown(mouseAt(2, 2)); root.dispatchMouseUp(mouseAt(2, 2)); CHECK(ctx.preferencesOpen);
    ui::KeyEvent escape; escape.keyCode = juce::KeyPress::escapeKey; root.dispatchKey(escape); CHECK(! ctx.preferencesOpen);
}

TEST_CASE("Settings: built-in themes preserve dragged layout metrics and restore light colors")
{
    ui::Theme theme;
    const auto light = theme.color("SurfaceBackground");
    theme.metrics.detailHeight = 317;
    theme.useBuiltin(true); CHECK(theme.color("SurfaceBackground") != light); CHECK_NEAR(theme.metrics.detailHeight, 317, 1e-6);
    theme.useBuiltin(false); CHECK(theme.color("SurfaceBackground") == light); CHECK_NEAR(theme.metrics.detailHeight, 317, 1e-6);
}

TEST_CASE("browser disclosure: folder arrows expand inline, Right is idempotent, Left selects the parent and folds")
{
    ui::UiContext ctx;
    ctx.browserPlaces = {"/tmp/Tree"};
    ctx.browserFiles = {{"/tmp/Tree/Folder", true}, {"/tmp/Tree/last.wav", false}};
    ctx.browserFolderChildren["/tmp/Tree/Folder"] = {{"/tmp/Tree/Folder/child.wav", false}};
    int requests = 0, drops = 0;
    std::string preview;
    ctx.openBrowserFolder = [&](const auto& path) { ctx.browserFolder = path; };
    ctx.expandBrowserFolder = [&](const auto&) { ++requests; };
    ctx.previewSample = [&](const auto& path) { preview = path; };
    ctx.dropBrowserItem = [&](const auto&, int, double, int) { ++drops; };
    ui::MainLayout root(ctx); root.setBounds({0, 0, 1200, 700}); root.layout();
    auto* browser = findWidget<ui::BrowserPanel>(root); REQUIRE(browser);
    auto click = [&](ui::Rect r, bool arrow = false) {
        const auto origin = browser->boundsInRoot();
        auto e = mouseAt(origin.x + (arrow ? r.x + 12 : r.centreX()), origin.y + r.centreY());
        root.dispatchMouseDown(e); root.dispatchMouseUp(e);
    };
    auto key = [&](int code) { root.dispatchKey({.keyCode = code}); };
    click(browser->sidebarRowBounds(ui::BrowserPanel::Splice + 1));
    click(browser->listRowBounds(0), true);
    CHECK(ctx.browserFolder == "/tmp/Tree"); CHECK(requests == 0); // cached children
    key(juce::KeyPress::rightKey); key(juce::KeyPress::rightKey);
    REQUIRE(gfx::renderToPng(root, 1200, 700, 2, "/tmp/sonora-browser-disclosure.png"));
    key(juce::KeyPress::downKey);
    CHECK(preview == "/tmp/Tree/Folder/child.wav");
    key(juce::KeyPress::leftKey); // parent selection
    key(juce::KeyPress::leftKey); // collapse
    key(juce::KeyPress::downKey);
    CHECK(preview == "/tmp/Tree/last.wav");
    CHECK(drops == 0);
    browser->showCategory(ui::BrowserPanel::AudioEffects); // device group: Right must never load a device
    click(browser->listRowBounds(0), true);
    key(juce::KeyPress::rightKey); key(juce::KeyPress::downKey); key(juce::KeyPress::rightKey);
    CHECK(drops == 0);
}

TEST_CASE("shortcuts: view toggles, focus navigation, global zoom and quantization match their menu actions")
{
    BarRig rig;
    auto& x = rig.ctx;
    auto key = [&](uint32_t ch, bool cmd = false, bool alt = false, bool shift = false, int code = 0) {
        return rig.root->dispatchKey({.keyCode = code, .textChar = ch, .shift = shift, .cmd = cmd, .alt = alt});
    };
    x.mainView = ui::MainView::Session; rig.root->layout();
    auto* session = findWidget<ui::SessionView>(*rig.root); REQUIRE(session);
    rig.root->setKeyboardFocus(session);
    key(0, false, false, true, juce::KeyPress::tabKey);
    CHECK(x.mainView == ui::MainView::Session); CHECK(x.detailVisible); CHECK(x.detailTab == ui::DetailTab::Clip);
    key(0, false, false, false, juce::KeyPress::F12Key);
    CHECK(x.detailTab == ui::DetailTab::Devices);
    key('4', true, true); CHECK(! x.detailVisible);
    key('4', true, true); CHECK(x.detailVisible);
    key('m', true, true); CHECK(! x.mixerVisible);
    key('s', true, true); CHECK(! x.sendsVisible);
    key('5', true, true); CHECK(x.browserVisible);
    key('2', false, true); CHECK(x.mainView == ui::MainView::Arrangement);
    CHECK(rig.root->keyboardFocus() == findWidget<ui::ArrangementView>(*rig.root));
    key('1', false, true); CHECK(x.mainView == ui::MainView::Session); CHECK(rig.root->keyboardFocus() == session);
    key('+', true); CHECK_NEAR(x.uiZoom, 1.1, 0.0001);
    key('-', true); CHECK_NEAR(x.uiZoom, 1.0, 0.0001);
    for (auto [ch, expected] : {std::pair{'6', 11}, {'7', 9}, {'8', 7}, {'9', 4}, {'0', 0}})
    { key((uint32_t) ch, true); CHECK(rig.song.globalQuantisation == expected); }
    int inserted = 0, arrangementRecord = 0, sessionRecord = 0;
    x.insertMidiClip = [&] { ++inserted; }; x.toggleRecording = [&] { ++arrangementRecord; }; x.toggleSessionRecording = [&] { ++sessionRecord; };
    key('M', true, false, true); CHECK(inserted == 1);
    key(0, false, false, false, juce::KeyPress::F9Key);
    key(0, true, false, true, juce::KeyPress::F9Key);
    CHECK(arrangementRecord == 1); CHECK(sessionRecord == 1);
    key('m'); CHECK(x.computerKeyboard);
    key('b', false, false, true); CHECK(x.drawMode); // Shift makes single-letter shortcuts available during keyboard input
    key('m'); CHECK(! x.computerKeyboard);
}

TEST_CASE("context commands: track menus match selection and clip actions keep their original identity")
{
    BarRig rig;
    auto& ctx = rig.ctx;
    ctx.selectedTrack = 0;
    ctx.groupSelectedTracks = [] {};
    auto actions = ui::trackContextActions(ctx);
    REQUIRE(actions.size() > 10);
    CHECK(actions[0].label == "Cut"); CHECK(! actions[0].enabled);
    CHECK(actions[1].label == "Copy"); CHECK(actions[4].label.empty()); CHECK(actions[5].label == "Rename");
    int renames = 0;
    ctx.renameSelection = [&] { ++renames; };
    actions = ui::trackContextActions(ctx);
    const auto rename = actions[5].run;
    rename(); CHECK(renames == 1);
    const auto originalId = rig.song.tracks[0].id;
    rig.song.tracks[0].id += 1000; rename(); CHECK(renames == 1);
    rig.song.tracks[0].id = originalId;
    model::Clip clip; clip.uid = model::allocateClipUid(); clip.currentEnd = 4;
    rig.song.tracks[0].arrangementClips.push_back(clip);
    const auto location = model::ClipLocation::arrangement(0, clip.uid);
    auto commands = ui::clipContextActions(ctx, location);
    REQUIRE(commands.size() > 8);
    CHECK(commands[3].label == "Duplicate");
    auto duplicate = commands[3].run;
    const auto before = rig.song.tracks[0].arrangementClips.size();
    duplicate(); CHECK(rig.song.tracks[0].arrangementClips.size() == before + 1);
    rig.history.undo(rig.song);
    CHECK(rig.song.tracks[0].arrangementClips.size() == before);
    ctx.recording = true;
    commands = ui::clipContextActions(ctx, location);
    CHECK(! commands[3].enabled); CHECK(! commands[4].enabled);
    ctx.recording = false;
    std::erase_if(rig.song.tracks[0].arrangementClips, [&](const auto& current) { return current.uid == clip.uid; });
    duplicate(); // deleted identity cannot edit a different clip
    CHECK(rig.song.tracks[0].arrangementClips.size() == before - 1);
}

TEST_CASE("track menu: supported insert duplicate content and take actions are distinct from unavailable rendering workflows")
{
    BarRig rig;
    rig.ctx.duplicateSelectedTracks = [] {};
    rig.ctx.insertTrack = [](bool) {};
    auto actions = ui::trackContextActions(rig.ctx);
    auto action = [&](const char* label) -> ui::MenuAction {
        for (const auto& item : actions) if (item.label == label) return item;
        REQUIRE(false); return {};
    };
    CHECK(action("Duplicate").enabled); CHECK(action("Insert Audio Track").enabled); CHECK(action("Insert MIDI Track").enabled);
    CHECK(! action("Freeze Track").enabled); CHECK(! action("Bounce Track in Place").enabled); CHECK(! action("Insert Return Track").enabled);
    auto show = action("Show Take Lanes"); REQUIRE(show.enabled); show.run();
    CHECK(rig.ctx.unfoldedTakeTracks == std::vector<int>{0}); show.run(); CHECK(rig.ctx.unfoldedTakeTracks.empty());
    auto insert = action("Insert Take Lane"); REQUIRE(insert.enabled); insert.run();
    REQUIRE(rig.song.tracks[0].takeLanes.size() == 1); CHECK(rig.song.tracks[0].takeLanes[0].clips.empty());
    CHECK(rig.history.undoLabel() == "Insert Take Lane");
    juce::TemporaryFile file(".als"); REQUIRE(io::saveAls(rig.song, file.getFile()).ok);
    auto saved = io::loadAls(file.getFile()); REQUIRE(saved); CHECK(saved.song->tracks[0].takeLanes.size() == 1);
    REQUIRE(rig.history.undo(rig.song)); CHECK(rig.song.tracks[0].takeLanes.empty());
    auto content = action("Select Track Content"); REQUIRE(content.enabled); content.run();
    CHECK(rig.ctx.arrangementSelection.active);
    CHECK_NEAR(rig.ctx.arrangementSelection.start, rig.song.tracks[0].arrangementClips[0].currentStart, 1e-9);
    auto menu = ui::createTrackContextMenu(rig.ctx);
    juce::PopupMenu::MenuItemIterator items(menu);
    bool palette = false;
    while (items.next()) if (items.getItem().customComponent) { int w = 0, h = 0; items.getItem().customComponent->getIdealSize(w, h); CHECK(w == 250); CHECK(h == 91); palette = true; }
    CHECK(palette);
    rig.ctx.recording = true;
    for (const auto& item : ui::trackContextActions(rig.ctx))
        if (item.label == "Duplicate" || item.label == "Insert Audio Track" || item.label == "Insert MIDI Track") CHECK(! item.enabled);
}

TEST_CASE("shortcut focus: duplicate notes and velocity edits stay in the note editor, grouping never groups tracks")
{
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml")); REQUIRE(loaded);
    rig.song = *loaded.song;
    auto& ctx = rig.ctx;
    ctx.detailVisible = true; ctx.detailTab = ui::DetailTab::Clip;
    auto& clip = rig.song.tracks[0].arrangementClips[0];
    ctx.selectedClipTrack = 0; ctx.selectedClipUid = clip.uid;
    rig.root->layout();
    auto* roll = findWidget<ui::PianoRoll>(*rig.root); REQUIRE(roll);
    rig.root->setKeyboardFocus(roll);
    auto key = [&](uint32_t ch, bool cmd = false, bool shift = false, int code = 0) {
        return rig.root->dispatchKey({.keyCode = code, .textChar = ch, .shift = shift, .cmd = cmd});
    };
    key('A', true);
    const auto count = clip.notes.size(); REQUIRE(count > 0);
    const int pitch = clip.notes.front().pitch;
    const float velocity = clip.notes.front().velocity;
    key(0, true, false, juce::KeyPress::upKey);
    CHECK(clip.notes.front().pitch == pitch);
    CHECK_NEAR(clip.notes.front().velocity, std::min(127.0f, velocity + 1), 0.001);
    key('D', true); CHECK(clip.notes.size() == count * 2);
    CHECK(rig.history.undoLabel() == "Duplicate Notes");
    key('D', true); CHECK(clip.notes.size() == count * 3); // only the selected copies duplicate again
    int grouped = 0; ctx.groupSelectedTracks = [&] { ++grouped; };
    key('G', true); CHECK(grouped == 0);
    CHECK(ctx.statusText == "Note grouping is not implemented");
    const auto clips = rig.song.tracks[0].arrangementClips.size();
    roll->keyPressed({.keyCode = juce::KeyPress::deleteKey});
    CHECK(rig.song.tracks[0].arrangementClips.size() == clips);
    const float headerX = rig.root->width() - ctx.theme.metrics.outerMargin - ctx.arrangementHeaderWidth() + 30;
    const float headerY = ctx.theme.metrics.controlBarHeight + ui::ArrangementView::rulerHeightFor(! rig.song.locators.empty()) + 8;
    rig.root->dispatchMouseDown(mouseAt(headerX, headerY)); rig.root->dispatchMouseUp(mouseAt(headerX, headerY));
    CHECK(ctx.selectedClipUid == -1);
    const auto remainingId = rig.song.tracks[1].id;
    const auto remainingClips = rig.song.tracks[1].arrangementClips.size();
    key(0, false, false, juce::KeyPress::deleteKey);
    REQUIRE(rig.song.tracks.size() == 1);
    CHECK(rig.song.tracks[0].id == remainingId);
    CHECK(rig.song.tracks[0].arrangementClips.size() == remainingClips);
}

#include "ui/widgets/Knob.h"
#include "ui/widgets/Fader.h"
#include "ui/widgets/Buttons.h"

TEST_CASE("control keyboard focus: Delete resets a parameter, arrows adjust it, right drags and button releases never edit")
{
    ui::UiContext ctx;
    ui::RootWidget root(ctx);
    float value = 0.7f, gain = 0.2f;
    auto* knob = root.add<ui::Knob>("Mix", ui::Knob::Source{[&] { return value; }, [&](float v) { value = v; }, 0, 1, 0.5f, false, {}});
    root.setKeyboardFocus(knob);
    root.dispatchKey({.keyCode = juce::KeyPress::deleteKey}); CHECK_NEAR(value, 0.5, 0.001);
    root.dispatchKey({.keyCode = juce::KeyPress::upKey}); CHECK(value > 0.5f);
    auto event = mouseAt(10, -100); event.right = true;
    const auto before = value; knob->mouseDrag(event); CHECK_NEAR(value, before, 0.001);
    auto* fader = root.add<ui::Fader>(); fader->getGain = [&] { return gain; }; fader->setGain = [&](float v) { gain = v; };
    root.setKeyboardFocus(fader);
    root.dispatchKey({.keyCode = juce::KeyPress::deleteKey}); CHECK_NEAR(gain, 1, 0.001);
    fader->mouseDrag(event); CHECK_NEAR(gain, 1, 0.001);
    int toggles = 0;
    auto* button = root.add<ui::TextButton>("Arm"); button->setBounds({0, 0, 20, 20}); button->onClick = [&] { ++toggles; };
    event.x = event.y = 10; button->mouseDown(event); button->mouseUp(event); CHECK(toggles == 0);
    root.setBounds({0, 0, 200, 200});
    root.dispatchMouseDown(event); event.right = false; root.dispatchMouseUp(event); CHECK(toggles == 0);
}

TEST_CASE("Cmd+D duplicates the selected track however it was selected (header, lane, empty slot), not over a time selection")
{
    BarRig rig;
    auto& ctx = rig.ctx;
    int duplicates = 0; ctx.duplicateSelectedTracks = [&] { ++duplicates; };
    auto pressCmdD = [&] { return rig.root->dispatchUserKey({.keyCode = 'D', .textChar = 'D', .cmd = true}); };
    auto click = [&](float x, float y) { rig.root->dispatchMouseDown(mouseAt(x, y)); rig.root->dispatchMouseUp(mouseAt(x, y)); };

    ctx.mainView = ui::MainView::Arrangement; rig.root->layout();
    auto* arrangement = findWidget<ui::ArrangementView>(*rig.root); REQUIRE(arrangement);
    const float headerLeft = rig.root->width() - ctx.theme.metrics.outerMargin - ctx.arrangementHeaderWidth();
    const float laneY = ctx.theme.metrics.controlBarHeight + ui::ArrangementView::rulerHeightFor(! rig.song.locators.empty()) + 8;
    click(headerLeft + 30, laneY); // the track's name
    CHECK(ctx.sessionTrackSelection);
    CHECK(pressCmdD()); CHECK(duplicates == 1);
    for (const auto& clip : rig.song.tracks[0].arrangementClips) REQUIRE(clip.currentStart > 2.0); // beat 1 of track 1 is empty
    click(arrangement->boundsInRoot().x + (float) ((1.0 - ctx.scrollBeats) * ctx.pixelsPerBeat), laneY); // the track's empty lane
    CHECK(! ctx.sessionTrackSelection); CHECK(ctx.selectedClipUid < 0); CHECK(ctx.selectedTrack == 0);
    CHECK(pressCmdD()); CHECK(duplicates == 2);
    ctx.arrangementSelection = {true, 4.0, 8.0, 0, 0}; // a time selection duplicates time, not the track
    CHECK(pressCmdD()); CHECK(duplicates == 2);
    CHECK(ctx.statusText == "Duplicated time selection");
    ctx.arrangementSelection = {};

    ctx.mainView = ui::MainView::Session; rig.root->layout();
    auto* session = findWidget<ui::SessionView>(*rig.root); REQUIRE(session);
    const auto s = session->boundsInRoot();
    click(s.x + 40, s.y + 5); // the track's title
    CHECK(ctx.sessionTrackSelection);
    CHECK(pressCmdD()); CHECK(duplicates == 3);
    int emptyScene = -1;
    for (size_t scene = 0; scene < rig.song.tracks[0].slots.size(); ++scene)
        if (! rig.song.tracks[0].slots[scene].clip) { emptyScene = (int) scene; break; }
    REQUIRE(emptyScene >= 0);
    click(s.x + 40, s.y + ctx.theme.metrics.sessionHeaderHeight + ((float) emptyScene + 0.5f) * ctx.theme.metrics.sessionSlotHeight);
    CHECK(ctx.selectedTrack == 0); CHECK(ctx.selectedClipUid < 0);
    CHECK(pressCmdD()); CHECK(duplicates == 4);
}

TEST_CASE("DJ: toolbar, Finder drop, three-song auto mix and studio return leave the project intact")
{
    juce::CriticalSection lock;
    engine::DjMixer mixer(lock);
    BarRig rig;
    rig.ctx.dj = &mixer;
    const auto view = rig.ctx.mainView;
    auto* dj = findWidget<ui::DjView>(*rig.root);
    REQUIRE(dj);
    bool assistant = false;
    rig.ctx.toggleAssistant = [&] { assistant = true; };
    for (const auto& child : rig.bar->children())
    {
        const auto* button = dynamic_cast<ui::TextButton*>(child.get());
        if (! button || (button->label() != "AI" && button->label() != "DJ")) continue;
        const auto b = child->boundsInRoot();
        const auto e = mouseAt(b.centreX(), b.centreY());
        rig.root->dispatchMouseDown(e); rig.root->dispatchMouseUp(e);
    }
    REQUIRE(assistant && dj->visible);
    juce::TemporaryFile file(".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream = file.getFile().createOutputStream();
        auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(12000).withNumChannels(1).withBitsPerSample(16));
        REQUIRE(writer);
        juce::AudioBuffer<float> samples(1, 36000);
        std::fill_n(samples.getWritePointer(0), 36000, .25f);
        REQUIRE(writer->writeFromAudioSampleBuffer(samples, 0, samples.getNumSamples()));
    }
    const auto path = file.getFile().getFullPathName().toStdString();
    REQUIRE(rig.root->dispatchFileDrop(mouseAt(90, 680), {path, path, path}));
    const auto wait = [&] {
        for (int i = 0; i < 500 && dj->loading(); ++i) { juce::Thread::sleep(5); dj->tick(); }
    };
    wait();
    REQUIRE(mixer.track(0) && mixer.track(1));
    mixer.automatic(true);
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::spaceKey}));
    juce::AudioBuffer<float> block(2, 1200);
    for (int i = 0; i < 50; ++i)
    {
        block.clear(); mixer.render(block.getArrayOfWritePointers(), 2, 1200, 12000);
        dj->tick(); wait();
        CHECK(block.getMagnitude(1, 0, 1200) > .18f);
    }
    CHECK(mixer.status().lead == 0 && mixer.status().decks[0].playing);
    REQUIRE(rig.root->dispatchKey({.keyCode = juce::KeyPress::escapeKey}));
    CHECK(! dj->visible && rig.bar->visible && ! mixer.status().decks[0].playing);
    CHECK(! rig.history.canUndo() && rig.ctx.mainView == view);

    // Drop a directory, including a nested song, while the studio browser is shown.
    rig.ctx.browserVisible = true;
    rig.ctx.toggleDj();
    REQUIRE(dj->visible && rig.bar->visible);
    juce::TemporaryFile folder;
    const auto nested = folder.getFile().getChildFile("House");
    REQUIRE(nested.createDirectory().wasOk());
    const auto wavPath = nested.getChildFile("track.wav");
    REQUIRE(file.getFile().copyFileTo(wavPath));
    REQUIRE(file.getFile().copyFileTo(folder.getFile().getChildFile("first.wav")));
    const auto format = engine::inspectDjFile(wavPath);
    CHECK(format.lossless && format.label.find("16 bit") != std::string::npos);
    CHECK_NEAR(format.duration, 3., .001);
    for (auto& child : dj->children())
        if (auto* button = dynamic_cast<ui::TextButton*>(child.get()); button && button->label() == "Clear") button->onClick();
    REQUIRE(! mixer.track(0) && ! mixer.track(1));
    REQUIRE(rig.root->dispatchFileDrop(mouseAt(90, 680), {folder.getFile().getFullPathName().toStdString()}));
    wait();
    CHECK(mixer.track(0) && mixer.track(1));
    int djTargets = 0;
    for (auto& child : dj->children())
        if (child->midiTarget && child->midiTarget->kind == midi::ControlTarget::Kind::Dj) ++djTargets;
    CHECK(djTargets >= 25);
    mixer.automatic(true);
    mixer.play(0);
    for (int i = 0; i < 60; ++i)
    {
        mixer.render(block.getArrayOfWritePointers(), 2, 1200, 12000);
        rig.root->tickTree();
    }
    REQUIRE(! mixer.status().decks[0].playing && ! mixer.status().decks[1].playing);
    dj->enqueue({path});
    wait();
    CHECK(mixer.status().decks[0].playing || mixer.status().decks[1].playing);
    rig.ctx.toggleDj();
    folder.getFile().deleteRecursively();
}

TEST_CASE("mastering: toolbar explanations and switching leave the project intact")
{
    BarRig rig;
    for (const auto& child : rig.bar->children()) CHECK(! child->tooltip.empty());
    const auto box = rig.bar->timeSignatureBounds();
    rig.bar->mouseMove(mouseAt(box.centreX(), box.centreY()));
    CHECK(rig.bar->tooltip.find("Time signature") != std::string::npos);
    rig.click(rig.bar->children().size() - 1);
    REQUIRE(rig.ctx.mastering);
    CHECK(! findWidget<ui::ArrangementView>(*rig.root)->visible);
    CHECK(! rig.history.canUndo());
    CHECK(rig.root->dispatchKey({.keyCode = juce::KeyPress::escapeKey}));
    CHECK(! rig.ctx.mastering);
    CHECK(findWidget<ui::ArrangementView>(*rig.root)->visible);
}

TEST_CASE("mastering: link two tracks, drag their shared low shelf and switch to Apple delivery")
{
    const ClassicChain classic;
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.song = *loaded.song;
    engine::SampleCache cache;
    std::unique_ptr<engine::EngineGraph> graph;
    const auto rebuild = [&] {
        graph = std::move(engine::buildGraph(rig.song, {}, cache).graph);
        graph->prepare(48000, 512);
        rig.ctx.graph = graph.get();
        rig.ctx.controls = graph->controls;
    };
    rig.ctx.addMasterDevice = [&](int track, int range, float gain) {
        auto edit = engine::masteringEdit(rig.song, track, range, gain);
        REQUIRE(edit.apply);
        rig.history.perform(rig.song, std::move(edit));
        rebuild();
    };
    rebuild();
    rig.ctx.toggleMastering();
    findWidget<ui::MasteringView>(*rig.root)->showPage(ui::MasteringView::Page::Tools);
    juce::TemporaryFile png(".png");
    const auto draw = [&] { REQUIRE(gfx::renderToPng(*rig.root, 900, 560, 1, png.getFile().getFullPathName().toStdString())); };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    click(274, 60); // EQ Links
    click(310, 287);
    click(310, 320);
    rig.root->dispatchMouseDown(mouseAt(310, 190));
    rig.root->dispatchMouseDrag(mouseAt(310, 140));
    rig.root->dispatchMouseUp(mouseAt(310, 140));
    for (size_t i = 0; i < 2; ++i)
    {
        auto& device = graph->nodes[i].processorForModelDevice;
        REQUIRE(! device.empty() && device.back());
        CHECK(device.back()->name() == "Sonora Tone Group");
        CHECK_NEAR(device.back()->getParameter(1), 4, .001);
    }
    click(390, 60);
    click(770, 210);
    REQUIRE(rig.song.main.devices.size() == 4);
    auto& mainDevices = graph->nodes.back().processorForModelDevice;
    REQUIRE(mainDevices.size() == 4);
    mainDevices[1]->setBypassed(true);
    click(110, 419);
    for (auto* d : mainDevices) CHECK(d->isBypassed());
    click(110, 419);
    for (size_t i = 0; i < 4; ++i) CHECK(mainDevices[i]->isBypassed() == (i == 1));
    rig.ctx.showChoices = [](const auto&, const auto&, auto pick) { pick(2); };
    click(798, 305);
    CHECK_NEAR(mainDevices[2]->getParameter(4), 55, .001);
    click(774, 170);
    click(842, 60);
    CHECK(rig.ctx.exportOpen && rig.ctx.exportSettings.bitDepth == 24);
    CHECK(! rig.ctx.exportSettings.normalize && rig.ctx.exportSettings.target == 0);
    rig.root.reset();
}

TEST_CASE("mastering: six audible seconds suggest links and measured settings without editing until requested")
{
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.song = *loaded.song;
    engine::SampleCache cache;
    auto graph = std::move(engine::buildGraph(rig.song, {}, cache).graph);
    graph->prepare(48000, 512);
    rig.ctx.graph = graph.get();
    rig.ctx.controls = graph->controls;
    engine::MasterMonitor monitor;
    monitor.prepare(48000);
    rig.ctx.monitor = &monitor;
    rig.ctx.toggleMastering();
    findWidget<ui::MasteringView>(*rig.root)->showPage(ui::MasteringView::Page::Tools);
    rig.root->tickTree();
    juce::TemporaryFile image(".png");
    const auto draw = [&] { REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString())); };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    rig.ctx.showChoices = [](const auto&, const auto&, auto pick) { pick(3); };
    click(115, 198);
    click(85, 401);
    rig.transport.play();
    rig.transport.beginBlock();
    std::array<float, 4800> signal{};
    for (size_t i = 0; i < signal.size(); ++i) signal[i] = .3f * (float) std::sin(2 * M_PI * 60 * (double) i / 48000.);
    for (int n = 0; n < 64; ++n)
    {
        (*graph->controls)[0].bandMeter.push(signal.data(), signal.data(), 4800, 48000);
        monitor.push(signal.data(), signal.data(), 4800);
        monitor.drainNow();
        rig.root->tickTree();
    }
    draw();
    CHECK(! rig.history.canUndo());
    bool linked = false, applied = false;
    rig.ctx.distributeTones = [&](const auto& bands, const auto&) {
        REQUIRE(bands.size() == 2);
        CHECK(bands[0] == 0);
        CHECK(bands[1] < 0);
        linked = true;
    };
    click(350, 60);
    click(1120, 113);
    click(470, 60);
    CHECK(linked);
    rig.ctx.applyMasterPlan = [&](const auto& plan) {
        CHECK_NEAR(plan.bus[2], 35, .001);
        CHECK(plan.eq[0] < 0);
        applied = true;
    };
    click(85, 473);
    CHECK(applied);
    rig.root.reset();
    monitor.setEnabled(false);
}

TEST_CASE("mastering: review eight EQ links, switch to broad bands and edit the eighth group")
{
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.song = *loaded.song;
    engine::SampleCache cache;
    std::unique_ptr<engine::EngineGraph> graph;
    const auto rebuild = [&] {
        graph = std::move(engine::buildGraph(rig.song, {}, cache).graph);
        graph->prepare(48000, 512);
        rig.ctx.graph = graph.get();
        rig.ctx.controls = graph->controls;
    };
    int scans = 0;
    rig.ctx.scanMaster = [&](const auto& request, auto done) {
        CHECK(request.mixCheck && ! request.match);
        ++scans;
        engine::MasterScanResult report;
        report.mix.tracks.resize((size_t) rig.ctx.numControlTracks() - 1);
        report.mix.tracks[0].peak = report.mix.tracks[1].peak = -3;
        report.mix.tracks[0].eqPower[0] = .87f;
        report.mix.tracks[1].eqPower[7] = .95f;
        done(report);
    };
    rig.ctx.distributeTones = [&](const auto& links, const auto& gains) {
        REQUIRE(links.size() == 2);
        CHECK(links[0] == 3 && links[1] == 10);
        rig.history.perform(rig.song, engine::distributeTones(rig.song, links, gains));
        rebuild();
    };
    rig.ctx.masterVersion = [&] { return rig.history.version(); };
    rebuild();
    rig.ctx.toggleMastering();
    findWidget<ui::MasteringView>(*rig.root)->showPage(ui::MasteringView::Page::Tools);
    juce::TemporaryFile image(".png");
    const auto draw = [&] {
        rig.root->tickTree();
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString()));
    };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    click(350, 60);
    click(1340, 113);
    CHECK(! rig.history.canUndo());
    click(190, 113); // Switching to broad bands only changes the proposals.
    CHECK(! rig.history.canUndo());
    click(300, 113);
    CHECK(scans == 1);
    auto* view = findWidget<ui::MasteringView>(*rig.root);
    REQUIRE(view);
    rig.root->dispatchMouseMove(mouseAt(1338, 320));
    CHECK(view->tooltip.find("11500 Hz") != std::string::npos);
    CHECK(view->tooltip.find("95%") != std::string::npos);
    click(1320, 113);
    REQUIRE(rig.history.canUndo());
    auto& devices = graph->nodes[1].processorForModelDevice;
    REQUIRE(! devices.empty() && devices.back());
    CHECK_NEAR(devices.back()->getParameter(20), 1, .001);
    rig.root->dispatchMouseDown(mouseAt(1340, 200));
    rig.root->dispatchMouseDrag(mouseAt(1340, 150));
    rig.root->dispatchMouseUp(mouseAt(1340, 150));
    CHECK_NEAR(devices.back()->getParameter(21), 4, .001);
    CHECK_NEAR(devices.back()->getParameter(5), 0, .001);
    bool approved = false;
    rig.ctx.askChoice = [&](const auto&, const auto&, auto, int, int, auto done) { done(approved ? 1 : 0); };
    click(1340, 113);
    REQUIRE(! rig.song.tracks[1].devices.empty());
    approved = true;
    click(1340, 113);
    CHECK(rig.song.tracks[1].devices.empty());
    rig.history.undo(rig.song);
    REQUIRE(! rig.song.tracks[1].devices.empty());
    rig.history.undo(rig.song);
    CHECK(rig.song.tracks[1].devices.empty());
    CHECK(! rig.history.canUndo());
    rig.root.reset();
}

TEST_CASE("mastering: hidden device overview releases Main before chain insertion, undo and redo")
{
    const ClassicChain classic;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine audio(host, midi);
    BarRig rig;
    auto& x = rig.ctx;
    auto& chain = rig.song.main.devices;
    chain.clear();
    auto existing = devices::nativeDeviceModel("StereoGain");
    existing.displayName = "Existing Main processor before mastering";
    existing.id = 401;
    chain.push_back(std::move(existing));
    audio.loadSong(rig.song);
    x.graph = audio.latestGraph();
    x.controls = audio.controls();
    x.referencePlayer = &audio.reference();
    const int main = x.graph->mainNode;
    x.selectedTrack = main;
    x.detailTab = ui::DetailTab::Devices;
    x.detailVisible = true;
    x.modelChanged = [&] { rig.root->layout(); };
    x.modelChanged();
    auto* detail = findWidget<ui::DetailView>(*rig.root);
    REQUIRE(detail && detail->visible && detail->children().size() == 1);
    x.toggleMastering();
    REQUIRE(! detail->visible);
    auto& node = x.graph->nodes[(size_t) main];
    REQUIRE(node.processorForModelDevice[0]);
    node.processorForModelDevice[0]->setBypassed(true);
    chain[0].enabled = false; // live state captured by AppController before an edit
    auto ref = std::make_unique<engine::MasterReference>();
    ref->name = "Master reference";
    ref->rate = 48000;
    ref->audio.setSize(2, 4800);
    ref->audio.clear();
    audio.reference().install(std::move(ref));
    juce::TemporaryFile image(".png");
    const auto draw = [&] {
        rig.root->tickTree();
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString()));
    };
    draw();
    const auto change = [&](auto action, size_t expected) {
        // beginDeviceEdit drops the song before mutating its vectors. Both song and
        // graph have the SAME addresses after updateTrackDevices, even across undo.
        x.song = nullptr;
        x.modelChanged();
        REQUIRE(detail->children().empty());
        action();
        audio.updateTrackDevices(main, rig.song);
        x.song = &rig.song;
        x.modelChanged();
        draw();
        CHECK(chain.size() == expected);
        CHECK(node.processorForModelDevice[0]->isBypassed());
        CHECK(audio.reference().file() != nullptr);
        CHECK(! detail->visible);
        CHECK(detail->children().size() == expected);
    };
    x.addMasterDevice = [&](int track, int range, float gain) {
        REQUIRE(track == main && range == -1);
        change([&] { rig.history.perform(rig.song, engine::masteringEdit(rig.song, track, range, gain)); }, 5);
    };
    x.addMasterDevice(main, -1, 0);
    change([&] { REQUIRE(rig.history.undo(rig.song)); }, 1);
    change([&] { REQUIRE(rig.history.redo(rig.song)); }, 5);
    x.toggleMastering();
    draw();
    CHECK(detail->visible && detail->children().size() == 5);
}

TEST_CASE("mastering: other Main processors switch individually and raw recall preserves prior bypass")
{
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine audio(host, midi);
    BarRig rig;
    rig.song.main.devices.clear();
    for (int i = 0; i < 2; ++i)
    {
        auto device = devices::nativeDeviceModel("StereoGain");
        device.id = 100 + i;
        device.displayName = i ? "Monitor calibration" : "Existing mix processing";
        rig.song.main.devices.push_back(std::move(device));
    }
    audio.loadSong(rig.song);
    rig.ctx.graph = audio.latestGraph();
    rig.ctx.controls = audio.controls();
    const auto& inputs = rig.ctx.graph->nodes[(size_t) rig.ctx.graph->mainNode].processorForModelDevice;
    REQUIRE(inputs.size() == 2 && inputs[0] && inputs[1]);
    rig.ctx.toggleMastering();
    findWidget<ui::MasteringView>(*rig.root)->showPage(ui::MasteringView::Page::Tools);
    juce::TemporaryFile image(".png");
    const auto draw = [&] {
        rig.root->tickTree();
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString()));
    };
    const auto press = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    press(280, 692);
    CHECK(! inputs[0]->isBypassed());
    CHECK(inputs[1]->isBypassed());
    press(150, 727);
    CHECK(inputs[0]->isBypassed());
    CHECK(inputs[1]->isBypassed());
    press(150, 727);
    CHECK(! inputs[0]->isBypassed());
    CHECK(inputs[1]->isBypassed());
    CHECK(rig.ctx.masterBypassIds.empty());
}

TEST_CASE("mastering: Full track, Free reference match and level-matched A/B from the Mastering view")
{
    const ClassicChain classic;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine audio(host, midi);
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.song = *loaded.song;
    audio.loadSong(rig.song);
    rig.ctx.graph = audio.latestGraph();
    rig.ctx.controls = audio.controls();
    rig.ctx.monitor = &audio.monitor();
    rig.ctx.referencePlayer = &audio.reference();
    rig.ctx.masterVersion = [&] { return rig.history.version(); };
    engine::MasterScanResult last;
    int scans = 0;
    float target = 0;
    rig.ctx.scanMaster = [&](const engine::MasterScanRequest& request, auto done) {
        if (request.match)
        {
            CHECK_NEAR(request.ceiling, 0, .001);
            CHECK_NEAR(request.targetLufs, target, .001);
        }
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0};
        REQUIRE(audio.beginOffline());
        last = engine::scanArrangement(audio, rig.song, request, progress, cancel);
        audio.endOffline();
        REQUIRE(last.error.empty());
        ++scans;
        done(last);
    };
    rig.ctx.applyMasterPlan = [&](const auto& plan) {
        CHECK(plan.match);
        const int main = rig.ctx.numControlTracks() - 1;
        rig.history.perform(rig.song, engine::masteringEdit(rig.song, main, -1, 0, &plan));
        audio.updateTrackDevices(main, rig.song);
    };
    rig.ctx.toggleMastering();
    findWidget<ui::MasteringView>(*rig.root)->showPage(ui::MasteringView::Page::Tools);
    juce::TemporaryFile image(".png");
    const auto draw = [&] {
        rig.root->tickTree();
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString()));
    };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    click(230, 401);
    REQUIRE(scans == 1);
    CHECK(! rig.history.canUndo());
    // A real file with the same spectrum and a much louder integrated level.
    juce::TemporaryFile wav(".wav");
    engine::ExportOptions opts;
    opts.endBeat = engine::Exporter::arrangementEndBeat(rig.song);
    opts.destination = wav.getFile();
    opts.normalize = true;
    opts.bitDepth = 32;
    std::atomic<float> fileProgress{0};
    std::atomic<bool> fileCancel{false};
    REQUIRE(audio.beginOffline());
    auto exported = engine::Exporter(audio, rig.song).run(opts, fileProgress, fileCancel);
    audio.endOffline();
    REQUIRE(exported.ok);
    auto ref = engine::MasterReference::read(opts.destination, fileCancel);
    REQUIRE(ref);
    target = ref->lufs;
    CHECK(target > last.output.integratedLufs + 6);
    ref->name = "Reference";
    audio.reference().install(std::move(ref));
    draw();
    CHECK(audio.reference().trimDb.load() < -6);
    click(1373, 181);
    click(160, 480);
    REQUIRE(scans == 2);
    REQUIRE(last.plan.match);
    CHECK_NEAR(last.output.integratedLufs, target, .3);
    CHECK(last.output.truePeakDb <= 0);
    REQUIRE(rig.song.main.devices.size() == 4);
    CHECK(! rig.ctx.exportOpen);
    CHECK(rig.ctx.exportState.files.empty());
    CHECK(! rig.transport.isPlaying());
    if (const auto* path = std::getenv("SONORA_MASTER_PREVIEW"))
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, path));
    const auto level = [&] {
        juce::AudioBuffer<float> dry(2, 1024), wet(2, 1024);
        for (int ch = 0; ch < 2; ++ch)
        {
            juce::FloatVectorOperations::fill(dry.getWritePointer(ch), .2f, 1024);
            juce::FloatVectorOperations::fill(wet.getWritePointer(ch), .4f, 1024);
        }
        audio.monitor().comparison.render(wet.getArrayOfWritePointers(), 2, dry, 1024, 48000);
        return wet.getSample(0, 1023);
    };
    const auto monitor = [&](int index) {
        rig.ctx.showChoices = [index](const auto& labels, const auto&, auto pick) {
            REQUIRE(labels.size() == 4);
            pick(index);
        };
        click(1150, 60);
    };
    monitor(3);
    CHECK(audio.reference().selected.load());
    monitor(0);
    click(85, 777);
    rig.transport.beginBlock();
    draw();
    CHECK(rig.transport.isPlaying());
    CHECK(! audio.reference().selected.load());
    CHECK_NEAR(level(), .4, .001);
    CHECK(! rig.ctx.exportOpen);
    CHECK(scans == 2);
    click(85, 777);
    rig.transport.beginBlock();
    draw();
    CHECK(! rig.transport.isPlaying());
    monitor(3);
    CHECK(audio.reference().selected.load());
    monitor(1);
    CHECK(! audio.reference().selected.load());
    CHECK_NEAR(level(), .2, .001);
    monitor(2);
    CHECK_NEAR(level(), .4 * std::pow(10., (last.output.beforeLufs - last.output.integratedLufs) / 20.), .001);
    // Render with B selected and verify the original processed level reaches the file.
    juce::TemporaryFile mastered(".wav");
    opts.destination = mastered.getFile();
    opts.normalize = false;
    REQUIRE(audio.beginOffline());
    const auto finalRender = engine::Exporter(audio, rig.song).run(opts, fileProgress, fileCancel);
    audio.endOffline();
    REQUIRE(finalRender.ok);
    auto readback = engine::MasterReference::read(opts.destination, fileCancel);
    REQUIRE(readback);
    CHECK_NEAR(readback->lufs, last.output.integratedLufs, .05);
    CHECK(readback->peak <= 0);
    monitor(0);
    CHECK_NEAR(level(), .4, .001);
    monitor(1);
    CHECK_NEAR(level(), .2, .001);
    click(1080, 97); // bypass the EQ and invalidate the measured report and trims
    CHECK_NEAR(level(), .4, .001);
    rig.history.undo(rig.song);
    CHECK(rig.song.main.devices.empty());
    CHECK(! rig.history.canUndo());
    rig.ctx.toggleMastering();
}

TEST_CASE("audio output: stable new endpoints prompt once, busy work defers, unplug and reconnect rearm")
{
    app::AudioOutputWatch watch;
    watch.observe("CoreAudio", {"Built-in", "AirPlay"});
    CHECK(watch.next("Built-in", false).empty());
    watch.observe("CoreAudio", {"AirPlay", "Built-in", "USB"});
    CHECK(watch.next("Built-in", false).empty());
    watch.observe("CoreAudio", {"AirPlay", "Built-in", "USB"});
    CHECK(watch.next("Built-in", true).empty());
    CHECK(watch.next("Built-in", false) == "USB");
    CHECK(watch.next("Built-in", false).empty());
    watch.observe("CoreAudio", {"Built-in"});
    CHECK(! watch.available("CoreAudio", "USB"));
    watch.observe("CoreAudio", {"Built-in", "USB"});
    watch.observe("CoreAudio", {"Built-in", "USB"});
    CHECK(watch.next("Built-in", false) == "USB");
    watch.observe("ASIO", {"A", "B"});
    CHECK(watch.next("A", false).empty());
    watch.observe("ASIO", {"A", "B", "C"});
    watch.observe("ASIO", {"A", "B", "C"});
    CHECK(watch.next("C", false).empty());
}

TEST_CASE("mastering: rack opens an independent EQ window for the right track and band")
{
    BarRig rig;
    auto edit = engine::masteringEdit(rig.song, 0, -2);
    REQUIRE(edit.apply);
    edit.apply(rig.song);
    engine::SampleCache cache;
    auto graph = std::move(engine::buildGraph(rig.song, {}, cache).graph);
    graph->prepare(48000, 512);
    rig.ctx.graph = graph.get();
    rig.ctx.controls = graph->controls;
    const int device = (int) rig.song.tracks[0].devices.size() - 1;
    auto key = rig.ctx.wavetableKey(0, device);
    REQUIRE(key);
    auto* eq = dynamic_cast<devices::MasterEq*>(graph->nodes[0].processorForModelDevice[(size_t) device]);
    REQUIRE(eq);
    bool opened = false;
    ui::RootWidget rack(rig.ctx);
    rack.setBounds({0, 0, 598, 239});
    auto* face = ui::addMasteringFace(rack, eq, {}, [&] { opened = true; });
    REQUIRE(face != nullptr);
    face->setBounds(rack.localBounds());
    face->layout();
    rack.dispatchMouseDown(mouseAt(539, 20));
    rack.dispatchMouseUp(mouseAt(539, 20));
    CHECK(opened);
    ui::ProFaceWindowView window(rig.ctx, *key);
    window.setBounds({0, 0, 1180, 630});
    window.sync();
    auto* view = findWidget<ui::MasteringView>(window);
    REQUIRE(view);
    juce::TemporaryFile image(".png");
    auto draw = [&] {
        window.tickTree();
        REQUIRE(gfx::renderToPng(window, 1180, 630, 1, image.getFile().getFullPathName().toStdString()));
    };
    draw();
    auto event = mouseAt(468, 211);
    event.clicks = 2;
    window.dispatchMouseDown(event);
    window.dispatchMouseUp(event);
    draw();
    constexpr int k = devices::MasterEq::Stride * 3;
    CHECK(eq->getParameter(k) > .5f);
    CHECK(eq->getParameter(k + devices::MasterEq::Gain) > 2);
    // Find and click the card's X in its actual above/below placement.
    bool closed = false;
    for (int y : {143, 247})
    {
        const auto close = mouseAt(568, (float) y);
        window.dispatchMouseMove(close);
        if (! view->tooltip.starts_with("Hide controls")) continue;
        window.dispatchMouseDown(close);
        window.dispatchMouseUp(close);
        draw();
        window.dispatchMouseMove(close);
        CHECK(! view->tooltip.starts_with("Hide controls"));
        closed = true;
        break;
    }
    REQUIRE(closed);
    CHECK(eq->getParameter(k) > .5f);
    window.dispatchMouseDown(mouseAt(468, 211));
    window.dispatchMouseUp(mouseAt(468, 211));
    draw();
    const float q = eq->getParameter(k + devices::MasterEq::Q);
    event.wheelDeltaY = 1;
    window.dispatchMouseWheel(event);
    CHECK(eq->getParameter(k + devices::MasterEq::Q) > q);
    using E = devices::MasterEq;
    auto wheel = event;
    wheel.alt = true;
    window.dispatchMouseWheel(wheel);
    CHECK_NEAR(eq->getParameter(k + E::Range), .5, .001);
    const float boost = eq->getParameter(k + E::Gain);
    auto context = mouseAt(468, 211);
    context.right = true;
    rig.ctx.showChoices = [](const auto&, const auto&, auto pick) { pick(2); };
    window.dispatchMouseDown(context);
    window.dispatchMouseUp(context);
    CHECK_NEAR(eq->getParameter(k + E::Gain), -boost, .001);
    CHECK_NEAR(eq->getParameter(k + E::Range), -.5, .001);
    eq->setParameter(k + E::Gain, boost);
    eq->setParameter(E::Gain, 3.5f);
    eq->setParameter(E::Stride + E::Gain, -5);
    eq->setParameter(2 * E::Stride + E::Gain, 2.5f);
    draw();
    const auto preview = juce::SystemStats::getEnvironmentVariable("SONORA_EQ_PREVIEW", "");
    if (preview.isNotEmpty()) REQUIRE(image.getFile().copyFileTo(juce::File(preview)));
    auto icon = mouseAt(620, 25);
    window.dispatchMouseDown(icon);
    window.dispatchMouseUp(icon);
    CHECK_NEAR(eq->getParameter(k + E::Shape), E::LowCut, .01);
    draw();
    window.dispatchMouseWheel(wheel);
    CHECK_NEAR(eq->getParameter(E::Slope + 3), 1, .01);
    eq->setParameter(k + E::Shape, E::Bell);
    draw();
    rig.ctx.showChoices = [](const auto&, const auto&, auto pick) { pick(5); };
    window.dispatchMouseDown(context);
    window.dispatchMouseUp(context);
    CHECK_NEAR(eq->getParameter(k + E::Channel), 1, .001);
    CHECK_NEAR(eq->getParameter(k + E::Stride + E::Channel), 2, .001);
    CHECK_NEAR(eq->getParameter(k + E::Stride + E::Range), -.5, .001);
    draw();
    window.dispatchMouseDown(mouseAt(180, 552));
    window.dispatchMouseUp(mouseAt(180, 552));
    draw();
    window.dispatchMouseDown(event);
    window.dispatchMouseUp(event);
    CHECK(eq->getParameter(k + E::Stride) > .5f);
    CHECK(eq->getParameter(k) > .5f); // double-clicking an existing point never removes it
    draw();
    auto typed = mouseAt(300, 587);
    typed.clicks = 2;
    window.dispatchMouseDown(typed);
    window.dispatchMouseUp(typed);
    REQUIRE(rig.ctx.valueEntry.active());
    rig.ctx.valueEntry.edit.text = "1.75 kHz";
    ui::commitValueEntry(rig.ctx);
    CHECK_NEAR(eq->getParameter(k + E::Frequency), 1750, .01);
    CHECK(! rig.ctx.mastering);
    bool gone = false;
    window.onGone = [&] { gone = true; };
    rig.song.tracks[0].devices.pop_back();
    window.setKey({key->trackId, key->deviceId + 1000, -1, -1});
    window.sync();
    CHECK(gone);
}

TEST_CASE("mix check: report requires explicit acceptance, appends an editable Utility and survives history changes")
{
    BarRig rig;
    engine::SampleCache cache;
    auto graph = engine::buildGraph(rig.song, {}, cache);
    graph.graph->prepare(48000, 512);
    rig.ctx.graph = graph.graph.get();
    rig.ctx.controls = graph.graph->controls;
    rig.ctx.masterVersion = [&] { return rig.history.version(); };
    const auto count = rig.song.tracks.front().devices.size();
    int scans = 0;
    rig.ctx.scanMaster = [&](const engine::MasterScanRequest& request, auto done) {
        CHECK(request.mixCheck && ! request.match && ! request.assisted);
        ++scans;
        engine::MasterScanResult report;
        report.mix.tracks.resize((size_t) rig.ctx.numControlTracks() - 1);
        auto& track = report.mix.tracks[0];
        track.id = rig.song.tracks[0].id;
        track.lufs = -9;
        track.peak = .5f;
        track.trim = -2;
        report.mix.main = track;
        done(report);
    };
    rig.ctx.applyMixAdjustments = [&](const auto& batch) {
        REQUIRE(batch.size() == 1);
        CHECK(batch.front().track == 0 && ! batch.front().duck);
        CHECK_NEAR(batch.front().db, -1.9, .001);
        rig.ctx.applyEdit(engine::applyMixAdjustments(rig.song, batch));
    };
    rig.ctx.toggleMastering();
    juce::TemporaryFile image(".png");
    const auto draw = [&] {
        REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, image.getFile().getFullPathName().toStdString()));
    };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    click(84, 60);
    CHECK(scans == 0);
    click(1350, 60);
    CHECK(scans == 1);
    CHECK(! rig.history.canUndo());
    rig.history.markExternalChange();
    rig.ctx.controls.reset();
    draw();
    click(1359, 341); // Skip
    CHECK(rig.song.tracks.front().devices.size() == count);
    click(1359, 341); // Restore
    click(1241, 341); // +0.1 dB
    click(1270, 341);
    REQUIRE(rig.song.tracks.front().devices.size() == count + 1);
    click(1270, 341);
    REQUIRE(rig.song.tracks.front().devices.size() == count + 1);
    juce::TemporaryFile file(".als");
    REQUIRE(io::saveAls(rig.song, file.getFile()).ok);
    auto loaded = io::loadAls(file.getFile());
    REQUIRE(loaded && loaded.song->tracks.front().devices.size() == count + 1);
    const auto& trim = loaded.song->tracks.front().devices.back();
    CHECK(trim.type == "StereoGain");
    CHECK(trim.displayName == "Mix Check • Trim");
    CHECK(engine::mixUtility(trim));
    click(1350, 60); // rescan should keep the prior trim visible
    click(1270, 341);
    CHECK(scans == 2);
    CHECK(rig.song.tracks.front().devices.size() == count + 1);
    rig.ctx.askChoice = [](const auto&, const auto&, auto, int, int, auto done) { done(1); };
    click(1180, 60);
    CHECK(rig.song.tracks.front().devices.size() == count);
    rig.changeDevices([&] { REQUIRE(rig.history.undo(rig.song)); });
    CHECK(rig.song.tracks.front().devices.size() == count + 1);
    rig.changeDevices([&] { REQUIRE(rig.history.undo(rig.song)); });
    CHECK(rig.song.tracks.front().devices.size() == count);
}

TEST_CASE("mastering: Main opens the actual processor face and preserves it between pages")
{
    BarRig rig;
    engine::SampleCache cache;
    auto graph = engine::buildGraph(rig.song, {}, cache);
    const auto update = [&] {
        rig.ctx.song = nullptr;
        rig.root->layout();
        graph = engine::buildGraph(rig.song, {}, cache);
        graph.graph->prepare(48000, 512);
        rig.ctx.song = &rig.song;
        rig.ctx.graph = graph.graph.get();
        rig.ctx.controls = graph.graph->controls;
        rig.root->layout();
    };
    update();
    rig.ctx.addMasterDevice = [&](int track, int range, float gain) {
        REQUIRE(range == -3);
        rig.history.perform(rig.song, engine::masteringEdit(rig.song, track, range, gain));
        update();
    };
    rig.ctx.toggleMastering();
    juce::TemporaryFile png(".png");
    const auto draw = [&] { REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, png.getFile().getFullPathName().toStdString())); };
    auto* screen = findWidget<ui::MasteringView>(*rig.root);
    REQUIRE(screen);
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    CHECK(! rig.history.canUndo());
    click(934, 563);
    REQUIRE(rig.song.main.devices.size() == 1);
    REQUIRE(rig.song.main.devices.front().type == "SonoraMaster");
    auto* face = findWidget<ui::SonoraMasterFace>(*screen);
    REQUIRE(face && face->visible && face->layoutMode() == ui::ProFace::Layout::Full);
    CHECK(&face->device() == graph.graph->nodes.back().processorForModelDevice.front());
    face->choose(devices::SonoraMaster::Img);
    click(788, 809);
    rig.transport.beginBlock();
    CHECK(rig.ctx.masterCue > 0);
    CHECK_NEAR(rig.transport.positionBeats(), rig.ctx.masterCue, .001);
    click(85, 778);
    rig.transport.beginBlock();
    CHECK(rig.transport.isPlaying());
    click(80, 60);
    CHECK(! face->visible);
    click(233, 60);
    CHECK(face->visible && face->module() == devices::SonoraMaster::Img);
    rig.history.undo(rig.song);
    update();
    draw();
    CHECK(screen->children().empty());
    rig.root.reset();
}

TEST_CASE("mix check: passage cues and applies one local lift only on request")
{
    BarRig rig;
    engine::SampleCache cache;
    auto graph = engine::buildGraph(rig.song, {}, cache);
    graph.graph->prepare(48000, 512);
    rig.ctx.graph = graph.graph.get();
    rig.ctx.controls = graph.graph->controls;
    auto& source = rig.song.tracks[0];
    const auto count = source.devices.size();
    int edits = 0;
    rig.ctx.applyMixAdjustments = [&](const auto& batch) {
        ++edits;
        REQUIRE(batch.size() == 1);
        const auto& a = batch.front();
        CHECK(a.track == 0 && a.id == source.id);
        CHECK_NEAR(a.db, 1.4, .001);
        CHECK_NEAR(a.start, 64, .001);
        CHECK_NEAR(a.end, 128, .001);
        rig.ctx.applyEdit(engine::applyMixAdjustments(rig.song, batch));
    };
    rig.ctx.toggleMastering();
    engine::MasterScanResult report;
    report.mix.tracks.resize((size_t) rig.ctx.numControlTracks() - 1);
    report.mix.tracks[0].id = source.id;
    report.mix.sections.resize(2);
    report.mix.loud = 0;
    report.mix.quiet = 1;
    report.mix.sections.front().lufs = -14;
    auto& part = report.mix.sections.back();
    part.beat = 64;
    part.end = 128;
    part.lufs = -29;
    part.channels.push_back({0, -32, -13, 1.4f});
    findWidget<ui::MasteringView>(*rig.root)->showMixCheck(report);
    juce::TemporaryFile png(".png");
    const auto draw = [&] { REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, png.getFile().getFullPathName().toStdString())); };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    draw();
    click(360, 150);
    rig.transport.beginBlock();
    CHECK_NEAR(rig.transport.positionBeats(), 64, .001);
    CHECK(edits == 0);
    click(1360, 431);
    click(1360, 431);
    CHECK(edits == 1);
    CHECK(source.devices.size() == count + 1);
    rig.changeDevices([&] { REQUIRE(rig.history.undo(rig.song)); });
    draw();
    CHECK(source.devices.size() == count);
    click(1360, 431);
    CHECK(edits == 2);
    rig.root.reset();
}

TEST_CASE("mix check: sub review offers local cuts with editable amounts and one batch undo")
{
    BarRig rig;
    auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
    REQUIRE(loaded);
    rig.changeDevices([&] { rig.song = *loaded.song; });
    engine::SampleCache cache;
    auto graph = engine::buildGraph(rig.song, {}, cache);
    graph.graph->prepare(48000, 512);
    rig.ctx.graph = graph.graph.get();
    rig.ctx.controls = graph.graph->controls;
    rig.ctx.toggleMastering();
    engine::MasterScanResult report;
    report.mix.tracks.resize((size_t) rig.ctx.numControlTracks() - 1);
    for (int i = 0; i < 2; ++i) report.mix.tracks[(size_t) i].id = rig.song.tracks[(size_t) i].id;
    report.mix.sections.resize(1);
    report.mix.heavy = report.mix.loud = report.mix.quiet = 0;
    auto& part = report.mix.sections.front();
    part.end = 64;
    part.lufs = -14;
    part.subVsMid = 13.8f;
    part.channels.push_back({0, -21, -9, 0, .3f, -1.2f});
    part.channels.push_back({1, -23, -7, 0, .7f, -2.f});
    int edits = 0;
    rig.ctx.applyMixAdjustments = [&](const auto& batch) {
        REQUIRE(batch.size() == 2);
        CHECK_NEAR(batch[0].db, -1.2f, .001);
        CHECK_NEAR(batch[1].db, -1.5f, .001);
        rig.ctx.applyEdit(engine::applyMixAdjustments(rig.song, batch));
        ++edits;
    };
    findWidget<ui::MasteringView>(*rig.root)->showMixCheck(report);
    juce::TemporaryFile png(".png");
    const auto draw = [&] { REQUIRE(gfx::renderToPng(*rig.root, 1440, 900, 1, png.getFile().getFullPathName().toStdString())); };
    const auto click = [&](float x, float y) {
        rig.root->dispatchMouseDown(mouseAt(x, y));
        rig.root->dispatchMouseUp(mouseAt(x, y));
        draw();
    };
    const auto size = rig.song.tracks[0].devices.size();
    draw();
    click(1250, 341);
    click(1230, 430);
    REQUIRE(rig.ctx.valueEntry.active());
    rig.ctx.valueEntry.edit.insert("-1.5");
    ui::commitValueEntry(rig.ctx);
    draw();
    CHECK(edits == 0);
    click(1320, 334);
    click(1320, 334);
    REQUIRE(edits == 1);
    CHECK(rig.song.tracks[0].devices.size() == size + 1);
    CHECK(rig.song.tracks[1].devices.back().displayName == "Mix Check • Cut at bar 1");
    rig.changeDevices([&] { REQUIRE(rig.history.undo(rig.song)); });
    CHECK(rig.song.tracks[0].devices.size() == size);
    CHECK(rig.song.tracks[1].devices.empty());
    rig.root.reset();
}

TEST_CASE("mix check: saved automation shows its amount away from the passage and plays from full gain")
{
    BarRig rig;
    auto& track = rig.song.tracks[0];
    const int slot = (int) track.devices.size();
    rig.history.perform(rig.song, engine::mixSectionGain(rig.song, 0, track.id, 2.7f, 448, 512));
    juce::TemporaryFile file(".als");
    REQUIRE(io::saveAls(rig.song, file.getFile()).ok);
    auto loaded = io::loadAls(file.getFile());
    REQUIRE(loaded);
    rig.song = *loaded.song;
    engine::SampleCache cache;
    auto graph = engine::buildGraph(rig.song, {}, cache);
    graph.graph->prepare(48000, 512);
    rig.ctx.graph = graph.graph.get();
    rig.ctx.controls = graph.graph->controls;
    const auto saved = ui::mixGain(rig.ctx, 0, slot);
    REQUIRE(saved.online && saved.envelope);
    CHECK_NEAR(saved.current, 1.f, .0001);
    CHECK_NEAR(saved.target, std::pow(10., .135), .0001);
    CHECK(saved.scope() == "Bars 113–128");
    CHECK(saved.action() == "Play bar 114");
    saved.audition(rig.ctx, 0);
    rig.transport.beginBlock();
    CHECK(rig.transport.isPlaying());
    CHECK_NEAR(rig.transport.positionBeats(), 452., .001);
    engine::setAutomationOverridden((*rig.ctx.controls)[0], saved.key, true);
    CHECK(ui::mixGain(rig.ctx, 0, slot).action() == "Re-enable");
    graph.graph->nodes[0].processorForModelDevice[(size_t) slot]->setBypassed(true);
    CHECK(ui::mixGain(rig.ctx, 0, slot).status() == "Bypassed");
    rig.root.reset();
}
