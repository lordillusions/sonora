// Owner requests of 2026-12-15 through real key events on the whole window:
// UI-116 Tab switches Session / Arrangement whatever has keyboard focus; UI-117 "0" activates / deactivates every selected
// clip as one undo step; UI-115 a selected MIDI clip opens in the note editor showing all of it, not a zoom saved with it.
#include "TestFramework.h"
#include "gfx/SkiaCanvasComponent.h"
#include "io/als/AlsReader.h"
#include "ui/TrackMenu.h"
#include "ui/views/ArrangementView.h"
#include "ui/views/BrowserPanel.h"
#include "ui/views/MainLayout.h"
#include "ui/views/PianoRoll.h"

#if ! defined(_MSC_VER)
 #include <cxxabi.h>
#endif
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <typeinfo>

using namespace sonora;

namespace
{
struct Rig
{
    model::Song song;
    model::EditHistory history;
    ui::UiContext ctx;
    std::unique_ptr<ui::MainLayout> root;
    juce::TemporaryFile png{".png"};
    Rig()
    {
        auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("two_tracks.xml"));
        song = *loaded.song;
        auto& a = song.tracks[0].arrangementClips;
        a.resize(1);
        // Track 0: three MIDI clips of 2 bars (beats 0, 8, 16); track 1: one at beat 8.
        auto shape = [](model::Clip& c, double start, std::vector<model::MidiNote> notes) {
            c.currentStart = c.time = start; c.currentEnd = start + 8; c.loop = {0, 8, 0, false};
            c.notes = std::move(notes); c.disabled = false; model::assignNoteKeys(c.notes);
        };
        shape(a[0], 0, {{0.0, 1.0, 40, 100.0f}, {6.0, 1.0, 76, 100.0f}});
        a.push_back(a[0]); a[1].uid = a[0].uid + 1; shape(a[1], 8, {{1.0, 1.0, 60, 100.0f}});
        a.push_back(a[0]); a[2].uid = a[0].uid + 2; shape(a[2], 16, {{1.0, 1.0, 60, 100.0f}});
        song.tracks[1].arrangementClips = {a[0]};
        song.tracks[1].arrangementClips[0].uid = a[0].uid + 10;
        shape(song.tracks[1].arrangementClips[0], 8, {{2.0, 1.0, 67, 90.0f}});
        ctx.song = &song;
        ctx.ioVisible = false;
        ctx.browserVisible = true;
        ctx.detailVisible = true;
        ctx.detailTab = ui::DetailTab::Clip;
        ctx.mainView = ui::MainView::Arrangement;
        ctx.applyEdit = [this](model::EditCommand c) { history.perform(song, std::move(c)); };
        ctx.undo = [this] { history.undo(song); };
        root = std::make_unique<ui::MainLayout>(ctx);
        root->setBounds({0, 0, 1400, 860});
        root->layout();
        render();
    }
    void render() { REQUIRE(gfx::renderToPng(*root, 1400, 860, 1, png.getFile().getFullPathName().toStdString())); }
    // As the window sends physical keys (SkiaCanvasComponent::keyPressed).
    void key(uint32_t ch, int code = 0, bool cmd = false)
    {
        ui::KeyEvent k; k.textChar = ch; k.keyCode = code != 0 ? code : (int) ch; k.cmd = cmd;
        root->dispatchUserKey(k);
    }
    const model::Clip& clip(int track, size_t i) const { return song.tracks[(size_t) track].arrangementClips[i]; }
};

template <typename T>
T* findWidget(ui::Widget& w)
{
    if (auto* hit = dynamic_cast<T*>(&w)) return hit;
    for (auto& child : w.children()) if (auto* hit = findWidget<T>(*child)) return hit;
    return nullptr;
}

std::string typeName(const ui::Widget& w)
{
#if defined(_MSC_VER)
    return typeid(w).name(); // MSVC names are already readable ("class sonora::ui::...")
#else
    int status = 0;
    std::unique_ptr<char, void (*)(void*)> name(abi::__cxa_demangle(typeid(w).name(), nullptr, nullptr, &status), std::free);
    return status == 0 && name ? name.get() : typeid(w).name();
#endif
}

