#include "app/MainWindow.h"
#include "engine/DjMixer.h"
#include "control/ProductionEdits.h"
#include "util/Log.h"
#include "ui/TrackMenu.h"
#include "ui/ClipAutomation.h"
#include "ui/Locators.h"
#include "app/WindowChrome.h"
#include "app/AboutWindow.h"
#include "gfx/Brand.h"

#include "ui/GridMenu.h"
#include "ui/views/BrowserPanel.h"
#include "ui/views/PianoRoll.h"
#include "ui/views/ClipControls.h"
#include "ui/views/TopBar.h"
#include "ui/views/SessionView.h"
#include "ui/views/ArrangementView.h"
#include "ui/views/AutomationEditor.h"
#include "ui/views/DetailView.h"
#include "ui/views/SweepFace.h"
#include "devices/native/Sweep.h"
#include "engine/ClipLauncher.h"

#include <cctype>
#include <cstdlib>

namespace sonora::app
{

namespace
{
enum MenuIds
{
    NewProject = 1,
    OpenFile,
    SaveFile,
    SaveFileAs,
    SaveCopy,
    CollectAllAndSave,
    MissingMediaFiles, // LIB-6
    ExportAudio,
    ExportMidiClip,
    Undo,
    Redo,
    DuplicateClip, SplitClip,
    DeleteClip,
    Preferences,
    AudioSettings,
    ScanVst3,
    ScanVst3AndAu,
    LoadTheme,
    EnableMidi,
    ShowSession,
    ShowArrangement,
    ToggleBrowser,
    ToggleDetail,
    ToggleTakeLanes,
    Play,
    Stop,
    Record,
    StopAllClips,
    MidiClipMap,
    KeyClipMap,
    DeleteDevice,
    LoopSelection,
    GroupTracks,
    UngroupTracks,
    GroupDevices,
    UngroupDevices,
    InsertMidiClip,
    NarrowGrid,
    WidenGrid,
    TripletGrid,
    SnapToGrid,
    FixedGrid,
    ZoomInTime,
    ZoomOutTime,
    ZoomInTrackHeights,
    ZoomOutTrackHeights,
    UnfoldAllGroups,
    ToggleAssistant,
    ToggleDj,
    CloseWindow, ClearRecent, RemoveUnavailable, AddFolder, ShowBackups, RevealBackups,
    SelectAll, ToggleClipActive, SoloTrack, ArmTrack, Quantize, QuantizeSettings, ApplyMidiTool,
    InsertAudioTrack, InsertMidiTrack, InsertReturnTrack, CaptureMidi, CaptureAudio, SeparateStems,
    ContinuePlayback, ReturnToStart, SessionRecord, Metronome, BackToArrangement, FollowPlayhead,
    ToggleViews, ShowClip, ShowDevices, ToggleClipDevice, SearchBrowser,
    ToggleMixer, ToggleIo, ToggleSends, ToggleAutomation, ToggleAllAutomation, HideGroupedTracks,
    ZoomUiIn, ZoomUiOut, ZoomUiReset, FullScreen, ComputerKeyboard, BrowserPreview, EnableSplice, DrawMode, Overdub, AutomationWrite, ClipAutomationAsk, ClipAutomationAlways, ClipAutomationLock,
    SmallerQuant, LargerQuant, ToggleQuant,
    FocusControlBar, FocusBrowser, FocusSession, FocusArrangement, FocusClip, FocusDevices,
    ReadManual, ImportAudio, Rename, EditInfoText, AddLocator, ContentEditor, EnvelopeEditor, ExpressionEditor, ShowGroupedTrack, TripletLaunchQuant, InvertNotes,
    FoldNotes, FoldScale, HighlightScales, PianoPreview,
    InsertTakeLane, InsertScene, CaptureInsertScene, FreezeTrack, BounceTrack, BounceNew, ConsolidateClips, ConvertMelody, ConvertHarmony, ConvertDrums, SliceMidi, ResynthesizeClip,
    DeactivateTrack, HideTrack, ShowHiddenTracks, StripSilence, NextTransient, PreviousTransient,
    CheckForUpdates, AboutSonora, OpenWebsite,
    ShareSession, JoinSession, LeaveSession, SessionChat,
    ShowTrackAutomationOnly,
    OpenProductionFolder, ReloadProductionPresets, SetProductionKey,
    RecentBase = 1000,
    ProductionNewBase = 2000, ProductionMarkersBase = 2100, ProductionTemplateBase = 2200, ProductionBassBase = 2300,
    ProductionReplaceBassBase = 2400, ProductionVoiceBase = 2500, ProductionEnd = 2600,
};
juce::PopupMenu productionStyles(const control::ProductionCatalog& catalog, int base, bool showTempo)
{
    juce::PopupMenu menu;
    using Family = model::production::Family;
    for (const auto family : {Family::FullOn, Family::ProgressivePsy, Family::ProgressiveTrance})
    {
        juce::PopupMenu presets;
        for (size_t i = 0; i < catalog.styles.size(); ++i)
        {
            const auto& style = catalog.styles[i];
            if (style.family != family) continue;
            auto label = juce::String::fromUTF8(style.name.c_str()) + " (" + juce::String(style.bars()) + " bars";
            if (showTempo) label += ", " + juce::String(style.tempo, std::abs(style.tempo - std::round(style.tempo)) < 1e-9 ? 0 : 1) + " BPM";
            presets.addItem(base + static_cast<int>(i), label + ")");
        }
        menu.addSubMenu(juce::String(std::string(model::production::familyName(family))), presets, presets.getNumItems() > 0);
    }
    return menu;
}

juce::PopupMenu productionGrooves(const control::ProductionCatalog& catalog, int base)
{
    juce::PopupMenu menu;
    for (size_t i = 0; i < catalog.bassPatterns.size(); ++i)
        menu.addItem(base + static_cast<int>(i), juce::String::fromUTF8(catalog.bassPatterns[i].name.c_str()));
    return menu;
}

class Workspace final : public juce::Component
{
public:
    Workspace(juce::Component* canvas, juce::Component* assistant, juce::Component* chat) : canvas_(canvas), assistant_(assistant), chat_(chat)
    { addAndMakeVisible(canvas_); addChildComponent(assistant_); addChildComponent(chat_); }
    ~Workspace() override { deleteAllChildren(); }
    void resized() override
    {
        auto area = getLocalBounds();
        if (chat_->isVisible()) chat_->setBounds(area.removeFromRight(std::min(CollabChatDock::preferredWidth, getWidth() / 3)));
        if (assistant_->isVisible()) assistant_->setBounds(area.removeFromRight(std::min(420, getWidth() / 2)));
        canvas_->setBounds(area);
    }
private:
    juce::Component* canvas_;
    juce::Component* assistant_;
    juce::Component* chat_;
};
// First widget of type T in the tree (depth first). A plain function template: MSVC 14.51 crashed (C1001) on the
// templated lambda holding a recursive std::function that this replaced.
template <typename T>
T* findWidget(ui::Widget& widget)
{
    if (auto* result = dynamic_cast<T*>(&widget)) return result;
    for (const auto& child : widget.children())
        if (auto* result = findWidget<T>(*child)) return result;
    return nullptr;
}
} // namespace

MainWindow::MainWindow(AppController& app)
    : DocumentWindow("Sonora", juce::Colour(0xff2a2a2a), DocumentWindow::allButtons), app_(app)
{
    setUsingNativeTitleBar(true);
    juce::LookAndFeel::setDefaultLookAndFeel(&menuLook_);
    layout_ = std::make_unique<ui::MainLayout>(app_.ui());

    canvas_ = new gfx::SkiaCanvasComponent(*layout_);
    app_.ui().requestRepaint = [this] { updateChrome(); if (canvas_) canvas_->requestFrame(); };
    app_.ui().modelChanged = [this] {
        if (assistant_) assistant_->refreshAutomation(app_.localControlEnabled());
        layout_->layout(); // rebuild views synchronously (drops pointers into the old graph)
        layout_->markDirty();
        app_.syncWavetableWindows(); // floating Wavetable editors too (UI-27)
        menuItemsChanged(); // native menus were initially built before a song was loaded
    };

    app_.ui().setWindowTitle = [this](const std::string& title) { setName(juce::String::fromUTF8(title.c_str())); };
    app_.forwardKeyToMainWindow = [this](const juce::KeyPress& key) { return canvas_ != nullptr && canvas_->keyPressed(key); };
    app_.ui().insertMidiClip = [this] { menuItemSelected(InsertMidiClip, 2); };
    app_.ui().toggleFullScreen = [this] { setFullScreen(! isFullScreen()); };
    app_.ui().toggleAssistant = [this] { toggleAssistant(); };
    assistant_ = new AssistantDock();
#if JUCE_MAC
    assistant_->projectPath = [this] {
        const auto* song = app_.ui().song;
        return song ? juce::String::fromUTF8(song->sourcePath.c_str()) : juce::String();
    };
    assistant_->selection = [this] {
        using control::object;
        const auto& x = app_.ui();
        auto context = object({{"view", x.djVisible ? "DJ" : x.mainView == ui::MainView::Session ? "Session" : "Arrangement"}});
        auto* data = context.getDynamicObject();
        if (x.song)
        {
            juce::Array<juce::var> tracks, devices;
            for (int index : x.selectedTrackIndices())
                if (const auto* track = x.trackAt(index)) tracks.add(track->id);
            for (int id : x.selectedDeviceIds()) devices.add(id);
            data->setProperty("selectedTrackIds", tracks);
            data->setProperty("selectedDeviceIds", devices);
            if (const auto* track = x.trackAt(x.selectedTrack)) data->setProperty("focusedTrackId", track->id);
            if (x.selectedClip())
                if (const auto* track = x.trackAt(x.selectedClipTrack))
                    data->setProperty("clip", object({{"trackId", track->id}, {"clipId", x.selectedClipUid},
                        {"scene", x.selectedClipScene}, {"takeLane", x.selectedTakeLane},
                        {"kind", x.selectedClip()->kind == model::Clip::Kind::Audio ? "audio" : "midi"},
                        {"name", x.selectedClip()->name}}));
        }
        if (x.dj && x.djVisible)
        {
            const auto state = x.dj->status();
            data->setProperty("autoMix", state.automatic);
            data->setProperty("mixBars", state.mixBars);
            data->setProperty("crossfade", state.crossfade);
            for (int i = 0; i < 2; ++i)
                if (const auto* track = x.dj->track(i))
                {
                    const auto& deck = state.decks[i];
                    data->setProperty(i ? "deckB" : "deckA", object({{"playing", deck.playing}, {"seconds", deck.seconds},
                        {"bpm", track->analysis.bpm * deck.speed}, {"key", track->analysis.key()},
                        {"energy", track->analysis.energy}, {"duration", track->analysis.duration}}));
                }
        }
        return context;
    };
#endif
    assistant_->setControlService(app_.control());
    assistant_->projectSummary = [this] {
        const auto& x = app_.ui();
        if (! x.song) return juce::String("PROJECT ASSISTANT");
        return juce::String(x.song->tracks.size()) + " tracks  /  " + juce::String(x.song->tempo, 1) + " BPM";
    };
    assistant_->onClose = [this] { toggleAssistant(); };
    assistant_->onActivity = [this] { return app_.localControlActivity(); };
    assistant_->onFocus = [this] { layout_->releaseMappedKeys(); };
    assistant_->onAutomation = [this](bool enabled) {
        const auto result = app_.enableLocalControl(enabled);
        assistant_->refreshAutomation(app_.localControlEnabled());
        return result.ok ? juce::String(enabled ? "Local MCP control enabled for this project." : "Local MCP control disabled.")
                         : juce::String(result.message);
    };
    app_.onControlActivity = [this](const juce::String& operation, const juce::var& result) {
        if (assistant_) assistant_->showResult("MCP", operation, result);
    };
    chat_ = new CollabChatDock();
    chat_->onSend = [this](const std::string& text) { return app_.sendCollabChat(text); };
    chat_->onClose = [this] { showChat(false); };
    chat_->onFocus = [this] { layout_->releaseMappedKeys(); };
    app_.ui().collabToggleChat = [this] { showChat(! chat_->isVisible()); };
    app_.onCollabChatChanged = [this] { refreshChat(); };
    setContentOwned(new Workspace(canvas_, assistant_, chat_), false);
    setResizable(true, false);
    setResizeLimits(900, 560, 10000, 10000);
    centreWithSize(1440, 900);
    setVisible(true);
    updateChrome();
    canvas_->grabKeyboardFocus();
    runSweepDropAutotest(); // PLG-19c

    // The registry reads every menu, so it is built once the window (assistant dock, layout) exists.
    buildShortcutRegistry();
    shortcuts_.fromJson(app_.setting("keyboardShortcuts"));
    shortcutsReady_ = true;
    app_.ui().shortcuts = &shortcuts_;
    app_.ui().userShortcut = [this](const ui::KeyEvent& k) {
        const int id = shortcuts_.resolve(ui::KeyCombo::fromEvent(k));
        if (id == 0) return false;
        if (id > 0 && commandEnabled(id)) menuItemSelected(id, commandMenu_[id]);
        return true; // a released default key, or a disabled command, does nothing
    };
    app_.ui().shortcutsChanged = [this] {
        app_.storeSetting("keyboardShortcuts", shortcuts_.toJson());
        menuItemsChanged();
    };
    createUpdater();
#if JUCE_MAC
    juce::PopupMenu applicationMenu;
    applicationMenu.addItem(AboutSonora, "About Sonora");
    applicationMenu.addSeparator();
    applicationMenu.addItem(CheckForUpdates, "Check for Updates...", updater_->canCheckNow() || updater_->installPending());
    applicationMenu.addSeparator();
    applicationMenu.addItem(Preferences, "Settings...    (Cmd+,)");
    applicationMenu.addSeparator();
    juce::MenuBarModel::setMacMainMenu(this, &applicationMenu);
#else
    setMenuBar(this); // COM-7: Windows/Linux show the menus inside the window
#endif
    app_.ui().statusText += canvas_->usingGpu() ? "  |  Skia/Metal" : "  |  Skia/raster";
}

MainWindow::~MainWindow()
{
    app_.ui().updateSettings = nullptr;
    app_.ui().checkForUpdates = nullptr;
    app_.ui().setAutomaticUpdateChecks = nullptr;
    app_.ui().setUpdateChannel = nullptr;
    AboutWindow::setUpdater(nullptr);
    updater_.reset();
    juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    app_.onControlActivity = nullptr;
    app_.onCollabChatChanged = nullptr;
    app_.ui().collabToggleChat = nullptr;
#if JUCE_MAC
    juce::MenuBarModel::setMacMainMenu(nullptr);
#else
    setMenuBar(nullptr);
#endif
    app_.ui().requestRepaint = nullptr;
    app_.ui().setWindowTitle = nullptr;
    app_.forwardKeyToMainWindow = nullptr;
    app_.ui().insertMidiClip = nullptr;
    app_.ui().toggleAssistant = nullptr;
    app_.ui().toggleFullScreen = nullptr;
    app_.ui().shortcuts = nullptr;
    app_.ui().userShortcut = nullptr;
    app_.ui().shortcutsChanged = nullptr;
    app_.ui().modelChanged = nullptr;
    clearContentComponent(); // canvas references layout_, destroy it first
    canvas_ = nullptr;
    assistant_ = nullptr;
    chat_ = nullptr;
}

// COM-4: the platform updater (Sparkle on macOS) asks the session before it restarts; Settings > Updates drives it.
void MainWindow::createUpdater()
{
    Updater::Host host;
    host.session = [this] {
        auto& ui = app_.ui();
        UpdateSessionState state;
        state.recording = ui.recording || ui.recordingRequested;
        state.exporting = app_.exporting();
        state.playing = ui.transport != nullptr && (ui.transport->isPlaying() || ui.transport->isCountingIn());
        state.dirty = ui.documentDirty;
        return state;
    };
    host.prepareForRestart = [this](std::function<void(bool)> done) { app_.prepareForRestart(std::move(done)); };
    host.status = [this](const std::string& text) {
        app_.ui().statusText = text;
        if (app_.ui().requestRepaint) app_.ui().requestRepaint();
    };
    host.changed = [this] {
        menuItemsChanged();
        AboutWindow::updatesChanged();
        if (app_.ui().requestRepaint) app_.ui().requestRepaint();
    };
    host.loadSetting = [this](const std::string& key) { return app_.setting(key); };
    host.storeSetting = [this](const std::string& key, const std::string& value) { app_.storeSetting(key, value); };
    updater_ = Updater::create(std::move(host));
    AboutWindow::setUpdater(updater_.get()); // About's "Check for Updates..." row

    auto& ui = app_.ui();
    ui.updateSettings = [this] {
        ui::UiContext::UpdateSettings state;
        state.available = updater_->available();
        state.reason = updater_->unavailableReason();
        state.version = updater_->currentVersion();
        state.backend = updater_->backendName();
        state.automatic = updater_->automaticChecks();
        state.canCheck = updater_->canCheckNow();
        state.pending = updater_->installPending();
        const auto channels = updater_->channels();
        for (size_t i = 0; i < channels.size(); ++i)
        {
            const std::string name = channelName(channels[i]);
            state.channels.push_back((char) std::toupper((unsigned char) name[0]) + name.substr(1));
            if (channels[i] == updater_->channel()) state.channel = (int) i;
        }
        return state;
    };
#if SONORA_UPDATE_LOCAL_TEST
    // docs/UPDATES.md local test builds only: SONORA_UPDATE_AUTOTEST=busy plays for 20 s, so the update has to wait.
    if (const char* mode = std::getenv("SONORA_UPDATE_AUTOTEST"); mode != nullptr && std::string(mode) == "busy")
        juce::Timer::callAfterDelay(2000, [this] {
            if (app_.ui().transport == nullptr) return;
            app_.ui().transport->play();
            logf("updates: autotest, playing for 20 s");
            juce::Timer::callAfterDelay(20000, [this] {
                if (app_.ui().transport != nullptr) app_.ui().transport->stop();
                logf("updates: autotest, stopped");
            });
        });
#endif
    ui.checkForUpdates = [this] { updater_->checkNow(); };
    ui.setAutomaticUpdateChecks = [this](bool enabled) { updater_->setAutomaticChecks(enabled); };
    ui.setUpdateChannel = [this](int index) {
        const auto channels = updater_->channels();
        if (index >= 0 && (size_t) index < channels.size()) updater_->setChannel(channels[(size_t) index]);
    };
}

void MainWindow::updateChrome()
{
    if (! getPeer()) return;
    const auto colour = juce::Colour(app_.ui().theme.color("Desktop"));
    menuLook_.configure(app_.ui().theme, app_.ui().uiZoom);
    if (colour == chromeColour_) return;
    chromeColour_ = colour;
    blendWindowTitleBar(*this, colour);
}

void MainWindow::toggleAssistant()
{
    assistant_->setVisible(! assistant_->isVisible());
    app_.ui().assistantVisible = assistant_->isVisible();
    getContentComponent()->resized();
    if (assistant_->isVisible()) assistant_->focusEditor(); else canvas_->grabKeyboardFocus();
}

void MainWindow::showChat(bool visible)
{
    if (visible && ! app_.inCollabSession() && app_.ui().collab.chat.empty()) return;
    if (chat_->isVisible() != visible)
    {
        chat_->setVisible(visible);
        getContentComponent()->resized();
    }
    app_.setCollabChatOpen(visible);
    if (visible)
    {
        refreshChat();
        chat_->focusComposer();
    }
    else canvas_->grabKeyboardFocus();
    menuItemsChanged();
}

void MainWindow::refreshChat()
{
    const auto& v = app_.ui().collab;
    if (! v.active() && v.state != ui::CollabView::State::Ended)
    {
        if (chat_->isVisible()) showChat(false); // the session's document is gone
        return;
    }
    if (! chat_->isVisible()) return;
    std::vector<CollabChatDock::Line> lines;
    lines.reserve(v.chat.size());
    for (const auto& c : v.chat)
    {
        CollabChatDock::Line l;
        l.name = c.name;
        l.text = c.text;
        l.time = juce::Time(c.timeMs).formatted("%H:%M").toStdString();
        l.color = ui::collabColor(c.color);
        l.self = c.self;
        l.pending = c.pending;
        l.history = c.history;
        l.failed = c.failed;
        lines.push_back(std::move(l));
    }
    chat_->setLines(lines);
    chat_->setComposer(v.chatAvailable, v.chatAvailable ? std::string() : v.chatUnavailable);
    const auto people = v.participants.size();
    chat_->setSubtitle((v.sessionName.empty() ? std::string("Session") : v.sessionName) + " · " + std::to_string(people)
                       + (people == 1 ? " person" : " people"));
}

bool MainWindow::keyPressed(const juce::KeyPress& key)
{
    if (canvas_ == nullptr || canvas_->hasKeyboardFocus(true)) return false; // the canvas already had it
    const bool used = canvas_->keyPressed(key);
    if (used && juce::Component::getCurrentlyFocusedComponent() == nullptr) canvas_->grabKeyboardFocus();
    return used;
}

void MainWindow::closeButtonPressed()
{
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

juce::StringArray MainWindow::getMenuBarNames()
{
    return {"File", "Edit", "Create", "Playback", "View", "Navigate", "Options", "Help", "Production"};
}

juce::PopupMenu MainWindow::getMenuForIndex(int index, const juce::String&)
{
    juce::PopupMenu m;
    auto& ui = app_.ui();
    const bool loaded = ui.song != nullptr;
    const bool hasClip = ui.selectedClip() != nullptr;
    const bool noteEditor = dynamic_cast<ui::PianoRoll*>(layout_->keyboardFocus()) != nullptr;
    std::function<bool(const ui::Widget&)> activeTool = [&](const ui::Widget& widget) {
        if (! widget.visible) return false;
        if (auto* panel = dynamic_cast<const ui::ClipControls*>(&widget)) return panel->toolPanelOpen();
        for (const auto& child : widget.children()) if (activeTool(*child)) return true;
        return false;
    };
    const bool toolReady = ui.detailVisible && ui.detailTab == ui::DetailTab::Clip && activeTool(*layout_);
    bool trackContext = true;
    for (auto* focus = layout_->keyboardFocus(); focus; focus = focus->parent())
        if (dynamic_cast<ui::DetailView*>(focus) || dynamic_cast<ui::BrowserPanel*>(focus)) trackContext = false;
    auto unavailable = [](juce::PopupMenu& menu, std::initializer_list<const char*> labels) {
        for (const auto* label : labels) menu.addItem(juce::PopupMenu::Item(label).setEnabled(false));
    };
    if (index == 0)
    {
        m.addItem(NewProject, "New Set    (Cmd+N)");
        m.addSubMenu("New from Production Template", productionStyles(app_.control().productionCatalog(), ProductionNewBase, true),
                     ! ui.recording && ! ui.recordingRequested && ! app_.exporting());
        m.addItem(OpenFile, "Open Set...    (Cmd+O)");
        juce::PopupMenu recent;
        for (int i = 0; i < app_.recentSets().getNumFiles(); ++i)
        {
            const auto file = app_.recentSets().getFile(i);
            auto found = std::find(recentMenuFiles_.begin(), recentMenuFiles_.end(), file);
            if (found == recentMenuFiles_.end()) { recentMenuFiles_.push_back(file); found = recentMenuFiles_.end() - 1; }
            const int menuId = RecentBase + (int) (found - recentMenuFiles_.begin());
            recent.addItem(menuId, file.getFileName() + "  [" + file.getParentDirectory().getFileName() + "]", file.existsAsFile());
        }
        if (app_.recentSets().getNumFiles() == 0) unavailable(recent, {"No Recent Sets"});
        recent.addSeparator();
        recent.addItem(RemoveUnavailable, "Remove Unavailable Sets", app_.recentSets().getNumFiles() > 0);
        recent.addItem(ClearRecent, "Clear List", app_.recentSets().getNumFiles() > 0);
        m.addSubMenu("Open Recent Set", recent);
        m.addItem(CloseWindow, "Close Window    (Cmd+W)");
        m.addSeparator();
        unavailable(m, {"Install Pack..."});
        m.addItem(AddFolder, "Add Folder to Browser...");
        unavailable(m, {"Manage Files"});
        const auto backup = loaded ? juce::File(ui.song->sourcePath).getParentDirectory().getChildFile("Backup") : juce::File();
        juce::PopupMenu backups;
        backups.addItem(ShowBackups, "Show Backups in Browser", backup.isDirectory());
        backups.addItem(RevealBackups, "Reveal Backups in Finder", backup.isDirectory());
        m.addSubMenu("Open Set Backups", backups);
        m.addSeparator();
        m.addItem(SaveFile, "Save Set    (Cmd+S)", loaded);
        m.addItem(SaveFileAs, "Save Set As...    (Shift+Cmd+S)", loaded);
        m.addItem(SaveCopy, "Save a Copy...", loaded);
        m.addItem(CollectAllAndSave, "Collect All and Save", loaded);
        m.addItem(MissingMediaFiles, "Missing Media Files...", loaded);
        unavailable(m, {"Save Set As Template...", "Save Set As Default Set..."});
        m.addSeparator();
        m.addItem(ExportAudio, "Export Audio...    (Shift+Cmd+R)", loaded && ! app_.exporting());
        const auto* clip = ui.selectedClip();
        m.addItem(ExportMidiClip, "Export MIDI Clip...", loaded && clip != nullptr && clip->kind == model::Clip::Kind::Midi);
        // COL-5: collab sessions.
        m.addSeparator();
        const bool inSession = app_.inCollabSession();
        // One entry opens the Collaborate panel, which picks internet (default) or Wi-Fi and shows a running session.
        m.addItem(ShareSession, inSession ? "Session and People..." : "Share Session...", loaded || inSession, ui.collabOpen);
        m.addItem(JoinSession, "Join Session...", ! inSession);
        m.addItem(LeaveSession, app_.collabGuest() ? "Leave Session" : "End Session", inSession);
        m.addItem(SessionChat, "Session Chat", inSession || chat_->isVisible(), chat_->isVisible());
    }
    else if (index == 1)
    {
        const bool canUndo = ui.canUndo && ui.canUndo(), canRedo = ui.canRedo && ui.canRedo();
        m.addItem(Undo, canUndo ? "Undo " + juce::String(ui.undoLabel()) + "    (Cmd+Z)" : juce::String("Nothing to Undo"), canUndo);
        m.addItem(Redo, canRedo ? "Redo " + juce::String(ui.redoLabel()) + "    (Shift+Cmd+Z)" : juce::String("Nothing to Redo"), canRedo);
        m.addSeparator();
        unavailable(m, {"Cut", "Copy", "Paste"});
        m.addItem(DuplicateClip, "Duplicate    (Cmd+D)", hasClip || (loaded && ui.mainView == ui::MainView::Arrangement && ui.arrangementSelection.active)
                  || (loaded && trackContext && ui.selectedTrack < ui.numTracks()));
        m.addItem(DeleteClip, "Delete    (Delete)", hasClip || ui.selectedDeviceId >= 0
                  || (loaded && ui.mainView == ui::MainView::Arrangement && ui.arrangementSelection.active)
                  || (loaded && trackContext && ui.sessionTrackSelection && ui.selectedTrack >= 0
                      && ui.selectedTrack < ui.numTracks() + ui.numReturns()
                      && ! ui.recording && ! ui.recordingRequested));
        m.addItem(SplitClip, "Split Clip    (Cmd+E)", loaded && ui.mainView == ui::MainView::Arrangement && ! ui.clipEditorFocused && ! ui.recording && ! ui.recordingRequested);
        m.addItem(ToggleClipActive, "Activate/Deactivate Clip(s)    (0)", hasClip || (loaded && ! ui::selectedClipLocations(ui).empty()));
        m.addItem(SelectAll, "Select All    (Cmd+A)", loaded);
        m.addItem(InvertNotes, "Invert Selection    (Shift+Cmd+A)", noteEditor);
        unavailable(m, {"Select Loop"});
        m.addItem(LoopSelection, "Loop Selection    (Cmd+L)", hasClip || (loaded && ui.arrangementSelection.active));
        juce::PopupMenu markers;
        unavailable(markers, {"Set Start Marker", "Set Loop Start", "Set Loop End", "Set End Marker"});
        m.addSubMenu("Clip Markers", markers);
        m.addSeparator();
        std::vector<int> members;
        const auto* track = ui.trackAt(ui.selectedTrack);
        if (loaded && ui.deviceChainFocused && ui.deviceChainFocused()) // DEV-15c: the Device View has the focus
        {
            const bool editable = ! ui.recording && ! ui.recordingRequested;
            m.addItem(GroupDevices, "Group    (Cmd+G)", editable && ui.canGroupSelectedDevices());
            m.addItem(UngroupDevices, "Ungroup    (Shift+Cmd+G)", editable && ui.canUngroupSelectedDevice());
        }
        else
        {
            m.addItem(GroupTracks, "Group Tracks    (Cmd+G)", loaded && trackContext && ! ui.recording && ! ui.recordingRequested && model::groupableSelection(*ui.song, ui.selectedTrackIndices(), members));
            m.addItem(UngroupTracks, "Ungroup Tracks    (Shift+Cmd+G)", trackContext && track && track->kind == model::TrackKind::Group && ui.selectedTrack < ui.numTracks());
        }
        unavailable(m, {"Compare: Switch to B", "Compare: Copy A to B", "Cut Time", "Copy Time", "Paste Time", "Duplicate Time", "Delete Time"});
        m.addItem(ApplyMidiTool, "Apply Transformation/Generator    (Cmd+Enter)", hasClip && toolReady);
        m.addItem(Rename, "Rename    (Cmd+R)", hasClip || (track && track->kind != model::TrackKind::Main)
                                                   || (ui.song && model::findLocator(*ui.song, ui.selectedLocator)));
        m.addItem(EditInfoText, "Edit Info Text", ui.song && model::findLocator(*ui.song, ui.selectedLocator)); // UI-3b: locators
        m.addItem(SoloTrack, "Solo Track", ui.controls && track && ui.selectedTrack < ui.numTracks() + ui.numReturns());
        m.addItem(ArmTrack, "Arm Track", track && (track->kind == model::TrackKind::Midi || track->kind == model::TrackKind::Audio));
        const bool renderable = loaded && track && ui.selectedTrack >= 0 && ui.selectedTrack < ui.numTracks() && ! ui.recording && ! ui.recordingRequested;
        m.addItem(FreezeTrack, track && track->frozen ? "Unfreeze Track" : "Freeze Track    (Opt+Shift+Cmd+F)", renderable && track->kind != model::TrackKind::Group);
        m.addItem(BounceTrack, track && track->kind == model::TrackKind::Group ? "Bounce Group in Place" : "Bounce Track in Place", renderable);
        const bool flaggable = loaded && track && track->kind != model::TrackKind::Main && ! ui.recording && ! ui.recordingRequested;
        m.addItem(DeactivateTrack, track && track->deactivated ? "Activate Track" : "Deactivate Track", flaggable);
        m.addItem(HideTrack, track && track->hidden ? "Show Track" : "Hide Track", flaggable);
        m.addItem(BounceNew, "Bounce to New Track    (Cmd+B)", renderable);
        unavailable(m, {"Paste Bounced Audio", "Remove Stop Button"});
        m.addItem(ConsolidateClips, "Consolidate    (Cmd+J)", loaded && ui.mainView == ui::MainView::Arrangement && ! ui.clipEditorFocused && (hasClip || ui.arrangementSelection.active));
        const auto* clipForStrip = hasClip ? ui.selectedClip() : nullptr;
        m.addItem(StripSilence, "Strip Silence", loaded && clipForStrip && clipForStrip->kind == model::Clip::Kind::Audio
                  && ui.selectedClipScene < 0 && ui.selectedTakeLane < 0 && ! ui.recording && ! ui.recordingRequested);
        m.addItem(NextTransient, "Next Transient    (Opt+Right)", loaded && ui.mainView == ui::MainView::Arrangement);
        m.addItem(PreviousTransient, "Previous Transient    (Opt+Left)", loaded && ui.mainView == ui::MainView::Arrangement);
        unavailable(m, {"Fit to Time Range"});
        m.addItem(Quantize, "Quantize    (Cmd+U)", noteEditor && hasClip);
        m.addItem(QuantizeSettings, "Quantize Settings...    (Shift+Cmd+U)", noteEditor && hasClip);
        unavailable(m, {"Extract Groove(s)", "Record Quantization", "Simplify Envelope"});
    }
    else if (index == 2)
    {
        m.addItem(InsertAudioTrack, "Insert Audio Track    (Cmd+T)", loaded && ! ui.recording);
        m.addItem(InsertMidiTrack, "Insert MIDI Track    (Shift+Cmd+T)", loaded && ! ui.recording);
        m.addItem(InsertReturnTrack, "Insert Return Track    (Opt+Cmd+T)", loaded && ! ui.recording && ! ui.recordingRequested
                  && ui.song->returns.size() < model::maxReturnTracks);
        m.addItem(InsertTakeLane, "Insert Take Lane    (Opt+Shift+T)", loaded && ui.selectedTrack >= 0 && ui.selectedTrack < ui.numTracks()
                  && ui.trackAt(ui.selectedTrack)->kind != model::TrackKind::Group && ! ui.recording && ! ui.recordingRequested);
        const bool canInsertScene = loaded && ! ui.recording && ! ui.recordingRequested && ! app_.inCollabSession();
        m.addItem(InsertScene, "Insert Scene    (Cmd+I)", canInsertScene && ui.mainView == ui::MainView::Session);
        m.addItem(CaptureInsertScene, "Capture and Insert Scene    (Shift+Cmd+I)", canInsertScene);
        unavailable(m, {"Consolidate Time to New Scene"});
        const auto* track = ui.trackAt(ui.selectedTrack);
        const bool emptySlot = ui.mainView != ui::MainView::Session || (track && ui.selectedSessionScene >= 0
            && (size_t) ui.selectedSessionScene < ui.song->scenes.size()
            && ((size_t) ui.selectedSessionScene >= track->slots.size() || ! track->slots[(size_t) ui.selectedSessionScene].clip));
        m.addItem(InsertMidiClip, "Insert Empty MIDI Clip    (Shift+Cmd+M)", track && track->kind == model::TrackKind::Midi && emptySlot && ! ui.recording);
        m.addItem(CaptureMidi, "Capture MIDI", ui.captureMidiAvailable && ui.captureMidiAvailable());
        m.addItem(CaptureAudio, "Capture Audio", ui.captureAudioAvailable && ui.captureAudioAvailable());
        unavailable(m, {"Create Fade"});
        const bool audio = hasClip && ui.selectedClip()->kind == model::Clip::Kind::Audio && ! ui.recording && ! ui.recordingRequested;
        m.addItem(SliceMidi, "Slice to New MIDI Track", audio);
        m.addItem(ConvertHarmony, "Convert Harmony to New MIDI Track", audio);
        m.addItem(ConvertMelody, "Convert Melody to New MIDI Track", audio);
        m.addItem(ResynthesizeClip, "Resynthesize to New MIDI Track", audio);
        m.addItem(ConvertDrums, "Convert Drums to New MIDI Track", audio);
        m.addItem(SeparateStems, "Separate Stems to New Audio Tracks", hasClip && ui.selectedClip()->kind == model::Clip::Kind::Audio);
        m.addItem(AddLocator, ui.song && model::findLocator(*ui.song, ui.selectedLocator) ? "Delete Locator" : "Add Locator", loaded);
        unavailable(m, {"Add Time Signature Change"});
        m.addItem(ImportAudio, "Import Audio File...", loaded && ! ui.recording);
    }
    else if (index == 3)
    {
        m.addItem(Play, "Play", loaded);
        m.addItem(Stop, "Stop", loaded);
        m.addItem(ContinuePlayback, "Continue Playback", loaded);
        unavailable(m, {"Play From Insert Marker"});
        m.addItem(ReturnToStart, "Return Play Position to 1.1.1", loaded);
        unavailable(m, {"Move Insert Marker To Playhead"});
        m.addItem(FollowPlayhead, "Follow    (Cmd+Shift+F)", loaded, ui.followPlayhead);
        unavailable(m, {"Start Transport With Record", "Start Transport With Tap Tempo", "Link Start Stop Sync"});
        m.addSeparator();
        m.addItem(Record, "Record to Arrangement    (F9)", loaded);
        unavailable(m, {"Arm Recording to Arrangement"});
        m.addItem(SessionRecord, "Record to Session", loaded);
        m.addItem(Metronome, "Metronome", loaded, ui.transport && ui.transport->metronomeOn());
        unavailable(m, {"Hear Metronome Only While Recording"});
        m.addItem(BackToArrangement, "Back to Arrangement", ui.graph && engine::arrangementOverridden(*ui.graph));
        m.addItem(StopAllClips, "Stop All Clips", loaded);
    }
    else if (index == 4)
    {
        m.addItem(FullScreen, "Full Screen", true, isFullScreen());
        unavailable(m, {"Second Window"});
        juce::PopupMenu zoom;
        zoom.addItem(ZoomUiIn, "Zoom In", ui.uiZoom < 2); zoom.addItem(ZoomUiOut, "Zoom Out", ui.uiZoom > 0.8f);
        zoom.addItem(ZoomUiReset, "Reset Zoom to 100%"); m.addSubMenu("Zoom", zoom);
        unavailable(m, {"Info", "Learn View", "Pack Overview", "File Manager", "Undo History"});
        m.addSeparator();
        m.addItem(ToggleViews, "Toggle Arrangement/Session View    (Tab)");
        m.addItem(ShowSession, "Session View", true, ui.mainView == ui::MainView::Session);
        m.addItem(ShowArrangement, "Arrangement View", true, ui.mainView == ui::MainView::Arrangement);
        m.addItem(ShowClip, "Clip View", true, ui.detailVisible && ui.detailTab == ui::DetailTab::Clip);
        m.addItem(ShowDevices, "Device View", true, ui.detailVisible && ui.detailTab == ui::DetailTab::Devices);
        m.addItem(ToggleClipDevice, "Toggle Clip/Device View");
        m.addItem(ToggleDetail, "Detail View", true, ui.detailVisible);
        unavailable(m, {"Expand Clip View", "Arrange Clip View Panels Automatically", "Arrange Clip View Panels Horizontally", "Arrange Clip View Panels Vertically"});
        m.addItem(ContentEditor, "Content Editor", hasClip, ! ui.clipEnvelopesVisible && ! ui.clipMpeVisible);
        m.addItem(EnvelopeEditor, "Envelope Editor", hasClip && ui.selectedClip()->kind == model::Clip::Kind::Midi, ui.clipEnvelopesVisible && ! ui.clipMpeVisible);
        m.addItem(ExpressionEditor, "Expression Editor", hasClip && ui.selectedClip()->kind == model::Clip::Kind::Midi, ui.clipMpeVisible);
        m.addItem(ToggleBrowser, "Browser    (Cmd+Opt+B)", true, ui.browserVisible);
        m.addItem(SearchBrowser, "Search in Browser    (Cmd+F)");
        unavailable(m, {"Groove Pool", "Tuning", "Full-Height Browser", "Show Similar Files", "Show Filter View", "Plug-In Windows", "Video Window", "Show the Max for Live Window"});
        m.addItem(ToggleMixer, "Mixer", true, ui.mixerVisible);
        juce::PopupMenu controls;
        controls.addItem(ToggleIo, "In/Out    (Cmd+Opt+I)", true, ui.ioVisible);
        controls.addItem(ToggleSends, "Sends", true, ui.sendsVisible);
        controls.addItem(ToggleMixer, "Volume", true, ui.mixerVisible);
        unavailable(controls, {"Track Options", "Crossfader", "Performance Impact", "Return Tracks"});
        m.addSubMenu("Mixer Controls", controls);
        unavailable(m, {"Arrangement Track Controls", "Overview", "Scene Tempo and Time Signature"});
        m.addItem(ToggleAutomation, "Automation Mode    (A)", loaded, ui.showsAutomation(ui.selectedTrack));
        m.addItem(ToggleAllAutomation, ui.automationVisible ? "Hide All Automation    (Shift+A)" : "Show All Automation    (Shift+A)", loaded);
        m.addItem(ShowTrackAutomationOnly, "Show This Track's Automation Only    (Opt+Shift+A)", loaded && ui.trackAt(ui.selectedTrack) != nullptr,
                  ui::AutomationEditor::trackAutomationOnlyActive(ui, ui.selectedTrack)); // UI-88
        m.addItem(HideGroupedTracks, "Hide Grouped Tracks", loaded);
        m.addItem(UnfoldAllGroups, "Show All Grouped Tracks", loaded);
        int hiddenCount = 0;
        if (loaded) { for (const auto& t : ui.song->tracks) hiddenCount += t.hidden ? 1 : 0; for (const auto& t : ui.song->returns) hiddenCount += t.hidden ? 1 : 0; }
        m.addItem(ShowHiddenTracks, hiddenCount > 0 ? "Show Hidden Tracks (" + juce::String(hiddenCount) + ")" : juce::String("Show Hidden Tracks"),
                  loaded && (hiddenCount > 0 || ui.showHiddenTracks), ui.showHiddenTracks);
        m.addItem(ShowGroupedTrack, "Show Selected Grouped Track", loaded && ui.selectedTrack < ui.numTracks());
        m.addItem(FoldNotes, "Fold to Notes    (F)", hasClip && ui.selectedClip()->kind == model::Clip::Kind::Midi, ui.noteFold);
        m.addItem(FoldScale, "Fold to Scale", hasClip && ui.selectedClip()->kind == model::Clip::Kind::Midi, ui.scaleFold);
        unavailable(m, {"Show Chains", "Hide Chains", "Zoom to Time Selection", "Zoom Back from Time Selection"});
        m.addItem(ToggleTakeLanes, "Take Lanes    (Cmd+Opt+U)", loaded && ui.selectedTrack < ui.numTracks(),
                  std::find(ui.unfoldedTakeTracks.begin(), ui.unfoldedTakeTracks.end(), ui.selectedTrack) != ui.unfoldedTakeTracks.end());
        m.addItem(ZoomInTime, "Zoom In Time    (+)", loaded); m.addItem(ZoomOutTime, "Zoom Out Time    (-)", loaded);
        m.addItem(ZoomInTrackHeights, "Increase All Track Heights    (Shift+Opt++)", loaded);
        m.addItem(ZoomOutTrackHeights, "Decrease All Track Heights    (Shift+Opt+-)", loaded);
        m.addSeparator(); m.addItem(ToggleDj, "DJ Mode", true, app_.ui().djVisible);
        m.addItem(ToggleAssistant, "Sonora AI    (Cmd+Shift+P)", true, assistant_->isVisible());
    }
    else if (index == 5)
    {
        m.addItem(FocusControlBar, "Control Bar"); m.addItem(FocusSession, "Session View"); m.addItem(FocusArrangement, "Arrangement View");
        m.addItem(FocusClip, "Clip View"); m.addItem(FocusDevices, "Device View"); m.addItem(FocusBrowser, "Browser");
        unavailable(m, {"Groove Pool", "Learn View", "Tuning", "Mixer", "Clip Panels", "Previous", "Next", "Previous Neighbor", "Next Neighbor", "Browser History Back", "Browser History Forward", "Use Tab Key to Move Focus", "Wrap Keyboard Navigation"});
    }
    else if (index == 6)
    {
        unavailable(m, {"Accessibility"});
        m.addItem(MidiClipMap, "Edit MIDI Map    (Cmd+M)", loaded, ui.midiMapMode);
        m.addItem(KeyClipMap, "Edit Key Map    (Cmd+K)", loaded, ui.keyMapMode);
        m.addItem(ComputerKeyboard, "Computer MIDI Keyboard    (M)", true, ui.computerKeyboard);
        m.addItem(PianoPreview, "MIDI Note Editor Preview", true, ui.pianoPreview);
        m.addItem(BrowserPreview, "Browser File Preview", true, ui.browserPreviewEnabled);
        m.addItem(EnableSplice, "Splice Browser (unofficial)", true, ui.splice.enabled); // SPL-6
        unavailable(m, {"External Sync", "Delay Compensation", "Reduced Latency When Monitoring", "Time Ruler Format"});
        m.addItem(SmallerQuant, "Smaller Launch Quantization", loaded);
        m.addItem(LargerQuant, "Larger Launch Quantization", loaded);
        m.addItem(TripletLaunchQuant, "Triplet Launch Quantization", loaded && ui.song->globalQuantisation >= 5 && ui.song->globalQuantisation <= 12,
                  loaded && ui.song->globalQuantisation >= 5 && ui.song->globalQuantisation <= 12 && ui.song->globalQuantisation % 2 == 0);
        m.addItem(ToggleQuant, "Launch Quantization Enabled", loaded, loaded && ui.song->globalQuantisation != 0);
        unavailable(m, {"Snap Automation to Grid"});
        const auto& grid = ui.activeGrid();
        m.addItem(NarrowGrid, "Narrow Grid    (Cmd+1)", loaded); m.addItem(WidenGrid, "Widen Grid    (Cmd+2)", loaded);
        m.addItem(TripletGrid, "Triplet Grid    (Cmd+3)", loaded, grid.triplet);
        m.addItem(SnapToGrid, "Snap to Grid    (Cmd+4)", loaded, grid.snap);
        m.addItem(FixedGrid, "Fixed Grid    (Cmd+5)", loaded, grid.fixed);
        m.addItem(DrawMode, "Draw Mode    (B)", true, ui.drawMode);
        unavailable(m, {"Step Input Mode"});
        m.addItem(HighlightScales, "Highlight Scales    (K)", true, ui.scaleHighlight);
        unavailable(m, {"Chase MIDI Notes", "MIDI Envelope Auto-Reset", "Retune Set On Loading Tuning Systems", "Solo Switches", "Cue Switches", "Solo in Place"});
        // UI-76: what moves with a clip (the reference's Lock Envelopes is the third choice).
        juce::PopupMenu clipAutomation;
        clipAutomation.addItem(ClipAutomationAsk, "Ask When a Clip Has Automation", true, ui.clipAutomationPolicy == 0);
        clipAutomation.addItem(ClipAutomationAlways, "Always Move With Clips", true, ui.clipAutomationPolicy == 1);
        clipAutomation.addItem(ClipAutomationLock, "Lock Envelopes", true, ui.clipAutomationPolicy == 2);
        m.addSubMenu("Clip Automation", clipAutomation);
        m.addItem(AutomationWrite, "Automation Write Mode    (Opt+Cmd+A)", loaded, ui.automationWriteMode); // UI-77
        m.addItem(Overdub, "MIDI Arrangement Overdub", true, ui.arrangementOverdub);
        unavailable(m, {"Max for Live Developer Mode", "Audio Engine On"});
        m.addSeparator(); m.addItem(Preferences, "Settings...    (Cmd+,)"); m.addItem(AudioSettings, "Audio Settings...");
        m.addItem(EnableMidi, "Enable All MIDI Inputs");
        m.addItem(ScanVst3, "Scan Plug-ins (VST3 + VST2)"); m.addItem(ScanVst3AndAu, "Scan Plug-ins (VST3 + VST2 + Audio Units)");
        m.addItem(LoadTheme, "Load Theme (.ask)...");
    }
    else if (index == 7)
    {
        m.addItem(ReadManual, "Read the Sonora Guide...");
        m.addItem(OpenWebsite, gfx::brand::websiteLabel);
        unavailable(m, {"Learn View", "Pack Overview", "Load Demo Set", "Get Support"});
        m.addItem(CheckForUpdates, "Check for Updates...", updater_ != nullptr && (updater_->canCheckNow() || updater_->installPending()));
        m.addSeparator();
        m.addItem(AboutSonora, "About Sonora");
    }
    else if (index == 8)
    {
        const bool editable = loaded && ! ui.recording && ! ui.recordingRequested && ! app_.exporting();
        const auto& catalog = app_.control().productionCatalog();
        m.addSubMenu("Add Arrangement Markers", productionStyles(catalog, ProductionMarkersBase, false), editable);
        m.addSubMenu("Add Tracks and Arrangement", productionStyles(catalog, ProductionTemplateBase, false), editable);
        const auto* track = ui.trackAt(ui.selectedTrack);
        const bool midi = editable && track && track->kind == model::TrackKind::Midi && ! track->frozen;
        const bool hasBassNotes = midi && std::any_of(track->arrangementClips.begin(), track->arrangementClips.end(),
            [](const auto& clip) { return ! clip.notes.empty(); });
        m.addSubMenu("Set Bass Groove on Selected Track", productionGrooves(catalog, ProductionReplaceBassBase), hasBassNotes);
        m.addSubMenu("Insert Four-Bar Bass Clip", productionGrooves(catalog, ProductionBassBase), midi);
        using Role = model::production::Role;
        const auto voices = control::productionVoices();
        bool hasProduction = false;
        if (editable)
            for (size_t i = 0; i < ui.song->tracks.size() && ! hasProduction; ++i)
                hasProduction = control::productionTrackRole(*ui.song, static_cast<int>(i)) != Role::None;
        m.addItem(SetProductionKey, "Set Key and Scale...", hasProduction);
        for (const auto role : {Role::Lead, Role::Arpeggio, Role::Atmosphere})
        {
            juce::PopupMenu presets;
            for (size_t i = 0; i < voices.size(); ++i)
                if (voices[i].role == role) presets.addItem(ProductionVoiceBase + static_cast<int>(i),
                    juce::String(std::string(voices[i].name)));
            const bool hasTarget = hasProduction && control::productionVoiceTarget(*ui.song, ui.selectedTrack, role) >= 0;
            m.addSubMenu(juce::String(std::string(model::production::roleName(role))) + " Presets", presets, hasTarget);
        }
        m.addSeparator();
        m.addItem(OpenProductionFolder, "Open Production Presets Folder");
        m.addItem(ReloadProductionPresets, "Reload Production Presets");
    }
    juce::PopupMenu::MenuItemIterator iterator(m, true);
    while (iterator.next())
    {
        auto& item = iterator.getItem();
        const int hint = item.text.indexOf("    (");
        if (hint >= 0)
        {
            item.shortcutKeyDescription = item.text.substring(hint + 5).upToLastOccurrenceOf(")", false, false)
                .replace("Shift+", "⇧").replace("Cmd+", "⌘").replace("Opt+", "⌥");
            item.text = item.text.substring(0, hint);
        }
        switch (item.itemID)
        {
            case ToggleClipDevice: item.shortcutKeyDescription = juce::String::fromUTF8("⇧⇥"); break;
            case ShowClip: item.shortcutKeyDescription = juce::String::fromUTF8("⌥⌘3"); break;
            case ShowDevices: item.shortcutKeyDescription = juce::String::fromUTF8("⌥⌘4"); break;
            case ToggleMixer: item.shortcutKeyDescription = juce::String::fromUTF8("⌥⌘M"); break;
            case ToggleSends: item.shortcutKeyDescription = juce::String::fromUTF8("⌥⌘S"); break;
            case ComputerKeyboard: item.shortcutKeyDescription = "M"; break;
            case SoloTrack: item.shortcutKeyDescription = "S"; break;
            case SplitClip: item.shortcutKeyDescription = juce::String::fromUTF8("⌘E"); break;
            case ArmTrack: item.shortcutKeyDescription = "C"; break;
            case SessionRecord: item.shortcutKeyDescription = juce::String::fromUTF8("⇧⌘F9"); break;
            case FullScreen: item.shortcutKeyDescription = juce::String::fromUTF8("⌃⌘F"); break;
            case FocusControlBar: item.shortcutKeyDescription = juce::String::fromUTF8("⌥0"); break;
            case FocusSession: item.shortcutKeyDescription = juce::String::fromUTF8("⌥1"); break;
            case FocusArrangement: item.shortcutKeyDescription = juce::String::fromUTF8("⌥2"); break;
            case FocusClip: item.shortcutKeyDescription = juce::String::fromUTF8("⌥3"); break;
            case FocusDevices: item.shortcutKeyDescription = juce::String::fromUTF8("⌥4"); break;
            case FocusBrowser: item.shortcutKeyDescription = juce::String::fromUTF8("⌥5"); break;
            default: break;
        }
        if (shortcutsReady_ && shortcuts_.isCustom(item.itemID))
        {
            const auto key = shortcuts_.keyFor(item.itemID);
            item.shortcutKeyDescription = key ? juce::String::fromUTF8(key->glyphs().c_str()) : juce::String();
        }
    }
    return m;
}

void MainWindow::buildShortcutRegistry()
{
    std::vector<ui::ShortcutMap::Command> commands;
    const auto names = getMenuBarNames();
    for (int index = 0; index < names.size(); ++index)
    {
        auto menu = getMenuForIndex(index, names[index]);
        juce::PopupMenu::MenuItemIterator iterator(menu, true);
        while (iterator.next())
        {
            const auto& item = iterator.getItem();
            if (item.itemID <= 0 || item.itemID >= RecentBase || item.subMenu != nullptr || item.text.isEmpty() || commandMenu_.count(item.itemID))
                continue;
            ui::ShortcutMap::Command command;
            command.id = item.itemID;
            command.menu = names[index].toStdString();
            command.name = item.text.toStdString();
            command.defaultKey = ui::KeyCombo::fromGlyphs(item.shortcutKeyDescription.toStdString());
            commandMenu_[item.itemID] = index;
            commands.push_back(std::move(command));
        }
    }
    int withKeys = 0;
    for (const auto& command : commands) withKeys += command.defaultKey ? 1 : 0;
    logf("shortcuts: %d menu commands rebindable, %d with a default key", (int) commands.size(), withKeys);
    shortcuts_.setCommands(std::move(commands));
}

bool MainWindow::commandEnabled(int id)
{
    const auto found = commandMenu_.find(id);
    if (found == commandMenu_.end()) return false;
    auto menu = getMenuForIndex(found->second, getMenuBarNames()[found->second]);
    juce::PopupMenu::MenuItemIterator iterator(menu, true);
    while (iterator.next())
        if (iterator.getItem().itemID == id) return iterator.getItem().isEnabled;
    return false;
}

void MainWindow::menuItemSelected(int itemId, int)
{
    auto& ui = app_.ui();
    if (app_.exporting())
        return; // the export dialog is modal: nothing may edit or play while it renders
    if (ui.preferencesOpen && itemId != Preferences && itemId != AudioSettings && itemId != CheckForUpdates
        && itemId != AboutSonora && itemId != OpenWebsite) return;
    if (itemId >= RecentBase && (size_t) (itemId - RecentBase) < recentMenuFiles_.size())
    {
        const auto file = recentMenuFiles_[(size_t) (itemId - RecentBase)];
        if (file.existsAsFile()) app_.openFile(file);
        return;
    }
    if (itemId >= ProductionNewBase && itemId < ProductionEnd)
    {
        const auto& catalog = app_.control().productionCatalog();
        if (itemId >= ProductionVoiceBase)
        {
            const auto voices = control::productionVoices();
            const auto index = static_cast<size_t>(itemId - ProductionVoiceBase);
            if (index < voices.size()) app_.applyProductionVoice(voices[index].id);
        }
        else if (itemId >= ProductionBassBase)
        {
            const bool replace = itemId >= ProductionReplaceBassBase;
            const auto index = static_cast<size_t>(itemId - (replace ? ProductionReplaceBassBase : ProductionBassBase));
            if (index < catalog.bassPatterns.size()) app_.applyBassGroove(catalog.bassPatterns[index].id, replace);
        }
        else
        {
            const int base = itemId < ProductionMarkersBase ? ProductionNewBase
                           : itemId < ProductionTemplateBase ? ProductionMarkersBase : ProductionTemplateBase;
            const auto index = static_cast<size_t>(itemId - base);
            if (index < catalog.styles.size())
            {
                const auto& style = catalog.styles[index];
                if (base == ProductionNewBase) app_.newProject(&style);
                else app_.addProduction(style.id, base == ProductionMarkersBase);
            }
        }
        return;
    }
    auto key = [this](int ch, bool cmd = false, bool shift = false) {
        return layout_->dispatchKey({.keyCode = ch, .textChar = (uint32_t) ch, .shift = shift, .cmd = cmd});
    };
    switch (itemId)
    {
        case FreezeTrack: app_.renderTrack(ui.selectedTrack, true); break;
        case BounceTrack: app_.renderTrack(ui.selectedTrack, false); break;
        case DeactivateTrack: ui::toggleSelectedTracksDeactivated(ui); break;
        case HideTrack: ui::toggleSelectedTracksHidden(ui); break;
        case StripSilence: if (ui.stripSilence) ui.stripSilence(ui.selectedClipLocation()); break;
        case NextTransient: if (ui.jumpToTransient) ui.jumpToTransient(1); break;
        case PreviousTransient: if (ui.jumpToTransient) ui.jumpToTransient(-1); break;
        case ShowHiddenTracks:
            ui.showHiddenTracks = ! ui.showHiddenTracks;
            if (ui.modelChanged) ui.modelChanged();
            if (ui.requestRepaint) ui.requestRepaint();
            break;
        case BounceNew: app_.renderTrack(ui.selectedTrack, false, true); break;
        case SplitClip: ui::splitArrangementSelection(ui); break;
        case ConsolidateClips: app_.consolidateSelection(); break;
        case ConvertMelody: app_.convertAudioToMidi(ui.selectedClipLocation(), 0); break;
        case ResynthesizeClip: app_.resynthesizeClip(ui.selectedClipLocation()); break;
        case ConvertHarmony: app_.convertAudioToMidi(ui.selectedClipLocation(), 1); break;
        case ConvertDrums: app_.convertAudioToMidi(ui.selectedClipLocation(), 2); break;
        case SliceMidi: app_.convertAudioToMidi(ui.selectedClipLocation(), 3); break;
        case NewProject: app_.newProject(); break;
        case OpenProductionFolder:
        {
            const auto folder = control::productionPresetDirectory();
            if (! folder.createDirectory() || ! folder.startAsProcess())
                ui.statusText = "Could not open the Production Presets folder";
            break;
        }
        case ReloadProductionPresets: app_.reloadProductionPresets(); break;
        case SetProductionKey: app_.productionKeyDialog(); break;
        case OpenFile: app_.openFileDialog(); break;
        case SaveFile: app_.saveFile(); break;
        case SaveFileAs: app_.saveFileAs(); break;
        case SaveCopy: app_.saveCopy(); break;
        case ExportMidiClip: app_.exportMidiClip(); break;
        case CollectAllAndSave: app_.collectAllAndSave(); break;
        case MissingMediaFiles: ui.missingMediaOpen = true; if (ui.requestRepaint) ui.requestRepaint(); break;
        case ExportAudio: if (ui.song != nullptr) ui.openExportPanel(); break;
        case ShareSession: ui.collabOpen = ! ui.collabOpen; if (ui.requestRepaint) ui.requestRepaint(); break;
        case JoinSession: app_.joinSessionDialog(); break;
        case LeaveSession: app_.leaveSession(); break;
        case SessionChat: showChat(! chat_->isVisible()); break;
        case Undo: app_.undo(); break;
        case Redo: app_.redo(); break;
        case DuplicateClip:
            if (key('D', true)) break; // clip, take lane, time selection, else the selected track(s) (MainLayout)
            if (ui.selectedClipUid >= 0 && ui.song && ui.applyEdit) ui::duplicateClipWithAutomation(ui, ui.selectedClipLocation()); // UI-76
            break;
        case DeleteClip:
            if (! key(juce::KeyPress::deleteKey)) ui.deleteSelectedDevice();
            break;
        case Play: if (ui.transport && ui.song) ui::startPlayback(ui); break;
        case Stop: if (ui.transport) ui.transport->stop(); break;
        case Record: if (ui.toggleRecording) ui.toggleRecording(); break;
        case StopAllClips: if (ui.stopAllClips) ui.stopAllClips(); break;
        case Preferences: ui.preferencesOpen = ! ui.preferencesOpen; break;
        case CheckForUpdates: if (updater_) updater_->checkNow(); break;
        case AboutSonora: AboutWindow::show(); break;
        case OpenWebsite: juce::URL(gfx::brand::websiteUrl).launchInDefaultBrowser(); break;
        case AudioSettings: ui.preferencesOpen = true; ui.settingsPage = 3; break;
        case ScanVst3: app_.scanPlugins(false); break;
        case ScanVst3AndAu: app_.scanPlugins(true); break;
        case LoadTheme: app_.loadThemeDialog(); break;
        case EnableMidi: app_.enableAllMidiInputs(); break;
        case MidiClipMap: layout_->keyPressed({.keyCode = 'M', .textChar = 'M', .cmd = true}); break;
        case KeyClipMap: layout_->keyPressed({.keyCode = 'K', .textChar = 'K', .cmd = true}); break;
        case ToggleTakeLanes:
            if (ui.song && ui.selectedTrack >= 0 && ui.selectedTrack < ui.numTracks())
            {
                ui.mainView = ui::MainView::Arrangement;
                const auto found = std::find(ui.unfoldedTakeTracks.begin(), ui.unfoldedTakeTracks.end(), ui.selectedTrack);
                if (found == ui.unfoldedTakeTracks.end()) { ui.unfoldedTakeTracks.push_back(ui.selectedTrack); ui.automationVisible = false; }
                else ui.unfoldedTakeTracks.erase(found);
            }
            break;
        case ShowSession: ui.mainView = ui::MainView::Session; break;
        case ShowArrangement: ui.mainView = ui::MainView::Arrangement; break;
        case InsertMidiClip:
            if (ui.song != nullptr && ui.applyEdit && ui.selectedTrack >= 0 && ui.selectedTrack < ui.numTracks()
                && ui.song->tracks[(size_t) ui.selectedTrack].kind == model::TrackKind::Midi)
            {
                // a one-bar clip at the bar of the play position, like Live's Create > Insert Empty MIDI Clip
                const double bar = ui.song->timeSigNumerator * 4.0 / ui.song->timeSigDenominator;
                const bool session = ui.mainView == ui::MainView::Session;
                const double at = ! session && ui.arrangementSelection.active ? ui.arrangementSelection.start
                                : ! session && ui.transport ? std::floor(ui.transport->positionBeats() / bar) * bar : 0.0;
                const double length = ! session && ui.arrangementSelection.active ? ui.arrangementSelection.end - at : bar;
                model::Clip fresh;
                if (model::makeEmptyMidiClip(*ui.song, at, length, fresh))
                {
                    const int targetTrack = ui.selectedTrack;
                    fresh.colorIndex = ui.trackAt(targetTrack)->colorIndex;
                    std::vector<int> existing;
                    for (const auto& clip : ui.trackAt(targetTrack)->arrangementClips) existing.push_back(clip.uid);
                    if (session)
                    {
                        if (ui.selectedSessionScene < 0 || (size_t) ui.selectedSessionScene >= ui.song->scenes.size()) break;
                        const auto* track = ui.trackAt(ui.selectedTrack);
                        if ((size_t) ui.selectedSessionScene < track->slots.size() && track->slots[(size_t) ui.selectedSessionScene].clip) break;
                        ui.applyEdit(model::setSessionClip(*ui.song, ui.selectedTrack, ui.selectedSessionScene, std::move(fresh)));
                    }
                    else ui.applyEdit(model::insertClip(ui.selectedTrack, fresh, "Insert MIDI Clip"));
                    const auto* track = ui.trackAt(targetTrack);
                    const model::Clip* created = session && (size_t) ui.selectedSessionScene < track->slots.size()
                        && track->slots[(size_t) ui.selectedSessionScene].clip ? &*track->slots[(size_t) ui.selectedSessionScene].clip : nullptr;
                    if (! session)
                        for (const auto& clip : track->arrangementClips)
                            if (std::find(existing.begin(), existing.end(), clip.uid) == existing.end()) { created = &clip; break; }
                    if (created)
                    {
                        ui.selectedClipTrack = targetTrack; ui.selectedClipUid = created->uid;
                        ui.selectedClipScene = session ? ui.selectedSessionScene : -1; ui.selectedTakeLane = -1;
                        ui.detailTab = ui::DetailTab::Clip; ui.detailVisible = true; ui.sessionTrackSelection = false;
                        ui.arrangementSelection = {}; ++ui.clipZoomRequest;
                    }
                }
                else
                    ui.statusText = "Cannot create a MIDI clip: this set has no MIDI clip to copy the format from";
            }
            break;
        case DeleteDevice: ui.deleteSelectedDevice(); break;
        case LoopSelection: layout_->dispatchKey({.keyCode = 'L', .textChar = 'L', .cmd = true}); break;
        case FoldNotes: ui.noteFold = ! ui.noteFold; if (ui.noteFold) ui.scaleFold = false; break;
        case FoldScale: ui.scaleFold = ! ui.scaleFold; if (ui.scaleFold) { ui.scaleHighlight = true; ui.noteFold = false; } break;
        case HighlightScales: ui.scaleHighlight = ! ui.scaleHighlight; break;
        case PianoPreview: ui.pianoPreview = ! ui.pianoPreview; if (! ui.pianoPreview) layout_->releaseMappedKeys(); break;
        case InsertTakeLane: ui::insertEmptyTakeLane(ui); break;
        case InsertScene: if (ui.insertScene) ui.insertScene(); break;
        case CaptureInsertScene: if (ui.captureAndInsertScene) ui.captureAndInsertScene(); break;
        case GroupTracks: if (ui.groupSelectedTracks) ui.groupSelectedTracks(); break;
        case UngroupTracks: if (ui.ungroupSelectedTracks) ui.ungroupSelectedTracks(); break;
        case GroupDevices: if (ui.groupSelectedDevices) ui.groupSelectedDevices(); break;
        case UngroupDevices: if (ui.ungroupSelectedDevice) ui.ungroupSelectedDevice(); break;
        case NarrowGrid: ui::handleGridShortcut(ui.activeGrid(), '1'); if (ui.layoutChanged) ui.layoutChanged(); break;
        case WidenGrid: ui::handleGridShortcut(ui.activeGrid(), '2'); if (ui.layoutChanged) ui.layoutChanged(); break;
        case TripletGrid: ui::handleGridShortcut(ui.activeGrid(), '3'); if (ui.layoutChanged) ui.layoutChanged(); break;
        case SnapToGrid: ui::handleGridShortcut(ui.activeGrid(), '4'); if (ui.layoutChanged) ui.layoutChanged(); break;
        case FixedGrid: ui::handleGridShortcut(ui.activeGrid(), '5'); if (ui.layoutChanged) ui.layoutChanged(); break;
        case ZoomInTime: layout_->dispatchKey({.keyCode = '+', .textChar = '+'}); break;
        case ZoomOutTime: layout_->dispatchKey({.keyCode = '-', .textChar = '-'}); break;
        case ZoomInTrackHeights:
        case ZoomOutTrackHeights:
            ui.mainView = ui::MainView::Arrangement; layout_->layout();
            if (auto* arrangement = findWidget<ui::ArrangementView>(*layout_)) arrangement->zoomAllTrackHeights(itemId == ZoomInTrackHeights ? 1.25 : 0.8);
            break;
        case ToggleBrowser: ui.browserVisible = ! ui.browserVisible; break;
        case ToggleDetail: ui.detailVisible = ! ui.detailVisible; break;
        case CloseWindow: closeButtonPressed(); break;
        case ClearRecent: app_.clearRecentSets(); break;
        case RemoveUnavailable: app_.clearRecentSets(true); break;
        case AddFolder: if (ui.addBrowserFolder) ui.addBrowserFolder(); break;
        case ImportAudio: app_.importAudioDialog(); break;
        case Rename: app_.renameSelection(); break;
        case EditInfoText: app_.editLocatorText(true); break;
        case AddLocator: ui::setOrDeleteLocator(ui); break; // UI-3b: the Set / Del button's command
        case ShowBackups:
        case RevealBackups:
            if (ui.song)
            {
                const auto path = juce::File(ui.song->sourcePath).getParentDirectory().getChildFile("Backup");
                if (path.isDirectory())
                {
                    if (itemId == RevealBackups) path.revealToUser();
                    else { ui.browserVisible = true; layout_->layout(); findWidget<ui::BrowserPanel>(*layout_)->showFolder(path.getFullPathName().toStdString()); }
                }
            }
            break;
        case Quantize: key('U', true); break;
        case QuantizeSettings: key('U', true, true); break;
        case ApplyMidiTool: if (auto* panel = findWidget<ui::ClipControls>(*layout_)) panel->keyPressed({.keyCode = juce::KeyPress::returnKey, .cmd = true}); break;
        case InvertNotes: key('A', true, true); break;
        case SelectAll:
            // UI-78: with a text field focused (browser search), Select All selects its text.
            if (dynamic_cast<ui::PianoRoll*>(layout_->keyboardFocus()) || (layout_->keyboardFocus() && layout_->keyboardFocus()->wantsTextInput())) key('A', true);
            else if (ui.numTracks() > 0) { ui.sessionTrackSelection = true; ui.selectTrack(0, false, false); ui.selectTrack(ui.numTracks() - 1, true, false); }
            break;
        case ToggleClipActive:
            if (dynamic_cast<ui::PianoRoll*>(layout_->keyboardFocus())) { key('0'); break; }
            ui::toggleClipsActive(ui, ui::selectedClipLocations(ui)); // UI-117: every selected clip
            break;
        case SoloTrack:
            if (ui.controls && ui.selectedTrack >= 0 && (size_t) ui.selectedTrack < ui.controls->size())
            { ui::toggleTrackSolo(ui, ui.selectedTrack); }
            break;
        case ArmTrack:
            if (ui.armTrack && ui.controls && ui.selectedTrack >= 0 && (size_t) ui.selectedTrack < ui.controls->size())
                ui.armTrack(ui.selectedTrack, ! (*ui.controls)[(size_t) ui.selectedTrack].armed.load());
            break;
        case InsertAudioTrack: if (ui.insertTrack) ui.insertTrack(false); break;
        case InsertMidiTrack: if (ui.insertTrack) ui.insertTrack(true); break;
        case InsertReturnTrack: if (ui.insertReturnTrack) ui.insertReturnTrack(); break;
        case CaptureMidi: if (ui.captureMidi) ui.captureMidi(); break;
        case CaptureAudio: if (ui.captureAudio) ui.captureAudio(); break;
        case SeparateStems: if (ui.separateStems && ui.selectedClip()) ui.separateStems(ui.selectedClipLocation()); break;
        case ContinuePlayback: if (ui.transport) ui.transport->play(); break;
        case ReturnToStart: if (ui.transport) ui.transport->setPosition(0); break;
        case SessionRecord: if (ui.toggleSessionRecording) ui.toggleSessionRecording(); break;
        case Metronome: if (ui.transport) ui.transport->setMetronome(! ui.transport->metronomeOn()); break;
        case FollowPlayhead: ui.followPlayhead = ! ui.followPlayhead; ui.followPaused = false; break;
        case BackToArrangement: if (ui.backToArrangement) ui.backToArrangement(); break;
        case ToggleViews: ui.mainView = ui.mainView == ui::MainView::Session ? ui::MainView::Arrangement : ui::MainView::Session; break;
        case ToggleClipDevice: ui.detailTab = ui.detailTab == ui::DetailTab::Devices ? ui::DetailTab::Clip : ui::DetailTab::Devices; ui.detailVisible = true; break;
        case ShowClip: layout_->keyPressed({.textChar = '3', .cmd = true, .alt = true}); break;
        case ShowDevices: layout_->keyPressed({.textChar = '4', .cmd = true, .alt = true}); break;
        case FocusClip: layout_->keyPressed({.textChar = '3', .alt = true}); break;
        case FocusDevices: layout_->keyPressed({.textChar = '4', .alt = true}); break;
        case ExpressionEditor: ui.clipMpeVisible = true; ui.clipEnvelopesVisible = false; ui.detailTab = ui::DetailTab::Clip; ui.detailVisible = true; break;
        case ContentEditor: case EnvelopeEditor:
            ui.clipMpeVisible = false; ui.clipEnvelopesVisible = itemId == EnvelopeEditor; ui.detailTab = ui::DetailTab::Clip; ui.detailVisible = true; break;
        case SearchBrowser: case FocusBrowser:
            ui.browserVisible = true; layout_->layout(); findWidget<ui::BrowserPanel>(*layout_)->focusSearch(); break;
        case FocusControlBar: layout_->setKeyboardFocus(findWidget<ui::TopBar>(*layout_)); break;
        case FocusSession: ui.mainView = ui::MainView::Session; layout_->layout(); layout_->setKeyboardFocus(findWidget<ui::SessionView>(*layout_)); break;
        case FocusArrangement: ui.mainView = ui::MainView::Arrangement; layout_->layout(); layout_->setKeyboardFocus(findWidget<ui::ArrangementView>(*layout_)); break;
        case ToggleMixer: ui.mixerVisible = ! ui.mixerVisible; if (ui.layoutChanged) ui.layoutChanged(); break;
        case ToggleIo: ui.ioVisible = ! ui.ioVisible; break;
        case ToggleSends: ui.sendsVisible = ! ui.sendsVisible; if (ui.layoutChanged) ui.layoutChanged(); break;
        case ToggleAutomation: ui.toggleAutomationLane(ui.selectedTrack); ui.mainView = ui::MainView::Arrangement; break;
        case ToggleAllAutomation: ui::AutomationEditor::toggleAllAutomation(ui); break;
        case ShowTrackAutomationOnly: ui::AutomationEditor::toggleTrackAutomationOnly(ui, ui.selectedTrack); break;
        case HideGroupedTracks:
            if (ui.song && ui.applyEdit)
            {
                std::vector<model::EditCommand> commands;
                for (int i = 0; i < ui.numTracks(); ++i)
                    if (ui.song->tracks[(size_t) i].kind == model::TrackKind::Group && ! ui.song->tracks[(size_t) i].folded)
                        commands.push_back(model::setTrackFolded(*ui.song, i, true));
                if (! commands.empty()) ui.applyEdit(model::compose("Hide Grouped Tracks", std::move(commands)));
            }
            break;
        case UnfoldAllGroups:
            if (ui.song && ui.applyEdit)
            {
                std::vector<model::EditCommand> commands;
                for (int i = 0; i < ui.numTracks(); ++i)
                    if (ui.song->tracks[(size_t) i].kind == model::TrackKind::Group && ui.song->tracks[(size_t) i].folded)
                        commands.push_back(model::setTrackFolded(*ui.song, i, false));
                if (! commands.empty()) ui.applyEdit(model::compose("Show All Grouped Tracks", std::move(commands)));
            }
            break;
        case ShowGroupedTrack:
            if (ui.song && ui.applyEdit && ui.selectedTrack >= 0 && ui.selectedTrack < ui.numTracks())
            {
                const auto* selected = ui.trackAt(ui.selectedTrack);
                int id = selected->kind == model::TrackKind::Group ? selected->id : selected->groupId;
                std::vector<model::EditCommand> commands;
                for (int depth = 0; id >= 0 && depth < ui.numTracks(); ++depth)
                {
                    const auto found = std::find_if(ui.song->tracks.begin(), ui.song->tracks.end(), [id](const auto& track) { return track.id == id; });
                    if (found == ui.song->tracks.end()) break;
                    if (found->folded) commands.push_back(model::setTrackFolded(*ui.song, (int) (found - ui.song->tracks.begin()), false));
                    id = found->groupId;
                }
                if (! commands.empty()) ui.applyEdit(model::compose("Show Grouped Track", std::move(commands)));
            }
            break;
        case ZoomUiIn: if (ui.setUiZoom) ui.setUiZoom(ui.uiZoom + 0.1f); break;
        case ZoomUiOut: if (ui.setUiZoom) ui.setUiZoom(ui.uiZoom - 0.1f); break;
        case ZoomUiReset: if (ui.setUiZoom) ui.setUiZoom(1); break;
        case FullScreen: setFullScreen(! isFullScreen()); break;
        case ComputerKeyboard: layout_->releaseMappedKeys(); ui.computerKeyboard = ! ui.computerKeyboard; break;
        case BrowserPreview:
            ui.browserPreviewEnabled = ! ui.browserPreviewEnabled;
            if (! ui.browserPreviewEnabled && ui.previewSample) ui.previewSample("");
            if (ui.layoutChanged) ui.layoutChanged();
            break;
        case EnableSplice: if (ui.spliceSetEnabled) ui.spliceSetEnabled(! ui.splice.enabled); break; // SPL-6
        case DrawMode: ui.drawMode = ! ui.drawMode; break;
        case Overdub: ui.arrangementOverdub = ! ui.arrangementOverdub; if (ui.layoutChanged) ui.layoutChanged(); break;
        case AutomationWrite: if (ui.setAutomationWriteMode) ui.setAutomationWriteMode(! ui.automationWriteMode); break;
        case ClipAutomationAsk: case ClipAutomationAlways: case ClipAutomationLock:
            ui.clipAutomationPolicy = itemId == ClipAutomationAsk ? 0 : itemId == ClipAutomationAlways ? 1 : 2;
            if (ui.setClipAutomationPolicy) ui.setClipAutomationPolicy(ui.clipAutomationPolicy);
            ui.statusText = ui.clipAutomationPolicy == 2 ? "Lock Envelopes: automation stays put when clips move"
                          : ui.clipAutomationPolicy == 1 ? "Automation moves with clips" : "Sonora asks before moving a clip's automation";
            break;
        case TripletLaunchQuant:
            if (ui.song && ui.applyEdit && ui.song->globalQuantisation >= 5 && ui.song->globalQuantisation <= 12)
                ui.applyEdit(model::setGlobalQuantisation(*ui.song, ui.song->globalQuantisation + (ui.song->globalQuantisation % 2 == 0 ? -1 : 1)));
            break;
        case SmallerQuant: case LargerQuant: case ToggleQuant:
            if (ui.song && ui.applyEdit)
            {
                const int current = ui.song->globalQuantisation;
                const int next = itemId == ToggleQuant ? (current == 0 ? 4 : 0)
                                 : current == 0 ? (itemId == SmallerQuant ? 13 : 1)
                                 : std::clamp(current + (itemId == SmallerQuant ? 1 : -1), 1, 13);
                ui.applyEdit(model::setGlobalQuantisation(*ui.song, next));
            }
            break;
        case ReadManual:
        {
            auto guide = juce::File::getSpecialLocation(juce::File::currentApplicationFile).getChildFile("Contents/Resources/UI_GUIDE.md");
            if (! guide.existsAsFile()) // Windows/Linux: Resources/ next to the executable (COM-7)
                guide = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("Resources/UI_GUIDE.md");
            if (! guide.existsAsFile()) guide = juce::File(__FILE__).getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("docs/UI_GUIDE.md");
            if (guide.existsAsFile()) guide.startAsProcess();
            break;
        }
        case ToggleDj: if (app_.ui().toggleDj) app_.ui().toggleDj(); break;
        case ToggleAssistant: toggleAssistant(); break;
        default: break;
    }
    if (itemId == FocusClip || itemId == FocusDevices)
    {
        layout_->layout();
        auto* roll = findWidget<ui::PianoRoll>(*layout_);
        layout_->setKeyboardFocus(itemId == FocusClip && roll ? static_cast<ui::Widget*>(roll) : findWidget<ui::DetailView>(*layout_));
    }
    if (ui.modelChanged)
        ui.modelChanged();
}

} // namespace sonora::app

namespace sonora::app
{
namespace
{
void collectSweepFaces(ui::Widget& w, std::vector<ui::SweepFace*>& found)
{
    if (auto* face = dynamic_cast<ui::SweepFace*>(&w)) found.push_back(face);
    for (const auto& child : w.children()) collectSweepFaces(*child, found);
}
} // namespace

// SONORA_SWEEP_DROP_AUTOTEST="track:/path/to/sample.wav" (PLG-19c, the owner's crash in 0.1.51): 4 s after start puts a
// Sonora Sweep on that (MIDI) track through the Browser's device drop and shows its devices; 2.5 s later releases a
// Browser sample drag over the Sweep face in this window, the way a person drops a sample from the Browser on it, twice
// (the face is rebuilt by the first drop), and logs what the device has ("[sonora] sweep drop:"). Does not save.
void MainWindow::runSweepDropAutotest()
{
    const auto spec = juce::SystemStats::getEnvironmentVariable("SONORA_SWEEP_DROP_AUTOTEST", {});
    if (spec.isEmpty()) return;
    const int track = spec.upToFirstOccurrenceOf(":", false, false).getIntValue();
    const auto path = spec.fromFirstOccurrenceOf(":", false, false).toStdString();
    juce::Component::SafePointer<MainWindow> safe(this);
    juce::Timer::callAfterDelay(4000, [safe, track] {
        if (safe == nullptr || ! safe->app_.ui().dropBrowserItem) return;
        auto& ui = safe->app_.ui();
        ui.selectedTrack = track;
        ui.detailVisible = true;
        ui.detailTab = ui::DetailTab::Devices;
        ui::BrowserDrag device{ui::BrowserDrag::Kind::NativeDevice, "SonoraSweep", "Sonora Sweep"};
        ui.dropBrowserItem(device, track, 0, -1);
        logf("sweep drop: added Sonora Sweep to track %d, \"%s\"", track, ui.statusText.c_str());
    });
    juce::Timer::callAfterDelay(6500, [safe, path] {
        if (safe == nullptr) return;
        for (int round = 1; round <= 2; ++round)
        {
            safe->layout_->layout();
            std::vector<ui::SweepFace*> faces;
            collectSweepFaces(*safe->layout_, faces);
            if (faces.empty()) { logf("sweep drop: no Sonora Sweep face on screen"); return; }
            const auto bounds = faces.front()->boundsInRoot();
            ui::MouseEvent e;
            e.x = bounds.x + bounds.w * 0.25f;
            e.y = bounds.y + bounds.h * 0.5f;
            ui::BrowserDrag sample{ui::BrowserDrag::Kind::Sample, path, juce::File(juce::String::fromUTF8(path.c_str())).getFileNameWithoutExtension().toStdString()};
            safe->app_.ui().browserDrag = sample;
            safe->layout_->dispatchMouseDrag(e);
            safe->layout_->dispatchMouseUp(e); // the drop: a "Load Sample" device edit that rebuilds the chain
            safe->layout_->markDirty();
            logf("sweep drop: drop %d released over the face at %.0f,%.0f, \"%s\"", round, e.x, e.y, safe->app_.ui().statusText.c_str());
        }
        std::vector<ui::SweepFace*> faces;
        collectSweepFaces(*safe->layout_, faces);
        if (faces.empty()) { logf("sweep drop: the face is gone after the drops"); return; }
        auto& sweep = faces.front()->sweep();
        logf("sweep drop: survived; Source %s, sample \"%s\" (%s), undo \"%s\"",
             devices::Sweep::kSourceNames[std::clamp((int) std::lround(sweep.getParameter(devices::Sweep::Source)), 0, devices::Sweep::kSources - 1)],
             sweep.sampleName().c_str(), sweep.hasSample() ? "loaded" : "not loaded",
             safe->app_.ui().undoLabel ? safe->app_.ui().undoLabel().c_str() : "");
    });
}
} // namespace sonora::app
