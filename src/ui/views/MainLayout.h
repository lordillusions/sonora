#pragma once
// The whole main window, Live 12 layout:
//
//   +---------------------------------------------------------------+
//   | TopBar (control bar)                                          |
//   +-----------+---------------------------------------------------+
//   | Browser   | SessionView  or  ArrangementView  (Tab toggles)   |
//   |           |                                                   |
//   +-----------+---------------------------------------------------+
//   | DetailView (device chain of selected track)                   |
//   +---------------------------------------------------------------+
//   | StatusBar                                                     |
//   +---------------------------------------------------------------+
//
// Global shortcuts live in keyPressed() (see docs/UI_GUIDE.md "Shortcuts").

#include "ui/RootWidget.h"

namespace sonora::ui
{

class TopBar;
class BrowserPanel;
class SessionView;
class ArrangementView;
class DetailView;
class StatusBar;
class PreferencesPanel;
class ExportPanel;
class Splitter;
class IconButton;
class SamplerZoneEditor;

class MainLayout : public RootWidget
{
public:
    explicit MainLayout(UiContext& ctx);
    ~MainLayout() override;

    // DEV-15c: the keyboard focus is in the Device View (its Devices tab), so Cmd+G groups devices instead of tracks.
    bool deviceChainFocused();
    void layout() override;
    void paint(SkCanvas& c, const Theme& t) override;
    void paintOverChildren(SkCanvas& c, const Theme& t) override;
    void paintControlOverlays(SkCanvas&, const Theme&);
    bool keyPressed(const KeyEvent& k) override;
    bool interceptKey(const KeyEvent& k) override;
    void tick() override;

private:
    bool compactDevices();
    bool hasResynthEditor();
    bool lastCompact_ = true;
    bool lastResynth_ = false;
    TopBar* top_;
    IconButton* sessionButton_;
    IconButton* arrangementButton_;
    BrowserPanel* browser_;
    SessionView* session_;
    class DjView* dj_;
    class MasteringView* mastering_;
    ArrangementView* arrangement_;
    DetailView* detail_;
    SamplerZoneEditor* zones_ = nullptr; // DEV-14b: a Sampler's zone editor, above the device view while its Zone tab is open
    int lastZoneDevice_ = -1;
    StatusBar* status_;
    Splitter* browserSplit_ = nullptr;
    Splitter* detailSplit_ = nullptr;
    PreferencesPanel* prefs_;
    ExportPanel* export_;
    class CollabPanel* collab_ = nullptr;
    class CpuPanel* cpu_ = nullptr; // UI-82
    class MissingMediaPanel* missing_ = nullptr; // LIB-6
    class CollabVideoTiles* video_ = nullptr; // COL-8
    size_t lastVideoTiles_ = 0;
    bool lastShowVideo_ = true;
    bool lastExport_ = false, lastCollab_ = false, lastCpu_ = false, lastMissing_ = false;
    Rect mainBounds_;
    bool lastPrefs_ = false;
    DetailTab lastTab_ = DetailTab::Devices;
    MainView lastView_ = MainView::Arrangement;
    bool lastBrowser_ = true, lastDetail_ = true;
    const model::Song* inputSong_ = nullptr;
    const model::Song* padSong_ = nullptr; // retained through temporary nulls during device edits
};

} // namespace sonora::ui