// Child-index paths of every visible widget, so a widget can be found again after a key rebuilt parts of the tree.
void collectPaths(const ui::Widget& w, std::vector<int>& path, std::vector<std::vector<int>>& out)
{
    if (! w.visible) return;
    out.push_back(path);
    for (size_t i = 0; i < w.children().size(); ++i)
    {
        path.push_back((int) i);
        collectPaths(*w.children()[i], path, out);
        path.pop_back();
    }
}
ui::Widget* resolve(ui::Widget& root, const std::vector<int>& path)
{
    ui::Widget* w = &root;
    for (int i : path)
    {
        if ((size_t) i >= w->children().size()) return nullptr;
        w = w->children()[(size_t) i].get();
    }
    return w->visible ? w : nullptr;
}
} // namespace

TEST_CASE("UI-116: Tab switches Session / Arrangement whichever widget has keyboard focus")
{
    Rig rig;
    std::set<std::string> failures;
    int tried = 0;
    for (const auto startView : {ui::MainView::Arrangement, ui::MainView::Session})
        for (const auto tab : {ui::DetailTab::Clip, ui::DetailTab::Devices})
        {
            rig.ctx.mainView = startView;
            rig.ctx.detailTab = tab;
            rig.ctx.selectedTrack = rig.ctx.selectedClipTrack = 0;
            rig.ctx.selectedClipUid = rig.clip(0, 0).uid;
            rig.root->layout();
            rig.render();
            std::vector<std::vector<int>> paths;
            std::vector<int> path;
            collectPaths(*rig.root, path, paths);
            for (const auto& p : paths)
            {
                auto* w = resolve(*rig.root, p);
                if (w == nullptr) continue;
                const auto name = typeName(*w);
                rig.root->setKeyboardFocus(w);
                const auto before = rig.ctx.mainView;
                rig.key(0, juce::KeyPress::tabKey);
                ++tried;
                if (rig.ctx.mainView == before) failures.insert(name);
                rig.ctx.mainView = startView;
                rig.ctx.detailTab = tab;
                rig.root->layout();
            }
        }
    for (const auto& name : failures) std::printf("  Tab swallowed with focus on %s\n", name.c_str());
    CHECK(tried > 50);
    CHECK(failures.empty());

    // Typing in the browser search (Cmd+F, then letters): Tab still switches, and the field stops taking letters.
    rig.ctx.mainView = ui::MainView::Arrangement;
    rig.root->setKeyboardFocus(nullptr);
    rig.root->layout();
    rig.render();
    auto* browser = findWidget<ui::BrowserPanel>(*rig.root);
    REQUIRE(browser);
    rig.key('f', 'F', true);
    rig.root->setKeyboardFocus(browser);
    rig.key('k');
    REQUIRE(browser->wantsTextInput());
    rig.key(0, juce::KeyPress::tabKey);
    CHECK(rig.ctx.mainView == ui::MainView::Session);
    CHECK(! browser->wantsTextInput());
    rig.key(0, juce::KeyPress::tabKey);
    CHECK(rig.ctx.mainView == ui::MainView::Arrangement);
    // Shift+Tab keeps its own meaning (Clip / Device View).
    const auto detail = rig.ctx.detailTab;
    ui::KeyEvent shiftTab; shiftTab.keyCode = juce::KeyPress::tabKey; shiftTab.shift = true;
    rig.root->dispatchUserKey(shiftTab);
    CHECK(rig.ctx.mainView == ui::MainView::Arrangement);
    CHECK(rig.ctx.detailTab != detail);
}

