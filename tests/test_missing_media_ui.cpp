// LIB-6 Missing Media Files view: the status bar's alert opens it; Go, a candidate, the hot-swap button and the close
// button answer through UiContext. Driven through RootWidget input (dispatchMouseDown), not by calling handlers.
#include "TestFramework.h"

#include "gfx/SkiaCanvasComponent.h"
#include "io/als/AlsReader.h"
#include "ui/UiContext.h"
#include "ui/views/MainLayout.h"
#include "ui/views/MissingMediaPanel.h"
#include "ui/views/StatusBar.h"

#include <juce_core/juce_core.h>

using namespace sonora;

namespace
{
template <typename T>
T* findWidget(ui::Widget& w)
{
    if (auto* found = dynamic_cast<T*>(&w)) return found;
    for (auto& child : w.children()) if (auto* found = findWidget<T>(*child)) return found;
    return nullptr;
}

struct Rig
{
    std::unique_ptr<model::Song> song;
    ui::UiContext ctx;
    std::unique_ptr<ui::MainLayout> root;
    int searches = 0, folderRequests = 0;
    std::vector<std::pair<int, int>> chosen;
    std::vector<int> located;
    Rig()
    {
        auto loaded = io::loadAls(juce::File(SONORA_TEST_FIXTURES).getChildFile("recording_set.xml"));
        REQUIRE(loaded);
        song = std::move(loaded.song);
        ctx.song = song.get();
        auto& v = ctx.missingMedia;
        v.referenced = 5;
        v.missing = 2;
        ui::UiContext::MissingMediaView::Row kick;
        kick.name = "Kick.wav";
        kick.expectedPath = "/Old/Drums/Kick.wav";
        kick.candidates = {{"/A/Kick.wav", true, true, false}, {"/B/Kick.wav", false, false, false}};
        kick.uses = {"Drums > Kick"};
        ui::UiContext::MissingMediaView::Row pad;
        pad.name = "Pad.wav";
        pad.expectedPath = "/Old/Pad.wav";
        v.rows = {kick, pad};
        ctx.missingMediaSearch = [this] { ++searches; };
        ctx.missingMediaSetFolder = [this] { ++folderRequests; };
        ctx.missingMediaChoose = [this](int row, int candidate) { chosen.emplace_back(row, candidate); };
        ctx.missingMediaLocate = [this](int row) { located.push_back(row); };
        root = std::make_unique<ui::MainLayout>(ctx);
        root->setBounds({0, 0, 1300, 800});
        root->layout();
    }
    void render()
    {
        const auto path = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_missing_media_ui.png");
        REQUIRE(gfx::renderToPng(*root, 1300, 800, 1, path.getFullPathName().toStdString()));
    }
    void click(ui::Widget& w, ui::Rect r)
    {
        const auto origin = w.boundsInRoot();
        ui::MouseEvent e; e.x = origin.x + r.centreX(); e.y = origin.y + r.centreY();
        root->dispatchMouseDown(e); root->dispatchMouseUp(e);
    }
};
} // namespace

TEST_CASE("missing media view: the status bar alert opens it; Go, candidates, hot-swap and close reach the app")
{
    Rig rig;
    auto* panel = findWidget<ui::MissingMediaPanel>(*rig.root);
    auto* status = findWidget<ui::StatusBar>(*rig.root);
    REQUIRE(panel != nullptr);
    REQUIRE(status != nullptr);
    CHECK(! panel->visible);
    rig.render();
    // The alert fills the message field: a click there opens the view, docked at the right.
    rig.click(*status, {40, 0, 200, status->height()});
    CHECK(rig.ctx.missingMediaOpen);
    rig.root->tickTree();
    CHECK(panel->visible);
    CHECK(std::abs(panel->width() - ui::MissingMediaPanel::kWidth) < 0.5f);
    CHECK(panel->boundsInRoot().right() > 1200);
    rig.render();

    rig.click(*panel, panel->goBounds());
    CHECK(rig.searches == 1);
    rig.click(*panel, panel->hotSwapBounds(1));
    CHECK(rig.located == std::vector<int>{1});
    // Unfold the kick: its candidates are listed; a click uses one.
    rig.click(*panel, panel->disclosureBounds(0));
    rig.render();
    REQUIRE(! panel->candidateBounds(0, 1).isEmpty());
    rig.click(*panel, panel->candidateBounds(0, 1));
    REQUIRE(rig.chosen.size() == 1);
    CHECK(rig.chosen[0] == std::make_pair(0, 1));

    // Nothing missing any more: no alert.
    rig.ctx.missingMedia.missing = 0;
    rig.ctx.missingMediaOpen = false;
    rig.root->tickTree();
    rig.render();
    rig.click(*status, {40, 0, 200, status->height()});
    CHECK(! rig.ctx.missingMediaOpen);
    // The close button.
    rig.ctx.missingMediaOpen = true;
    rig.root->tickTree();
    rig.render();
    rig.click(*panel, {2, 2, 20, 20});
    CHECK(! rig.ctx.missingMediaOpen);
}