TEST_CASE("UI-117: 0 activates / deactivates every clip of a multi-clip selection as one undo step")
{
    Rig rig;
    // Shift-clicked clips (or a dragged range) are the Arrangement time selection over their tracks.
    rig.ctx.selectedTrack = rig.ctx.selectedClipTrack = 0;
    rig.ctx.selectedClipUid = rig.clip(0, 1).uid;
    rig.ctx.arrangementSelection = {true, 0.0, 16.0, 0, 1};
    auto* arrangement = findWidget<ui::ArrangementView>(*rig.root);
    REQUIRE(arrangement);
    rig.root->setKeyboardFocus(arrangement); // clicking clips focuses the Arrangement
    const auto picked = ui::selectedClipLocations(rig.ctx);
    CHECK(picked.size() == 3); // track 0 clips at 0 and 8, track 1 clip at 8; the clip at 16 only touches the range
    rig.key('0');
    CHECK(rig.clip(0, 0).disabled);
    CHECK(rig.clip(0, 1).disabled);
    CHECK(rig.clip(1, 0).disabled);
    CHECK(! rig.clip(0, 2).disabled);
    CHECK(rig.history.undoLabel() == "Activate/Deactivate Clips");
    rig.key('0'); // all off: all on again
    CHECK(! rig.clip(0, 0).disabled);
    CHECK(! rig.clip(1, 0).disabled);
    // Mixed: one plays, so all go off; one undo restores the mix.
    rig.ctx.applyEdit(model::modifyClip(rig.song, model::ClipLocation::arrangement(0, rig.clip(0, 0).uid), [&] {
        auto c = rig.clip(0, 0); c.disabled = true; return c;
    }(), "x"));
    rig.key('0');
    CHECK(rig.clip(0, 0).disabled); CHECK(rig.clip(0, 1).disabled); CHECK(rig.clip(1, 0).disabled);
    rig.ctx.undo();
    CHECK(rig.clip(0, 0).disabled); CHECK(! rig.clip(0, 1).disabled); CHECK(! rig.clip(1, 0).disabled);
    // The clip's right-click menu acts on the whole selection too.
    const auto actions = ui::clipContextActions(rig.ctx, model::ClipLocation::arrangement(0, rig.clip(0, 1).uid));
    const auto found = std::find_if(actions.begin(), actions.end(), [](const auto& a) { return a.label == "Deactivate Clips"; });
    REQUIRE(found != actions.end());
    found->run();
    CHECK(rig.clip(0, 0).disabled); CHECK(rig.clip(0, 1).disabled); CHECK(rig.clip(1, 0).disabled);
    // A single selected clip without a time selection: only that clip.
    rig.ctx.arrangementSelection = {};
    rig.ctx.selectedClipUid = rig.clip(0, 2).uid;
    rig.key('0');
    CHECK(rig.clip(0, 2).disabled);
    CHECK(rig.history.undoLabel() == "Activate/Deactivate Clip");
}

TEST_CASE("UI-117: every clip of a multi-clip selection is framed white, on each selected track")
{
    Rig rig;
    rig.ctx.selectedTrack = rig.ctx.selectedClipTrack = 0;
    rig.ctx.selectedClipUid = rig.clip(0, 1).uid; // the last Shift-clicked clip
    rig.ctx.arrangementSelection = {true, 0.0, 16.0, 0, 1};
    auto* arrangement = findWidget<ui::ArrangementView>(*rig.root);
    REQUIRE(arrangement);
    rig.ctx.scrollBeats = 0; rig.ctx.pixelsPerBeat = 12;
    rig.root->layout();
    rig.render();
    const auto image = juce::ImageFileFormat::loadFrom(rig.png.getFile());
    REQUIRE(image.isValid());
    const auto origin = arrangement->boundsInRoot();
    // The middle of a clip's top frame edge (2 px wide and white when selected, centred on the edge); clips are 8 beats.
    const auto topEdge = [&](int track, double beat) {
        for (const auto& lane : arrangement->lanes())
            if (lane.controlIndex == track && lane.takeLaneId < 0)
                return image.getPixelAt((int) (origin.x + (float) ((beat + 4.0 - rig.ctx.scrollBeats) * rig.ctx.pixelsPerBeat)), (int) (origin.y + lane.y + 1.5f));
        return juce::Colour();
    };
    const auto white = [](juce::Colour c) { return c.getRed() > 235 && c.getGreen() > 235 && c.getBlue() > 235; };
    CHECK(white(topEdge(0, 0.0)));   // Shift-clicked first
    CHECK(white(topEdge(0, 8.0)));   // the last one clicked
    CHECK(white(topEdge(1, 8.0)));   // the other selected track's clip
    CHECK(! white(topEdge(0, 16.0))); // outside the selection
    rig.ctx.arrangementSelection = {};
    rig.render();
    const auto plain = juce::ImageFileFormat::loadFrom(rig.png.getFile());
    const auto at = [&](int track, double beat) {
        for (const auto& lane : arrangement->lanes())
            if (lane.controlIndex == track && lane.takeLaneId < 0)
                return plain.getPixelAt((int) (origin.x + (float) ((beat + 4.0 - rig.ctx.scrollBeats) * rig.ctx.pixelsPerBeat)), (int) (origin.y + lane.y + 1.5f));
        return juce::Colour();
    };
    CHECK(white(at(0, 8.0)));    // a plain click: only the clicked clip
    CHECK(! white(at(0, 0.0)));
    CHECK(! white(at(1, 8.0)));
}

TEST_CASE("UI-115: selecting a MIDI clip shows all of it in the note editor, also when the set saved a zoomed view")
{
    Rig rig;
    auto& c = rig.song.tracks[0].arrangementClips[0];
    // The reference saved a view of beats 2..3 only with this clip.
    c.sourceXml = std::make_shared<const std::string>(
        "<MidiClip Id=\"0\" Time=\"0\"><ScrollerTimePreserver><LeftTime Value=\"2\" /><RightTime Value=\"3\" />"
        "</ScrollerTimePreserver></MidiClip>");
    CHECK(model::savedEditorRange(c, true, rig.song.tempo).has_value());
    rig.ctx.detailTab = ui::DetailTab::Clip;
    rig.ctx.selectedTrack = rig.ctx.selectedClipTrack = 0;
    rig.ctx.selectedClipUid = rig.clip(0, 1).uid;
    rig.root->layout();
    rig.render();
    rig.ctx.selectedClipUid = c.uid; // another clip selected: the editor fits it
    rig.render();
    ui::PianoRoll* roll = nullptr;
    std::function<void(ui::Widget&)> find = [&](ui::Widget& w) {
        if (auto* r = dynamic_cast<ui::PianoRoll*>(&w)) roll = r;
        for (auto& child : w.children()) find(*child);
    };
    find(*rig.root);
    REQUIRE(roll);
    const float width = roll->noteAreaBounds().w;
    CHECK_NEAR(roll->view.scrollBeats, 0.0, 1e-9);
    CHECK_NEAR(roll->view.pixelsPerBeat, (width - 1) / 8.0, 1e-3); // the whole 2-bar clip
    // Its notes (pitches 40 and 76) are both on screen when they fit the rows.
    const double rows = std::floor(roll->noteAreaBounds().h / roll->view.rowHeight);
    if (rows >= 39)
    {
        CHECK(roll->view.topPitch >= 76);
        CHECK(roll->view.topPitch - rows < 40);
    }
    else
        CHECK(roll->view.topPitch >= 76); // starts from the highest note
}

TEST_CASE("UI-120: the status bar describes the selected clip: bars, start, end, length, seconds, loop, contents")
{
    model::Clip clip;
    clip.name = "Bass"; clip.currentStart = 176; clip.currentEnd = 191; // bar 45 to beat 4 of bar 48 in 4/4
    clip.loop = {0, 8, 0, true};
    clip.notes = {{0.0, 1.0, 40, 100.0f}, {1.0, 1.0, 41, 100.0f}};
    const auto text = ui::clipStatusText(clip, true, 4, 4, 120.0);
    CHECK(text == "Bass   Bars 45-48   Start 45.1.1   End 48.4.1   Length 3.3.0 (7.5 s)   Loop 1.1.1-3.1.1   2 notes");
    CHECK(ui::clipStatusText(clip, true, 4, 4, 120.0, true) == "Start 45.1.1   End 48.4.1   Length 3.3.0");
    // A Session clip has no place on the timeline; an audio clip names its sample.
    model::Clip audio;
    audio.kind = model::Clip::Kind::Audio; audio.currentStart = 0; audio.currentEnd = 4; audio.loop.enabled = false;
    audio.sample.absolutePath = "/Samples/Kick 01.wav"; audio.sampleRate = 44100; audio.warped = true; audio.disabled = true;
    CHECK(ui::clipStatusText(audio, false, 4, 4, 120.0) == "Audio clip (deactivated)   Length 1.0.0 (2.0 s)   Kick 01.wav   44.1 kHz   Warp on");
}
