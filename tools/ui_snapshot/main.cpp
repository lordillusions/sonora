// ui_snapshot — renders the full Sonora UI off-screen (Skia raster) to a PNG.
// The quickest way for a human or an LLM to check visual changes without launching the app.
//
//   ui_snapshot out.png [set.als] [--session] [--set-view] [--track N] [--size 1440x900] [--scale 2] [--bench N [--gpu]]
//                       [--theme "/path/Live Theme.ask"] [--no-browser] [--no-detail]
//                       [--prefs plugins|midi|display|audio|keys|updates] [--zoom 1.25] [--midimap|--keymap] [--clip TRACK] [--clip-index N] [--scene N] [--count-in N]
//                       [--floating-wavetables] [--wavetable-window] [--waveform-zoom FACTOR] [--device-mini] [--add-devices TYPES]
//                       [--wavetable-browser] [--wavetable-preset NAME] [--wavetable-search TEXT]
//                       [--collab share|share-wifi|host|guest|presence] [--play-at BEAT] [--piano-rows PX] [--automation-track N] [--all-automation] [--track-automation-only] [--automation-write]
//                       [--bench N [--gpu] [--warmup N] [--no-sweep|--device-sweep]]
//                       [--native-swap-prompt] [--sampler-zones k|v|s] [--cpu]
// --cpu (UI-82) opens the CPU meter details with synthetic load figures and a per-track cost for the set's tracks.
// Benchmarks exclude 20 warm-up frames by default; --warmup 0 includes first-use work.
//
// --play-at plays the transport from that song beat, or with --clip/--scene from that many beats into the Session clip,
// so playheads (Arrangement, piano roll, sample editor) show.
//
// --collab (COL-5) fills a synthetic session: "share" opens the Collaborate panel before a session (internet chosen, a
// failed share's reason), "share-wifi" with Wi-Fi chosen and two nearby sessions, "host"/"guest" open it during one
// (three people, an invite, a join request), "presence" closes it and draws
// two collaborators' pointers and selections over the Arrangement (or Session with --session). The sessions also show
// COL-9's chat switches (the guest's host turned chat off), an older participant without chat and unread chat lines
// on the top-bar badge.
//
// Sonora Prism editors render docked by default here; --floating-wavetables shows the app's default (a stub in the
// chain) and --wavetable-window renders the floating editor window of the selected track's first Wavetable (UI-27).
// --device-mini (UI-83) folds every Sonora Curve LFO to its mini graph and shows every Prism's mini view (floating);
// --add-devices TYPE[,TYPE...] appends native devices (e.g. SonoraWavetable,SonoraCurveLfo) to the --track's chain.
// --mastering opens Mastering View. Add --monitor curve for demo audio or --master-reference PATH to compare a file.
// --wavetable-browser opens the first Wavetable editor's preset browser (UI-28i); --wavetable-preset marks an installed
// Serum 2 preset as the loaded one (navigation state only: no importer runs here) and --wavetable-search types TEXT into
// the search field through RootWidget::dispatchKey.
//
// --native-swap-prompt (PLG-16) renders only the prompt the app shows after loading the set, as if every Serum 2 and
// LFOTool were missing: its instances, the Sonora devices offered and their note counts. Stdout lists every instance with
// its notes and the peak level the converted device plays (a C3 note through Prism, a 220 Hz tone through Curve LFO).
//
// --browser-packs ROOT (LIB-1) opens Places > Packs with demo rows in every state (downloading, paused, failed, available)
// and, as installed, every pack in ROOT (a pack_tool client --root folder); a following --browser-folder into one of
// them shows its files with their pack tags.
//
// LIB-2: with --browser-category all|sounds|instruments|audio-effects|midi-effects the reference library's device presets are
// indexed as the app does (io::scanDevicePresets; SONORA_REFERENCE_LIBRARY replaces the installed library). Each
// --browser-open LABEL (repeatable, in order) clicks the disclosure triangle of the first list row with that label
// (a device with presets, a preset folder, a heading).
//
// LIB-3: --reveal FILE does Show in Browser on FILE (its folder opens and its row is selected). LIB-4: --similar FILE runs
// Show Similar Files for real (dsp/SoundFeatures over FILE's folder and the one above it, cache in the temp folder), prints
// the ranking to stdout and shows the browser's "Similar to" list; with --clip it is the clip's list (swap hint, header).
// UI-78: --browser-query also works with --similar (it narrows the list).
// LIB-4c: --similar-root DIR (repeatable) searches those folders instead, like the app's library index (set folders left
// out); the first pass describes every file (timed), a second pass reads the cache (timed too).
//
// Without a .als it renders tests/fixtures/minimal_set.xml.

#include "core/AppDataFolder.h"
#include "engine/SoundSimilarity.h"
#include "ui/views/ProFaceWindow.h"
#include "ui/views/PianoRoll.h"
#include "ui/views/DjView.h"
#include "ui/DeviceMenu.h"
#include "devices/DeviceFactory.h"
#include "engine/EngineGraph.h"
#include "engine/AudioEngine.h"
#include "ui/views/MasteringView.h"
#include "ui/views/SonoraMasterFace.h"
#include "engine/MasterMonitor.h"
#include "engine/AudioFileFormats.h"
#include "engine/SampleCache.h"
#include "engine/PeakCache.h"
#include "engine/Transport.h"
#include "gfx/MetalRenderer.h"
#include "gfx/SkiaCanvasComponent.h"
#include "include/core/SkCanvas.h"
#include "gfx/Brand.h"
#include "gfx/Fonts.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"
#include "include/core/SkString.h"
#include "io/als/AlsReader.h"
#include "io/als/MediaSearch.h"
#include "midi/MappingStore.h"
#include "midi/MidiManager.h"
#include "plugins/NativeReplacement.h"
#include "plugins/PluginHost.h"
#include "ui/SetView.h"
#include "ui/Shortcuts.h"
#include "ui/views/MainLayout.h"
#include "ui/views/SamplerFace.h"
#include "core/Edit.h"
#include "ui/views/ArrangementView.h"
#include "ui/views/AutomationEditor.h"
#include "ui/views/ClipControls.h"
#include "ui/views/DetailView.h"
#include "ui/views/DeviceFace.h"
#include "ui/views/ResynthEditor.h"
#include "ui/views/CurveLfoEditor.h"
#include "ui/views/BrowserPanel.h"
#include "io/als/DevicePresets.h"
#include "packs/PackLibrary.h"
#include "ui/views/MonitorPanel.h"
#include "ui/views/PreferencesPanel.h"
#include "ui/views/WavetableWindowView.h"
#include "ui/views/WavetableEditor.h"
#include "plugins/SerumLibrary.h"
#include "ui/TrackMenu.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>

#include <juce_core/juce_core.h>

#include <cmath>
#include <optional>
#include <cstdio>
#include <string>

using namespace sonora;

namespace
{
ui::WavetableEditor* firstWavetableEditor(ui::Widget& widget)
{
    if (auto* editor = dynamic_cast<ui::WavetableEditor*>(&widget)) return editor;
    for (const auto& child : widget.children())
        if (auto* found = firstWavetableEditor(*child)) return found;
    return nullptr;
}
// UI-28i: the preset browser state for a snapshot. False when no editor is shown.
bool openWavetableBrowser(ui::RootWidget& root, ui::UiContext& ctx, const std::string& preset, const std::string& search)
{
    auto* editor = firstWavetableEditor(root);
    if (editor == nullptr) return false;
    if (! preset.empty())
    {
        ctx.importWavetablePreset = [](int, int, const std::string&, int, int) {};
        for (const auto& item : plugins::serumLibrary("Presets"))
            if (item.name == preset) { editor->loadLibraryPreset(item.path); break; }
    }
    editor->openPresetBrowser();
    for (const char c : search)
    {
        ui::KeyEvent key; key.keyCode = (unsigned char) c; key.textChar = (unsigned char) c;
        root.dispatchKey(key);
    }
    root.layout();
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    int benchFrames = 0, monitorView = -1;
    bool benchGpu = false, benchSweep = true, benchDevices = false;
    int benchWarmup = 20;
    bool wavetableWindow = false, wavetableBrowser = false;
    bool mixCheck = false, masterTools = false, mixReady = false;
    std::string mixChannels;
    int heavyPassage = -1, mixPassages = 0;
    int masterModule = -1;
    std::string proWindow; // --pro-window TYPE: that ProFace device of the selected track in its own window
    std::string wavetablePreset, wavetableSearch;
    bool trackMenu = false, arrangementMenu = false, nativeSwapPrompt = false, nativeSwap = false;
    std::string deviceMenu; // --device-menu TRACK:PATH
    std::string addDevices; // --add-devices TYPE[,TYPE...]
    double deviceDemoBeats = 0;
    std::string collabMode;
    bool cpuDetails = false;
    std::string missingMode;               // LIB-6: alert | open
    std::vector<std::string> missingRoots; // --missing-search DIR (repeatable): run the real search first
    float fileDragX = -1, fileDragY = -1;
    std::vector<std::string> fileDragPaths;
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ui_snapshot out.png [set.als] [--session] [--track N] [--size WxH] [--scale S]"
                             " [--theme file.ask] [--no-browser] [--no-detail] [--envelopes] [--controller INDEX] [--recording TRACK:SCENE:PHASE]\n");
        return 2;
    }

    if (std::string(argv[1]) == "--font-report")
    {
        const float size = ui::Theme{}.metrics.fontSize;
        for (bool bold : {false, true})
        {
            const auto font = gfx::uiFont(size, bold);
            SkString family; font.getTypeface()->getFamilyName(&family);
            SkFontMetrics metrics; font.getMetrics(&metrics);
            std::printf("%s: %s weight=%d cap=%.2f x-height=%.2f Group=%.2f\n", bold ? "Emphasis" : "Regular",
                        family.c_str(), font.getTypeface()->fontStyle().weight(), (double) metrics.fCapHeight,
                        (double) metrics.fXHeight, (double) gfx::measureText("Group", size, bold));
        }
        return 0;
    }

    std::string out = argv[1];
    std::string als = SONORA_DEFAULT_FIXTURE;
    int width = 1440, height = 900;
    float scale = 2.0f, deviceScroll = -1;
    int devicePage = -1, deviceSection = -1;
    std::string rackView; // UI-66: --rack-view letters for the selected track's racks
    std::string samplerZones; // DEV-14b: --sampler-zones k|v|s opens the selected track's Sampler zone editor on that tab
    ui::UiContext ctx;
    juce::CriticalSection djLock;
    engine::DjMixer dj(djLock);
    ctx.dj = &dj;
    std::vector<std::string> djFiles;
    std::string masterReference;
    bool toolbarTip = false;
    bool djMix = false;
    midi::MidiManager mappingInput; // no hardware ports opened by the snapshot tool
    ctx.midi = &mappingInput;
    int prefsTab = 0;
    int midiTool = -1;
    int clipTrack = -1;
    int clipScene = -1, takeLane = -1;
    int clipIndex = 0; // --clip-index: which Arrangement clip of the --clip track (UI-71)
    double playAt = -1;
    float pianoRows = 0; // piano roll row height (vertical zoom), 0 = default
    std::string browserFolder;
    std::string regionDrag;
    int browserCategory = -1, browserSelection = -1;
    std::string browserQuery, browserPacks;
    bool browserSplice = false;
    std::string revealPath, similarPath; // LIB-3 / LIB-4
    std::vector<std::string> similarRoots; // LIB-4c
    std::vector<std::string> browserOpen;
    ui::BrowserTags::Tags browserFilters;
    std::vector<int> selectedTracks;
    bool setView = false;
    bool allAutomation = false; // UI-65: Shift+A, every automated parameter in its own lane
    bool trackAutomationOnly = false; // UI-88: Opt+Shift+A, the --track's automation only
    struct RecordingState { int track = -1, scene = -1, phase = 0; };
    std::vector<RecordingState> recordingStates;

    std::optional<ui::UiContext::TimeSelection> timeSelect; // --time-select
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--track-menu") trackMenu = true;
        else if (a == "--device-menu") deviceMenu = next();
        else if (a == "--native-swap-prompt") nativeSwapPrompt = true;
        else if (a == "--native-swap") nativeSwap = true; // PLG-16: Replace All as if every Serum 2 / LFOTool were missing
        else if (a == "--arrangement-menu") arrangementMenu = true;
        else if (a == "--fold-scale") { ctx.scaleFold = ctx.scaleHighlight = true; }
        else if (a == "--dj-mix") { djMix = true; ctx.djVisible = true; }
        else if (a == "--dj") ctx.djVisible = true;
        else if (a == "--dark") ctx.theme.useBuiltin(true);
        else if (a == "--toolbar-tip") toolbarTip = true;
        else if (a == "--master-tools") ctx.mastering = masterTools = true;
        else if (a == "--mix-ready") ctx.mastering = mixReady = true;
        else if (a == "--mix-channels") { ctx.mastering = mixCheck = true; mixChannels = next(); }
        else if (a == "--mix-check") ctx.mastering = mixCheck = true;
        else if (a == "--master-module") masterModule = std::stoi(next());
        else if (a == "--mastering") ctx.mastering = true;
        else if (a == "--master-reference") { ctx.mastering = masterTools = true; masterReference = next(); }
        else if (a == "--dj-file") { ctx.djVisible = true; djFiles.push_back(next()); }
        else if (a == "--session")
            ctx.mainView = ui::MainView::Session;
        else if (a == "--set-view") setView = true; // UI-57: the view the set was saved with (like the app)
        else if (a == "--mpe") ctx.clipMpeVisible = true;
        else if (a == "--midi-tool") midiTool = std::stoi(next());
        else if (a == "--fold-notes") ctx.noteFold = true;
        else if (a == "--highlight-scale") ctx.scaleHighlight = true;
        else if (a == "--envelopes")
            ctx.clipEnvelopesVisible = true;
        else if (a == "--controller")
            ctx.clipEnvelopeController = std::stoi(next());
        else if (a == "--recording")
        {
            RecordingState state;
            if (std::sscanf(next().c_str(), "%d:%d:%d", &state.track, &state.scene, &state.phase) != 3
                || state.track < 0 || state.scene < 0 || state.phase < 1 || state.phase > 4)
            { std::fprintf(stderr, "--recording needs TRACK:SCENE:PHASE (phase 1..4)\n"); return 2; }
            recordingStates.push_back(state);
        }
        else if (a == "--automation")
            ctx.automationVisible = true;
        else if (a == "--automation-write") // UI-77: Automation Write mode's orange controls
            ctx.automationWriteMode = true;
        else if (a == "--all-automation")
            allAutomation = true;
        else if (a == "--track-automation-only") // UI-88: after --all-automation, the others hide
            trackAutomationOnly = true;
        else if (a == "--automation-track") // one track's automation lane, as the A key shows it (UI-46)
        {
            ctx.automationVisible = true;
            ctx.automationTracks.push_back(std::stoi(next()));
        }
        else if (a == "--takes")
            ctx.unfoldedTakeTracks.push_back(std::stoi(next()));
        else if (a == "--take-lane")
            takeLane = std::stoi(next());
        else if (a == "--count-in")
            ctx.countInBars = std::stoi(next());
        else if (a == "--track")
            ctx.selectedTrack = std::stoi(next());
        else if (a == "--select-tracks")
            for (const auto& index : juce::StringArray::fromTokens(juce::String(next()), ",", ""))
                selectedTracks.push_back(index.getIntValue());
        else if (a == "--size")
            std::sscanf(next().c_str(), "%dx%d", &width, &height);
        else if (a == "--scale")
            scale = std::stof(next());
        else if (a == "--theme")
        {
            if (! ctx.theme.loadAsk(next()))
                std::fprintf(stderr, "warning: could not load theme\n");
        }
        else if (a == "--file-drag") // X:Y:PATH[,PATH...] Finder drag hovering at root coordinates (not dropped)
        {
            const auto value = juce::String(next());
            fileDragX = value.upToFirstOccurrenceOf(":", false, false).getFloatValue();
            const auto rest = value.fromFirstOccurrenceOf(":", false, false);
            fileDragY = rest.upToFirstOccurrenceOf(":", false, false).getFloatValue();
            for (const auto& path : juce::StringArray::fromTokens(rest.fromFirstOccurrenceOf(":", false, false), ",", ""))
                fileDragPaths.push_back(path.toStdString());
        }
        else if (a == "--browser-folder")
            browserFolder = next();
        else if (a == "--browser-width")
            ctx.theme.metrics.browserWidth = std::stof(next());
        else if (a == "--browser-filter")
        {
            const auto value = next(); const auto separator = value.find(':');
            if (separator == std::string::npos) { std::fprintf(stderr, "--browser-filter needs Group:Value\n"); return 2; }
            browserFilters.push_back({value.substr(0, separator), value.substr(separator + 1)});
        }
        else if (a == "--browser-category")
        {
            // A category name (all, drums, instruments, audio-effects, midi-effects, plug-ins, packs), or the numbers
            // 2..6 = Drums..Plug-ins this option took before All was added (UI-64).
            const auto name = juce::String(next()).toLowerCase().replaceCharacter(' ', '-');
            using B = ui::BrowserPanel;
            const std::map<juce::String, int> names{{"all", B::AllItems}, {"sounds", B::Sounds}, {"drums", B::Drums}, {"instruments", B::Instruments},
                {"audio-effects", B::AudioEffects}, {"midi-effects", B::MidiEffects}, {"plug-ins", B::PlugIns}, {"plugins", B::PlugIns},
                {"packs", B::Packs}};
            if (const auto found = names.find(name); found != names.end()) browserCategory = found->second;
            else if (name.containsOnly("0123456789")) browserCategory = std::clamp(name.getIntValue(), 2, 6) + 1;
            else { std::fprintf(stderr, "--browser-category: unknown category %s\n", name.toRawUTF8()); return 2; }
        }
        else if (a == "--browser-select")
            browserSelection = std::stoi(next());
        else if (a == "--browser-query")
            browserQuery = next();
        else if (a == "--reveal")
            revealPath = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String(next())).getFullPathName().toStdString();
        else if (a == "--similar-root")
            similarRoots.push_back(juce::File::getCurrentWorkingDirectory().getChildFile(juce::String(next())).getFullPathName().toStdString());
        else if (a == "--similar")
            similarPath = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String(next())).getFullPathName().toStdString();
        else if (a == "--browser-open")
            browserOpen.push_back(next());
        else if (a == "--browser-packs")
            browserPacks = next();
        else if (a == "--browser-splice") // SPL-3: demo the Splice section (no network)
            browserSplice = true;
        else if (a == "--rack-chain")
            ctx.selectedRackChain = std::stoi(next());
        else if (a == "--no-browser")
            ctx.browserVisible = false;
        else if (a == "--no-mixer")
            ctx.mixerVisible = false;
        else if (a == "--no-sends")
            ctx.sendsVisible = false;
        else if (a == "--sampler-zones")
            samplerZones = next();
        else if (a == "--rack-view") // UI-66: m macros, c chain list, k/v/s Key/Vel/Chain zones, d chain devices, p Map mode
            rackView = next();
        else if (a == "--device-scroll")
            deviceScroll = std::stof(next());
        else if (a == "--device-page") // PAGE[:SECTION]: page (and section tab) of compact device faces, e.g. Simpler Controls = 1
        {
            const auto value = next();
            devicePage = std::stoi(value);
            if (const auto colon = value.find(':'); colon != std::string::npos) deviceSection = std::stoi(value.substr(colon + 1));
        }
        else if (a == "--no-detail")
            ctx.detailVisible = false;
        else if (a == "--lane-height")
            ctx.theme.metrics.arrangementLaneHeight = std::stof(next());
        else if (a == "--waveform-zoom")
        {
            ctx.waveformZoom = std::clamp(std::stof(next()), 0.01f, 100.0f);
            ctx.waveformZoomEnabled = true;
        }
        else if (a == "--detail-height") // taller detail view, to review panels that normally scroll
            ctx.theme.metrics.detailHeight = std::stof(next());
        else if (a == "--prefs")
        {
            const std::string tab = next();
            prefsTab = tab == "midi" ? 1 : tab == "display" ? 2 : tab == "audio" ? 3 : tab == "theme" ? 4
                       : tab == "files" ? 5 : tab == "library" ? 6 : tab == "record" ? 7 : tab == "keys" ? 8 : tab == "updates" ? 9 : 0;
            ctx.preferencesOpen = true;
        }
        else if (a == "--clip") // show the piano roll for the first clip of that track
        {
            clipTrack = std::stoi(next());
            ctx.detailTab = ui::DetailTab::Clip;
        }
        else if (a == "--scene")
            clipScene = std::stoi(next());
        else if (a == "--time-select") // FIRST:LAST:START:END Arrangement time selection (tracks, beats); with --clip: UI-93
        {
            int first = 0, last = 0; double start = 0, end = 0;
            if (std::sscanf(next().c_str(), "%d:%d:%lf:%lf", &first, &last, &start, &end) != 4 || end <= start)
            { std::fprintf(stderr, "--time-select needs FIRST:LAST:START:END\n"); return 2; }
            timeSelect = ui::UiContext::TimeSelection{true, start, end, first, last}; // applied after the first layout
        }
        else if (a == "--clip-index") // with --clip: the Nth Arrangement clip of that track instead of the first
            clipIndex = std::max(0, std::stoi(next()));
        else if (a == "--play-at")
            playAt = std::stod(next());
        else if (a == "--piano-rows")
            pianoRows = std::stof(next());
        else if (a == "--midimap")
            ctx.midiMapMode = true;
        else if (a == "--floating-wavetables")
            ctx.wavetableFloatingDefault = true;
        else if (a == "--pro-window")
            proWindow = next();
        else if (a == "--wavetable-window")
            wavetableWindow = ctx.wavetableFloatingDefault = true;
        else if (a == "--device-mini") // UI-83: Curve LFO folded to its graph, Prism floating with its mini view in the chain
            ctx.deviceMinimizedDefault = ctx.wavetableFloatingDefault = true;
        else if (a == "--add-devices") // UI-83: TYPE[,TYPE...] native devices appended to the --track's chain
            addDevices = next();
        else if (a == "--wavetable-browser")
            wavetableBrowser = true;
        else if (a == "--wavetable-preset")
            wavetablePreset = next();
        else if (a == "--wavetable-search")
            wavetableSearch = next();
        else if (a == "--keymap")
            ctx.keyMapMode = true;
        else if (a == "--scroll") // arrangement scroll position in beats
            ctx.scrollBeats = std::stod(next());
        else if (a == "--region-drag") // start:end:firstTrack:lastTrack:beatDelta:trackOffset (uncommitted preview)
            regionDrag = next();
        else if (a == "--ppb") // arrangement zoom in pixels per beat
            ctx.pixelsPerBeat = std::stod(next());
        else if (a == "--zoom")
            ctx.uiZoom = std::stof(next());
        else if (a == "--bench") // time N frames through a horizontal zoom sweep instead of writing a picture
            benchFrames = std::stoi(next());
        else if (a == "--warmup") // exclude sample decoding / first-use shaders from steady-state timings
            benchWarmup = std::max(0, std::stoi(next()));
        else if (a == "--device-sweep") // navigate the bottom chain instead of zooming the Arrangement
            benchDevices = true;
        else if (a == "--gpu") // with --bench: render through Skia/Metal off-screen like the app, not the CPU raster
            benchGpu = true;
        else if (a == "--no-sweep") // with --bench: keep the starting zoom/scroll (a repaint during playback)
            benchSweep = false;
        else if (a == "--collab")
            collabMode = next();
        else if (a == "--cpu")
            cpuDetails = true;
        else if (a == "--missing") // LIB-6: the set's real missing files: alert (status bar) | open (Missing Media Files view)
            missingMode = next();
        else if (a == "--missing-search") // with --missing: search this folder first and show the results as found
            missingRoots.push_back(next());
        else if (a == "--export") // Export dialog: idle | mp3 | ogg | running | tail | cancelling | done | failed
        {
            const auto phase = next();
            ctx.exportOpen = true;
            if (const auto format = engine::exportFormatFor(phase))
                ctx.exportSettings.format = *format;
            const bool bounce = phase == "tail" || phase == "cancelling";
            ctx.exportState.phase = (phase == "running" || bounce) ? ui::ExportState::Phase::Running : phase == "done" ? ui::ExportState::Phase::Done
                                    : phase == "failed" ? ui::ExportState::Phase::Failed : ui::ExportState::Phase::Idle;
            ctx.exportState.progress = bounce ? .735f : .42f;
            if (phase == "failed") ctx.exportState.message = "Cannot write /Volumes/Backup/mix.wav (disk full?)";
            if (bounce)
            {
                ctx.exportState.message = "Bounce to New Track";
                ctx.exportState.detail = "Rendering effect tail   5.6 s";
                ctx.exportState.cancelling = phase == "cancelling";
            }
            ctx.exportState.files = {"/Users/me/Music/Song.wav"};
            ctx.exportState.integratedLufs = -9.8f; ctx.exportState.loudnessRange = 6.4f;
            ctx.exportState.truePeakDb = -0.4f; ctx.exportState.samplePeakDb = -0.9f; ctx.exportState.seconds = 186.5;
            ctx.startExport = [](const ui::ExportSettings&) {};
        }
        else if (a == "--device-demo") // play BEATS of a demo pad through every native device first (scopes, meters, playheads)
            deviceDemoBeats = std::stod(next());
        else if (a == "--monitor") // Monitor tab with demo audio: bars | curve | scope
        {
            const auto view = next();
            monitorView = view == "scope" ? 2 : view == "curve" ? 1 : 0;
        }
        else
            als = a;
    }

    auto loaded = io::loadAls(juce::File(juce::String::fromUTF8(als.c_str())));
    if (! loaded)
    {
        std::fprintf(stderr, "error: %s\n", loaded.error.c_str());
        return 1;
    }
    if (nativeSwapPrompt)
    {
        const auto found = plugins::findNativeReplacements(*loaded.song, [](const model::Device&) { return false; });
        for (const auto& r : found)
        {
            // The converted device must play: one second of C3 (Prism) or of a 220 Hz tone through Curve LFO, peak in dB.
            float peak = 0;
            if (auto device = devices::createNative(r.device))
            {
                device->prepare(48000.0, 512);
                juce::AudioBuffer<float> block(2, 512);
                for (int done = 0; done < 48000; done += 512)
                {
                    juce::MidiBuffer midi;
                    if (done == 0) midi.addEvent(juce::MidiMessage::noteOn(1, 48, (juce::uint8) 100), 0);
                    block.clear();
                    if (r.alternative == plugins::NativeAlternative::CurveLfo)
                        for (int i = 0; i < 512; ++i)
                            for (int channel = 0; channel < 2; ++channel)
                                block.setSample(channel, i, 0.5f * (float) std::sin(2 * 3.14159265 * 220 * (done + i) / 48000.0));
                    device->process(block, midi);
                    peak = std::max(peak, block.getMagnitude(0, 512));
                }
            }
            std::printf("%s: %s -> %s, plays at %.1f dBFS\n", r.trackName.c_str(), r.pluginName.c_str(),
                        plugins::nativeAlternativeName(r.alternative), (double) juce::Decibels::gainToDecibels(peak, -120.0f));
            for (const auto& note : r.notes) std::printf("    %s\n", note.c_str());
        }
        if (found.empty()) { std::fprintf(stderr, "no Serum 2 or LFOTool instances to offer\n"); return 1; }
        const auto offer = plugins::describeNativeReplacements(found);
        gfx::brand::PromptState prompt; // as AppController::showNativeReplacementOffer builds it
        prompt.title = offer.title;
        prompt.message = offer.message;
        prompt.buttons = {{found.size() == 1 ? "Replace" : "Replace All", true, false}, {"Keep", false, false}};
        prompt.focused = 0;
        const float h = gfx::brand::promptHeight(prompt);
        auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul((int) (gfx::brand::promptWidth * scale), (int) (h * scale)));
        if (! surface) return 1;
        surface->getCanvas()->scale(scale, scale);
        gfx::brand::drawPrompt(*surface->getCanvas(), gfx::brand::promptWidth, h, prompt);
        SkPixmap pixmap;
        SkFILEWStream stream(out.c_str());
        if (! surface->peekPixels(&pixmap) || ! stream.isValid() || ! SkPngEncoder::Encode(&stream, pixmap, {})) return 1;
        std::printf("wrote native swap prompt %s (%zu instances)\n", out.c_str(), found.size());
        return 0;
    }
    if (nativeSwap)
    {
        // The app's Replace All: the same conversion and edit, then the snapshot shows the swapped set. Prints what
        // each Sonora device received: every parameter that differs from the device's defaults, and the notes.
        const auto found = plugins::findNativeReplacements(*loaded.song, [](const model::Device&) { return false; });
        for (const auto& r : found)
        {
            const auto defaults = devices::nativeDeviceModel(r.device.type);
            std::printf("%s: %s -> %s \"%s\"%s\n", r.trackName.c_str(), r.pluginName.c_str(), plugins::nativeAlternativeName(r.alternative),
                        r.device.displayName.c_str(), r.device.nativeContent ? " (source state kept)" : "");
            int changed = 0;
            std::string line;
            for (size_t i = 0; i < r.device.parameters.size() && i < defaults.parameters.size(); ++i)
                if (std::abs(r.device.parameters[i].value - defaults.parameters[i].value) > 1e-6)
                {
                    ++changed;
                    char item[160];
                    std::snprintf(item, sizeof item, " %s=%.4g", r.device.parameters[i].path.c_str(), r.device.parameters[i].value);
                    line += item;
                }
            std::printf("    %d of %zu parameters differ from the defaults:%s\n", changed, r.device.parameters.size(), line.c_str());
            if (r.alternative == plugins::NativeAlternative::CurveLfo)
                if (auto device = devices::createNative(r.device))
                {
                    // Gain over DC 0.5 while the song plays from beat 0 at 120 BPM, every 250 samples for one second
                    // (compare with the plug-in through fx_render --tempo 120).
                    device->prepare(48000.0, 250);
                    devices::HostInfo host;
                    host.playing = true;
                    host.sampleRate = 48000.0;
                    juce::AudioBuffer<float> block(2, 250);
                    std::string envelope;
                    for (int done = 0; done < 48000; done += 250)
                    {
                        host.beats = done / 48000.0 * 2.0;
                        device->setHostInfo(host);
                        for (int channel = 0; channel < 2; ++channel)
                            for (int i = 0; i < 250; ++i) block.setSample(channel, i, 0.5f);
                        juce::MidiBuffer midi;
                        device->process(block, midi);
                        char value[16];
                        std::snprintf(value, sizeof value, " %.3f", (double) block.getSample(0, 0) / 0.5);
                        envelope += value;
                    }
                    std::printf("    envelope:%s\n", envelope.c_str());
                }
            for (const auto& note : r.notes) std::printf("    note: %s\n", note.c_str());
        }
        if (auto command = plugins::replaceWithNative(*loaded.song, found); command.apply) command.apply(*loaded.song);
    }
    if (! addDevices.empty()) // UI-83: native devices appended to the selected track's chain (e.g. Prism + Curve LFO)
        if (auto* track = model::trackAt(*loaded.song, ctx.selectedTrack))
            for (const auto& type : juce::StringArray::fromTokens(juce::String(addDevices), ",", ""))
            {
                auto device = devices::nativeDeviceModel(type.toStdString());
                model::allocateDeviceIds(*loaded.song, device);
                track->devices.push_back(std::move(device));
            }
    for (int track : selectedTracks)
        if (track >= 0 && (size_t) track < loaded.song->tracks.size())
        {
            if (ctx.trackSelection.empty()) ctx.selectedTrack = track;
            ctx.trackSelection.insert(track);
            ctx.sessionTrackSelection = true;
        }

    // Headless graph: native devices are real (knobs show values), plugins are skipped.
    engine::SampleCache samples;
    devices::BuildContext bctx;
    auto graph = engine::buildGraph(*loaded.song, bctx, samples);
    graph.graph->prepare(48000.0, 512);
    if (deviceDemoBeats > 0)
    {
        const double tempo = loaded.song->tempo > 0 ? loaded.song->tempo : 120.0, start = loaded.song->currentTime;
        const int total = (int) (deviceDemoBeats * 60.0 / tempo * 48000.0);
        juce::AudioBuffer<float> block(2, 512);
        juce::MidiBuffer midi;
        for (auto& node : graph.graph->nodes)
            for (auto* device : node.processorForModelDevice)
            {
                if (device == nullptr) continue;
                for (int done = 0; done < total; done += 512)
                {
                    for (int i = 0; i < 512; ++i)
                    {
                        const double t = (done + i) / 48000.0;
                        const double pulse = 0.75 + 0.25 * std::cos(2 * 3.14159265 * t * tempo / 60.0 * 2);
                        const float v = (float) (0.3 * pulse * (std::sin(2 * 3.14159265 * 110 * t) + 0.6 * std::sin(2 * 3.14159265 * 164.8 * t)
                                                                + 0.4 * std::sin(2 * 3.14159265 * 220.5 * t)));
                        block.setSample(0, i, v); block.setSample(1, i, v);
                    }
                    midi.clear();
                    device->setHostInfo({tempo, start + done / 48000.0 * tempo / 60.0, true, 48000.0});
                    device->process(block, midi);
                }
            }
    }

    engine::Transport transport;
    transport.setTempo(loaded.song->tempo);
    transport.setTimeSignature(loaded.song->timeSigNumerator, loaded.song->timeSigDenominator);
    transport.setLoop(loaded.song->loopOn, loaded.song->loopStart, loaded.song->loopLength);
    transport.setPosition(loaded.song->currentTime);
    transport.beginBlock(); // apply the seek

    engine::PeakCache peaks(samples); // synchronous: the snapshot must show finished waveforms
    ctx.peaks = [&](const model::Clip& clip) { return peaks.request(*loaded.song, clip); };
    ctx.song = loaded.song.get();
    // DEV-14b: view leaves (the Sampler's tab and zone editor) go straight into the loaded set, as in the app.
    ctx.setDeviceViewValue = [song = loaded.song.get()](int track, int device, int chain, int child, const std::string& key, double value) {
        auto* t = model::trackAt(*song, track);
        if (! t || device < 0 || (size_t) device >= t->devices.size()) return;
        auto* d = &t->devices[(size_t) device];
        if (chain >= 0)
        {
            if ((size_t) chain >= d->chains.size() || child < 0 || (size_t) child >= d->chains[(size_t) chain].devices.size()) return;
            d = &d->chains[(size_t) chain].devices[(size_t) child];
        }
        d->plain[key] = value;
    };
    ctx.transport = &transport;
    ctx.controls = graph.graph->controls;
    ctx.graph = graph.graph.get();
    ctx.buildLog = graph.log;
    if (setView) ui::applySetView(ctx);
    if (allAutomation) ui::AutomationEditor::toggleAllAutomation(ctx);
    if (trackAutomationOnly) ui::AutomationEditor::toggleTrackAutomationOnly(ctx, ctx.selectedTrack);
    if (! deviceMenu.empty())
    {
        // PLG-16f: the device title menu of track N's device at PATH ("N:0" top level, "N:0.1.2" a rack's child).
        const auto colon = deviceMenu.find(':');
        const int track = std::atoi(deviceMenu.substr(0, colon).c_str());
        std::vector<int> path;
        for (const auto& part : juce::StringArray::fromTokens(juce::String(deviceMenu.substr(colon + 1)), ".", ""))
            path.push_back(part.getIntValue());
        ctx.applyEdit = [](model::EditCommand) {};
        auto image = ui::renderDeviceMenuPreview(ctx, track, path, scale);
        juce::FileOutputStream stream{juce::File(juce::String(out))};
        stream.setPosition(0); stream.truncate();
        if (! stream.openedOk() || ! juce::PNGImageFormat().writeImageToStream(image, stream)) return 1;
        for (const auto& action : ui::deviceContextActions(ctx, track, path))
            std::printf("  %s%s\n", action.label.empty() ? "----" : action.label.c_str(), action.enabled || action.label.empty() ? "" : " (disabled)");
        std::printf("wrote device menu preview %s\n", out.c_str());
        return 0;
    }
    if (trackMenu)
    {
        ctx.applyEdit = [](model::EditCommand) {};
        ctx.duplicateSelectedTracks = [] {};
        ctx.deleteSelectedTracks = [] {};
        ctx.renderTrack = [](int, bool, bool) {};
        ctx.consolidateSelection = [] {};
        ctx.convertAudioToMidi = [](const auto&, int) {};
        ctx.insertTrack = [](bool) {};
        ctx.renameSelection = [] {};
        ctx.groupSelectedTracks = [] {};
        auto image = ui::renderTrackMenuPreview(ctx, scale);
        juce::FileOutputStream stream{juce::File(juce::String(out))};
        stream.setPosition(0); stream.truncate();
        if (! stream.openedOk() || ! juce::PNGImageFormat().writeImageToStream(image, stream)) return 1;
        std::printf("wrote track menu preview %s\n", out.c_str());
        return 0;
    }
    ctx.statusText = "Snapshot of " + juce::File(juce::String::fromUTF8(als.c_str())).getFileName().toStdString();
    ctx.projectFiles = {als};
    if (browserCategory == ui::BrowserPanel::AllItems
        || (browserCategory >= ui::BrowserPanel::Sounds && browserCategory <= ui::BrowserPanel::MidiEffects))
    {
        const auto userLibrary = juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("Ableton/User Library");
        for (const auto& p : io::scanDevicePresets(io::presetLibraries(userLibrary.getFullPathName().toStdString(), {})))
            ctx.devicePresets.push_back({p.path, p.name, p.folder, p.deviceTag, p.deviceName});
        std::printf("device presets: %zu\n", ctx.devicePresets.size());
    }
    if (browserCategory == ui::BrowserPanel::PlugIns || browserCategory == ui::BrowserPanel::AllItems)
    {
        plugins::PluginHost host; host.loadCache();
        for (const auto& p : host.knownPlugins().getTypes())
            ctx.browserPlugins.push_back({p.name.toStdString(), p.createIdentifierString().toStdString(),
                                           p.manufacturerName.toStdString(), p.pluginFormatName.toStdString(), p.isInstrument, p.category.toStdString()});
    }
    if (const auto* track = ctx.trackAt(ctx.selectedTrack))
        for (const auto& d : track->devices) if (d.kind == model::DeviceKind::Rack) { ctx.selectedRackId = d.id; break; }
    if (! collabMode.empty())
    {
        // COL-5: a synthetic session for checking the panel, the top-bar badge and remote cursors.
        auto& v = ctx.collab;
        v.networkAvailable = true;
        v.displayName = "Hana Okafor";
        v.relayUrl = "https://relay.sonoradaw.com";
        ctx.collabOpen = collabMode != "presence";
        if (collabMode == "share")
            v.endedReason = "This sharing server needs an access key to host. Enter it in Collaborate > Connection Settings.";
        else if (collabMode == "share-wifi")
        {
            v.shareOnLan = true;
            v.lanSessions = {{"Ben's MacBook Pro: Night Drive", "bens-macbook-pro.local:47100"}, {"Studio B: Mixdown v3", "studio-b.local:47100"}};
        }
        else
        {
            const bool host = collabMode != "guest";
            v.state = ui::CollabView::State::Active;
            v.host = host;
            v.sessionName = "Night Drive";
            v.invite = "sonora://join/s_x7Qk2LpA9mZ0?relay=https%3A%2F%2Frelay.sonora.example&ticket=Jd1e...#d0Fz...";
            v.participants = {{0, host ? "Hana Okafor" : "Ben Laurent", ui::CollabView::Role::Host, 0, host, host ? "" : "amber-tiger-river-nine"},
                              {1, host ? "Ben Laurent" : "Hana Okafor", ui::CollabView::Role::Editor, 1, ! host, host ? "amber-tiger-river-nine" : ""},
                              {2, "Chiara Rossi", ui::CollabView::Role::Listener, 2, false, host ? "pearl-orbit-maple-zinc" : ""}};
            if (host) v.joinRequests = {{"lan-4", "Dmitri"}};
            v.participants[2].hasChat = false; // COL-9: Chiara runs an older Sonora
            // COL-7: the host has the mic on and talks, Ben's mic is on and he is muted on this machine (host view).
            v.voiceSupported = true;
            v.voiceAvailable = true;
            v.micOn = host;
            v.micLevel = host ? 0.3f : 0.0f;
            v.talking = host;
            v.participants[0].micOn = true;
            v.participants[0].talking = true;
            v.participants[1].micOn = true;
            v.participants[1].mutedHere = host;
            // COL-8: the host's camera and Ben's are on (synthetic frames: a gradient and colour bars).
            v.videoAvailable = true;
            v.cameraOn = host;
            v.participants[0].cameraOn = true;
            v.participants[1].cameraOn = true;
            auto frame = [](int kind) {
                auto pixels = std::make_shared<std::vector<uint32_t>>((size_t) 480 * 360);
                for (int y = 0; y < 360; ++y)
                    for (int x = 0; x < 480; ++x)
                        (*pixels)[(size_t) y * 480 + (size_t) x] = kind == 0
                            ? 0xff000000u | (uint32_t) (x * 255 / 480) << 16 | (uint32_t) (y * 200 / 360) << 8 | 0x60u
                            : std::array<uint32_t, 6>{0xffeb5757u, 0xfff2994au, 0xff27ae60u, 0xff2f80edu, 0xff9b51e0u, 0xffe0e0e0u}[(size_t) (x / 80)];
                return std::shared_ptr<const std::vector<uint32_t>>(std::move(pixels));
            };
            v.videoTiles = {{0, v.participants[0].name, 0, host, true, true, 480, 360, frame(0), 1},
                            {1, v.participants[1].name, 1, ! host, true, false, 480, 360, frame(1), 1}};
            v.unread = 3;
            v.chatAvailable = host;
            v.policy.chat = host; // the guest's host turned chat off
            if (! host) v.chatUnavailable = "The host turned chat off for this session.";
            v.notices = {"Ben Laurent joined the session", "Chiara Rossi joined the session",
                         host ? "Your edit was undone: Ben Laurent changed the same thing first" : "Downloading samples (12 of 48 MB)..."};
            if (! host) { v.status = "Downloading samples (12 of 48 MB)..."; v.progress = 0.25f; }
            const auto& tracks = loaded.song->tracks;
            if (! tracks.empty())
            {
                ui::CollabView::Cursor ben;
                ben.id = 1; ben.name = "Ben"; ben.color = 1; ben.view = ctx.mainView == ui::MainView::Session ? 1 : 0;
                ben.trackId = tracks.front().id; ben.beat = 6.5;
                if (! tracks.front().arrangementClips.empty()) ben.selectedClipUid = tracks.front().arrangementClips.front().uid;
                ui::CollabView::Cursor chiara;
                chiara.id = 2; chiara.name = "Chiara"; chiara.color = 2; chiara.view = ben.view;
                chiara.trackId = tracks.back().id; chiara.beat = 13.0; chiara.age = 12.0f;
                chiara.selectedTrackFrom = tracks.front().id; chiara.selectedTrackTo = tracks.back().id;
                chiara.selectionStart = 10.0; chiara.selectionEnd = 14.0;
                v.cursors = {ben, chiara};
            }
            if (collabMode == "presence") v.unread = 12;
        }
    }

    if (! missingMode.empty() && ctx.song)
    {
        // LIB-6: what AppController fills (app/AppMissingMedia.cpp), from the set's real references and a real search.
        auto report = io::findMissingMedia(*ctx.song);
        auto& v = ctx.missingMedia;
        v.referenced = report.referenced;
        std::vector<ui::UiContext::MissingMediaView::Row> found;
        if (! missingRoots.empty())
        {
            io::MediaSearchOptions search;
            search.roots = missingRoots;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            const int resolved = io::searchMissingMedia(report.missing, search);
            std::fprintf(stderr, "missing media: %zu missing, %d found in %.0f ms\n", report.missing.size(), resolved,
                         juce::Time::getMillisecondCounterHiRes() - t0);
            v.result = "Found " + std::to_string(resolved) + " of " + std::to_string(report.missing.size()) + " files.";
        }
        for (const auto& entry : report.missing)
        {
            ui::UiContext::MissingMediaView::Row row;
            row.name = entry.name;
            row.expectedPath = entry.expectedPath;
            for (const auto& c : entry.candidates) row.candidates.push_back({c.path, c.sizeMatches, c.crcMatches, c.dateMatches});
            for (const auto& use : entry.uses) row.uses.push_back(use.trackName + " > " + use.owner);
            if (entry.chosen >= 0)
            {
                row.resolved = true;
                row.location = "Search Folder";
                row.foundPath = entry.candidates[(size_t) entry.chosen].path;
                found.push_back(row);
            }
            else v.rows.push_back(row);
            std::fprintf(stderr, "  %s %s: %zu candidates, %zu uses\n", entry.chosen >= 0 ? "found" : "missing", entry.name.c_str(),
                         entry.candidates.size(), entry.uses.size());
        }
        v.missing = (int) v.rows.size();
        v.rows.insert(v.rows.end(), found.begin(), found.end());
        v.searchFolder = missingRoots.empty() ? std::string("/Users/me/Splice") : missingRoots.front();
        v.searchFolderOn = true;
        ctx.missingMediaOpen = missingMode == "open";
    }

    if (cpuDetails)
    {
        // UI-82: what AppController::updateCpuView() fills from a busy set on an M-series Mac (12 threads).
        auto& v = ctx.cpu;
        ctx.cpuPanelOpen = true;
        ctx.cpuUsage = 0.34;
        v.current = 0.41f; v.average = 0.34f; v.peak = 1.12f;
        v.overruns = 3; v.deviceDropouts = 1; v.overloaded = true;
        v.sampleRate = 44100; v.bufferSize = 512; v.bufferMicros = 11610.0f;
        v.inputLatencyMs = 13.1; v.outputLatencyMs = 14.8;
        v.threads = 9; v.helpers = 11; v.multiCore = true; v.parallel = true; v.workgroup = true;
        if (ctx.song)
        {
            int index = 0;
            float micros = 2900.0f;
            for (const auto& track : ctx.song->tracks)
            {
                v.tracks.push_back({index++, track.name, track.colorIndex, micros});
                micros *= 0.78f;
            }
            v.tracks.push_back({index, "Main", ctx.song->main.colorIndex, 640.0f});
            std::stable_sort(v.tracks.begin(), v.tracks.end(), [](const auto& a, const auto& b) { return a.micros > b.micros; });
        }
        ctx.resetCpuStats = [] {};
        ctx.setMultiCore = [](bool) {};
    }

    if (! recordingStates.empty())
    {
        ctx.recording = true;
        ctx.recordingSessionScene = [&](int track) { for (const auto& state : recordingStates) if (state.track == track) return state.scene; return -1; };
        ctx.sessionRecordingPhase = [&](int track) {
            int phase = 0; for (const auto& state : recordingStates) if (track < 0 || state.track == track) phase = std::max(phase, state.phase); return phase;
        };
        ctx.statusText = "Recording phase preview: 1 queued, 2 recording, 3 stopping, 4 saving";
    }

    static ui::ShortcutMap demoShortcuts; // REQ-3a: a representative slice of the menu-bar registry, one rebound and one cleared
    if (ctx.preferencesOpen)
    {
        demoShortcuts.setCommands({
            {1, "Edit", "Undo", ui::KeyCombo::fromGlyphs("⌘Z")}, {2, "Edit", "Duplicate", ui::KeyCombo::fromGlyphs("⌘D")},
            {3, "Edit", "Freeze Track", ui::KeyCombo::fromGlyphs("⌥⇧⌘F")}, {4, "Edit", "Strip Silence", std::nullopt},
            {5, "Create", "Insert Audio Track", ui::KeyCombo::fromGlyphs("⌘T")}, {6, "Create", "Insert MIDI Track", ui::KeyCombo::fromGlyphs("⇧⌘T")},
            {7, "Create", "Insert Return Track", ui::KeyCombo::fromGlyphs("⌥⌘T")}, {8, "Create", "Capture Audio", std::nullopt},
            {9, "View", "Automation Mode", ui::KeyCombo::fromGlyphs("A")}, {10, "View", "Show Hidden Tracks", std::nullopt},
        });
        demoShortcuts.assign(4, ui::KeyCombo::fromText("Opt+Cmd+S"));
        demoShortcuts.assign(9, std::nullopt);
        ctx.shortcuts = &demoShortcuts;
        ctx.showAudioSettings = [] {};
        ctx.scanPlugins = ctx.scanAudioUnits = [] {};
        ctx.loadTheme = [] {};
        ctx.revealInFinder = [](const std::string&) {};
        ctx.chooseLibraryFolder = [](bool) {};
        ctx.updateSettings = [] { // COM-4: a configured Sparkle build on the stable channel
            ui::UiContext::UpdateSettings state;
            state.available = state.automatic = state.canCheck = true;
            state.version = "0.2.0"; state.backend = "Sparkle 2.9.6"; state.channels = {"Stable", "Beta"};
            return state;
        };
        ctx.checkForUpdates = [] {};
        ctx.setAutomaticUpdateChecks = [](bool) {};
        ctx.setUpdateChannel = [](int) {};
        ctx.audioSettings = [] {
            ui::UiContext::AudioSettings state;
            state.driver = "CoreAudio"; state.output = "Built-in Output";
            state.outputs = {"Built-in Output"}; state.sampleRate = 44100; state.bufferSize = 512;
            state.sampleRates = {44100, 48000, 96000}; state.bufferSizes = {64, 128, 256, 512, 1024};
            state.outputLatencyMs = 14.8; return state;
        };
        ctx.userLibraryPath = "~/Music/Sonora/User Library"; ctx.packsPath = "~/Music/Sonora/Packs";
        ctx.settingsPath = "~/Library/Application Support/" + core::appDataFolderName();
        ctx.temporaryProjectPath = ctx.settingsPath + "/Untitled Projects"; ctx.pluginCachePath = ctx.settingsPath + "/PluginCache.xml";
        // Demo rows so the layout can be reviewed without hardware.
        ctx.pluginFolders = {"/Library/Audio/Plug-Ins/VST3", "~/Library/Audio/Plug-Ins/VST3"};
        ctx.failedPlugins = {"/Library/Audio/Plug-Ins/VST3/Ozone 11 Imager.vst3", "/Library/Audio/Plug-Ins/VST3/ValhallaDelay.vst3"};
        ctx.pluginNames = {"Vital", "Serum 2", "Diva"};
        ctx.midiInputRows = [] {
            return std::vector<ui::UiContext::MidiInputRow>{{"a", "Launchkey MK3 49 MIDI", true, true}, {"b", "IAC Driver Bus 1", true, false}};
        };
        ctx.midiOutputRows = [] { return std::vector<ui::UiContext::MidiOutputRow>{{"o", "IAC Driver Bus 1"}}; };
    }
    if (clipTrack >= 0 && (size_t) clipTrack < ctx.song->tracks.size())
    {
        const auto& track = ctx.song->tracks[(size_t) clipTrack];
        const model::Clip* clip = nullptr;
        if (takeLane >= 0)
        {
            if (const auto* lane = model::findTakeLane(*ctx.song, clipTrack, takeLane))
                if (! lane->clips.empty()) clip = &lane->clips[0];
            ctx.unfoldedTakeTracks.push_back(clipTrack); ctx.selectedTakeLane = takeLane;
        }
        else if (clipScene >= 0)
        {
            if ((size_t) clipScene < track.slots.size() && track.slots[(size_t) clipScene].clip)
                clip = &*track.slots[(size_t) clipScene].clip;
        }
        else if (! track.arrangementClips.empty()) clip = &track.arrangementClips[std::min((size_t) clipIndex, track.arrangementClips.size() - 1)];
        if (clip)
        {
            ctx.selectedTrack = ctx.selectedClipTrack = clipTrack;
            ctx.selectedClipScene = clipScene;
            ctx.selectedClipUid = clip->uid;
            if (clipScene >= 0) ctx.selectedSessionScene = clipScene;
        }
    }
    if (playAt >= 0)
    {
        transport.setPosition(clipScene >= 0 ? 0.0 : playAt);
        transport.playNow();
        transport.beginBlock();
        // Show the same Arrangement values as a playback block at the requested beat.
        if (clipScene < 0 && ctx.graph && ctx.controls)
            for (const auto& node : ctx.graph->nodes)
                if (! node.automation.empty() && (size_t) node.controlIndex < ctx.controls->size())
                    engine::applyAutomation(node.automation, (*ctx.controls)[(size_t) node.controlIndex], playAt);
        if (clipScene >= 0 && ctx.controls && clipTrack >= 0 && (size_t) clipTrack < ctx.controls->size())
        {
            (*ctx.controls)[(size_t) clipTrack].playingSlot.store(clipScene);
            (*ctx.controls)[(size_t) clipTrack].sessionElapsed.store(playAt);
        }
    }
    if (ctx.keyMapMode || ctx.midiMapMode)
        if (const auto target = midi::sessionClipTarget(*ctx.song, ctx.selectedClipTrack, ctx.selectedClipScene))
        {
            midi::Mapping mapping; mapping.target = *target;
            if (ctx.keyMapMode) mapping.keyCode = 'A';
            else { mapping.channel = 2; mapping.isNote = true; mapping.number = 40; }
            mappingInput.addMapping(mapping);
            ctx.mapSelection = *target;
        }
    if (! browserFolder.empty() || browserCategory == ui::BrowserPanel::AllItems || ! revealPath.empty()) // All lists the Samples folder too
    {
        // With --browser-category all, --browser-folder stands in for the Samples folder (~/Music otherwise).
        const auto listed = [&](const std::string& path) { return browserCategory == ui::BrowserPanel::AllItems && ! browserFolder.empty() ? browserFolder : path; };
        ctx.openBrowserFolder = [&, listed](const std::string& path) {
            ctx.browserFolder = path;
            ctx.browserFiles.clear();
            for (const auto& file : juce::File(listed(path)).findChildFiles(juce::File::findFilesAndDirectories, false))
                if (file.isDirectory() || file.hasFileExtension("als") || sonora::engine::isAudioFile(file))
                    ctx.browserFiles.push_back({file.getFullPathName().toStdString(), file.isDirectory()});
            ++ctx.browserContentRevision;
        };
        ctx.indexBrowserFolder = [&, listed](const std::string& path) {
            ctx.browserSearchRoot = path;
            ctx.browserSearchFiles.clear();
            for (const auto& file : juce::File(listed(path)).findChildFiles(juce::File::findFilesAndDirectories | juce::File::ignoreHiddenFiles, true))
                if (file.isDirectory() || file.hasFileExtension("als") || sonora::engine::isAudioFile(file))
                    ctx.browserSearchFiles.push_back({file.getFullPathName().toStdString(), file.isDirectory()});
            ++ctx.browserContentRevision;
        };
    }
    engine::MasterMonitor monitor;
    engine::ReferencePlayer snapshotPlayer(djLock);
    std::vector<float> demoLeft, demoRight;
    if (! masterReference.empty())
    {
        std::atomic<bool> cancel{false};
        snapshotPlayer.install(engine::MasterReference::read(juce::File::getCurrentWorkingDirectory().getChildFile(masterReference), cancel));
        if (! snapshotPlayer.file()) return 1;
        ctx.referencePlayer = &snapshotPlayer;
    }
    if (monitorView >= 0)
    {
        // Demo programme: a bass line, a detuned chord and some noise, slightly different left and right.
        ctx.detailTab = ui::DetailTab::Monitor;
        ctx.monitorView = monitorView;
        ctx.monitor = &monitor;
        monitor.prepare(48000.0);
        monitor.setEnabled(true);
        std::vector<float> l(48000 * 6), r(l.size());
        unsigned seed = 12345;
        for (size_t i = 0; i < l.size(); ++i)
        {
            const double t = (double) i / 48000.0;
            seed = seed * 1664525u + 1013904223u;
            const double noise = ((double) (seed >> 8) / 8388608.0 - 1.0) * 0.02;
            const double bass = 0.32 * std::sin(6.2831853 * 55.0 * t) + 0.12 * std::sin(6.2831853 * 110.0 * t);
            const double chord = 0.07 * (std::sin(6.2831853 * 261.6 * t) + std::sin(6.2831853 * 329.6 * t) + std::sin(6.2831853 * 392.0 * t));
            const double lead = 0.05 * std::sin(6.2831853 * 1760.0 * t + 3.0 * std::sin(6.2831853 * 5.0 * t));
            l[i] = (float) (bass + chord + lead + noise);
            r[i] = (float) (bass + 0.8 * chord + 1.2 * lead - noise);
        }
        if (ctx.mastering)
        {
            demoLeft.swap(l);
            demoRight.swap(r);
        }
        for (size_t i = 0; i < l.size(); i += 512)
        {
            monitor.push(l.data() + i, r.data() + i, (int) std::min<size_t>(512, l.size() - i));
            if ((i / 512) % 32 == 31)
                monitor.drainNow(); // keep up like the analysis thread does in the app
        }
        monitor.drainNow();
        monitor.setScope(ui::MonitorPanel::scopeWindowMs(ctx.monitorScopeWindow), ctx.monitorScopeTrigger);
    }
    if (! proWindow.empty())
    {
        std::optional<ui::UiContext::WavetableKey> key;
        if (const auto* track = ctx.trackAt(ctx.selectedTrack))
            for (size_t d = 0; ! key && d < track->devices.size(); ++d)
                if (track->devices[d].type == proWindow) key = ctx.wavetableKey(ctx.selectedTrack, (int) d);
        if (! key)
        {
            std::fprintf(stderr, "error: --pro-window found no %s on the selected track\n", proWindow.c_str());
            return 1;
        }
        ui::ProFaceWindowView window(ctx, *key);
        window.setBounds({0, 0, (float) width / ctx.uiZoom, (float) height / ctx.uiZoom});
        window.sync();
        if (auto* face = dynamic_cast<ui::SonoraMasterFace*>(window.face()))
        {
            window.layout();
            if (masterModule >= 0) face->choose(masterModule);
            if (deviceDemoBeats > 0)
            {
                auto& device = face->device();
                juce::AudioBuffer<float> audio(2, 1600);
                juce::MidiBuffer midi;
                for (int i = 0; i < 120; ++i)
                {
                    window.tickTree();
                    for (int j = 0; j < 1600; ++j)
                    {
                        const double t = (1600 * i + j) / 48000.;
                        const float v = (float) (1.3 * std::exp(-std::fmod(t, .43) * 13) * std::sin(345 * t) +
                            .24 * std::sin(1350 * t) + .12 * std::sin(4700 * t) + .04 * std::sin(17400 * t));
                        audio.setSample(0, j, v);
                        audio.setSample(1, j, .8f * v);
                    }
                    for (int j = 0; j < 1600; j += 400)
                    {
                        juce::AudioBuffer<float> part(audio.getArrayOfWritePointers(), 2, j, 400);
                        device.process(part, midi);
                    }
                }
            }
        }
        if (! gfx::renderToPng(window, width, height, scale, out))
        {
            std::fprintf(stderr, "error: could not render the window\n");
            return 1;
        }
        std::printf("wrote %s (%dx%d @%.1fx)\n", out.c_str(), width, height, (double) scale);
        return 0;
    }
    if (wavetableWindow)
    {
        std::optional<ui::UiContext::WavetableKey> key;
        if (const auto* track = ctx.trackAt(ctx.selectedTrack))
            for (size_t d = 0; ! key && d < track->devices.size(); ++d)
            {
                if (track->devices[d].type == "SonoraWavetable") key = ctx.wavetableKey(ctx.selectedTrack, (int) d);
                for (size_t c = 0; ! key && c < track->devices[d].chains.size(); ++c)
                    for (size_t i = 0; ! key && i < track->devices[d].chains[c].devices.size(); ++i)
                        if (track->devices[d].chains[c].devices[i].type == "SonoraWavetable")
                            key = ctx.wavetableKey(ctx.selectedTrack, (int) d, (int) c, (int) i);
            }
        if (! key)
        {
            std::fprintf(stderr, "error: --wavetable-window needs a Sonora Prism on the selected track\n");
            return 1;
        }
        ui::WavetableWindowView window(ctx, *key);
        window.setBounds({0, 0, (float) width / ctx.uiZoom, (float) height / ctx.uiZoom});
        window.sync();
        if (wavetableBrowser && ! openWavetableBrowser(window, ctx, wavetablePreset, wavetableSearch))
        { std::fprintf(stderr, "error: --wavetable-browser found no Sonora Prism editor\n"); return 1; }
        if (! gfx::renderToPng(window, width, height, scale, out))
        {
            std::fprintf(stderr, "error: rendering failed\n");
            return 1;
        }
        std::printf("wrote %s (%dx%d @%.1fx)\n", out.c_str(), width, height, scale);
        return 0;
    }
    ui::MainLayout root(ctx);
    root.setBounds({0, 0, (float) width / ctx.uiZoom, (float) height / ctx.uiZoom});
    root.layout();
    if (toolbarTip)
        for (const auto& child : root.children())
            for (const auto& control : child->children())
                if (control->tooltip == "Arm automation for recording")
                {
                    const auto box = control->boundsInRoot();
                    ui::MouseEvent event;
                    event.x = box.centreX(); event.y = box.centreY();
                    root.dispatchMouseMove(event);
                    for (int n = 0; n < 17; ++n) root.tickTree();
                }
    if (ctx.mastering)
    {
        for (const auto& child : root.children())
            if (auto* view = dynamic_cast<ui::MasteringView*>(child.get())) view->start();
        for (size_t i = 0; i < demoLeft.size(); i += 2048)
        {
            monitor.push(demoLeft.data() + i, demoRight.data() + i, (int) std::min<size_t>(2048, demoLeft.size() - i));
            monitor.drainNow();
            root.tickTree();
        }
        root.tickTree();
    }
    if (masterTools || mixReady)
        for (const auto& child : root.children())
            if (auto* view = dynamic_cast<ui::MasteringView*>(child.get()))
                view->showPage(mixReady ? ui::MasteringView::Page::Mix : ui::MasteringView::Page::Tools);
    if (mixCheck)
    {
        plugins::PluginHost host;
        host.loadCache();
        midi::MidiManager manager;
        engine::AudioEngine audio(host, manager);
        for (const auto& message : audio.loadSong(*loaded.song)) std::printf("%s\n", message.c_str());
        if (! audio.beginOffline()) return 1;
        std::atomic<float> progress{0};
        std::atomic<bool> cancel{false};
        engine::MasterScanRequest request;
        request.mixCheck = true;
        auto report = engine::scanArrangement(audio, *loaded.song, request, progress, cancel);
        audio.endOffline();
        if (! report.error.empty()) { std::fprintf(stderr, "%s\n", report.error.c_str()); return 1; }
        for (const auto& child : root.children())
            if (auto* view = dynamic_cast<ui::MasteringView*>(child.get())) view->showMixCheck(report);
        heavyPassage = report.mix.heavy;
        mixPassages = (int) report.mix.sections.size();
        for (auto& w : report.mix.sections)
            std::printf("Beat %.0f  %.1f LUFS  %.1f dB sub/mid\n", w.beat, w.lufs, w.subVsMid);
        for (auto& pair : report.mix.pairs)
            std::printf("Kick %d  bass %d  %d hits  %.1f dB gap\n", pair.kick, pair.bass, pair.hits, pair.gap);
    }
    if (! djFiles.empty())
        for (const auto& child : root.children())
            if (auto* view = dynamic_cast<ui::DjView*>(child.get()))
            {
                view->enqueue(djFiles);
                for (int i = 0; i < 2000 && view->loading(); ++i) { juce::Thread::sleep(5); view->tick(); }
                if (! dj.track(0)) return 1;
                dj.play(0); dj.seek(0, .36);
                if (djMix)
                {
                    if (! dj.track(1)) return 1;
                    dj.automatic(true);
                    dj.mixNow();
                    const auto s = dj.status();
                    auto left = static_cast<int>((s.plan.start - s.decks[0].seconds + s.plan.duration * .53) * 48000);
                    juce::AudioBuffer<float> buffer(2, 512);
                    while (left > 0)
                    {
                        dj.render(buffer.getArrayOfWritePointers(), 2, std::min(left, 512), 48000);
                        left -= 512;
                    }
                    view->tick();
                    if (! dj.status().fading) return 1;
                }
            }
    if (wavetableBrowser && ! openWavetableBrowser(root, ctx, wavetablePreset, wavetableSearch))
    { std::fprintf(stderr, "error: --wavetable-browser found no Sonora Prism editor\n"); return 1; }
    if (! regionDrag.empty())
    {
        double start = 0, end = 0, delta = 0;
        int first = 0, last = 0, offset = 0;
        if (std::sscanf(regionDrag.c_str(), "%lf:%lf:%d:%d:%lf:%d", &start, &end, &first, &last, &delta, &offset) != 6
            || ! model::canTransferArrangementRegion(*ctx.song, first, last, start, end, start + delta, offset))
        { std::fprintf(stderr, "error: invalid --region-drag destination\n"); return 1; }
        for (auto& child : root.children())
            if (auto* arrangement = dynamic_cast<ui::ArrangementView*>(child.get()))
            {
                const ui::ArrangementView::Lane* from = nullptr; const ui::ArrangementView::Lane* to = nullptr;
                for (const auto& lane : arrangement->lanes()) if (lane.takeLaneId < 0)
                {
                    if (lane.controlIndex == first) from = &lane;
                    if (lane.controlIndex == first + offset) to = &lane;
                }
                if (! from || ! to || ! arrangement->visible) { std::fprintf(stderr, "error: region lanes are not visible\n"); return 1; }
                const auto origin = arrangement->boundsInRoot();
                ctx.arrangementSelection = {true, start, end, first, last};
                ctx.applyEdit = [](model::EditCommand) {}; // no release/commit: preview only
                const double grab = start + std::min(1.0, (end - start) * 0.5);
                ui::MouseEvent down; down.x = origin.x + (float) ((grab - ctx.scrollBeats) * ctx.pixelsPerBeat); down.y = origin.y + from->y + 30;
                root.dispatchMouseDown(down);
                auto drag = down; drag.x += (float) (delta * ctx.pixelsPerBeat); drag.y = origin.y + to->y + 30;
                root.dispatchMouseDrag(drag);
            }
    }
    if (timeSelect)
    {
        // The Arrangement clears the selection when it first builds for a set, so it is set afterwards (UI-93).
        ctx.arrangementSelection = *timeSelect;
        for (auto& child : root.children())
            if (auto* arrangement = dynamic_cast<ui::ArrangementView*>(child.get())) arrangement->zoomTimeSelection(false);
    }
    if (arrangementMenu)
        for (auto& child : root.children())
            if (auto* arrangement = dynamic_cast<ui::ArrangementView*>(child.get()))
            {
                ctx.applyEdit = [](model::EditCommand) {};
                ctx.arrangementSelection = {true, 4, 12, ctx.selectedTrack, ctx.selectedTrack};
                arrangement->zoomTimeSelection(false);
                float laneY = ctx.theme.metrics.arrangementRulerHeight + 20;
                for (const auto& lane : arrangement->lanes()) if (lane.controlIndex == ctx.selectedTrack) { laneY = lane.y + 20; break; }
                ui::MouseEvent point; point.x = 40; point.y = laneY;
                auto image = ui::renderGridMenuPreview(ctx.arrangementGrid, 4.0 * loaded.song->timeSigNumerator / loaded.song->timeSigDenominator, ctx.theme, arrangement->gridContextActions(point), scale);
                juce::FileOutputStream stream{juce::File(juce::String(out))}; stream.setPosition(0); stream.truncate();
                if (! stream.openedOk() || ! juce::PNGImageFormat().writeImageToStream(image, stream)) return 1;
                std::printf("wrote arrangement menu preview %s\n", out.c_str()); return 0;
            }
    if (! browserPacks.empty())
    {
        using State = ui::UiContext::SamplePack::State;
        struct Demo { const char* id; const char* name; const char* style; std::vector<std::string> types; int64_t bytes; State state; double done; const char* message; };
        const std::vector<Demo> demo{
            {"sonora-house-kit", "Sonora House Kit", "House", {"Drums", "One-shots", "Loops"}, 5564248, State::Available, 0, ""},
            {"sonora-techno-kit", "Sonora Techno Kit", "Techno", {"Drums", "One-shots", "Loops"}, 6078135, State::Downloading, 0.42, ""},
            {"sonora-hip-hop-kit", "Sonora Hip-Hop Kit", "Hip-Hop", {"Drums", "One-shots", "Loops", "Bass"}, 7136845, State::Available, 0, ""},
            {"sonora-ambient-textures", "Sonora Ambient Textures", "Ambient", {"Pads", "Textures", "Drones"}, 35310950, State::Available, 0.3, ""},
            {"sonora-cinematic-fx", "Sonora Cinematic FX", "Cinematic", {"FX"}, 11572172, State::Available, 0, ""},
            {"sonora-synth-multisamples", "Sonora Synth Multisamples", "Electronic", {"Instruments", "Multisamples", "Bass"}, 6066563, State::Failed, 0.1,
             "Download stopped: the network connection failed. Download again to resume."}};
        const packs::PackLibrary library{juce::File(juce::String::fromUTF8(browserPacks.c_str()))};
        const auto installed = library.installed();
        ctx.samplePackList = ui::UiContext::SamplePackList::Ready;
        ctx.samplePacksRoot = library.root().getFullPathName().toStdString();
        for (int pass = 0; pass < 2; ++pass) // installed first, like the app
            for (const auto& d : demo)
            {
                const auto pack = std::find_if(installed.begin(), installed.end(), [&](const auto& p) { return p.contents.info.id == d.id; });
                if ((pack != installed.end()) != (pass == 0)) continue;
                ui::UiContext::SamplePack row{d.id, d.name, "1.0", {}, "CC0-1.0", {}, d.message, {d.style}, d.types, d.bytes,
                                              (int64_t) (d.done * (double) d.bytes), d.state};
                if (pack != installed.end())
                {
                    row.folder = pack->folder.getFullPathName().toStdString();
                    row.state = State::Installed;
                    row.received = 0;
                    for (const auto& file : pack->contents.files)
                    {
                        ui::BrowserTags::Tags tags{{"Style", d.style}, {"Pack", d.name}};
                        for (const auto& [group, value] : file.tags) tags.push_back({group, value});
                        ctx.samplePackFileTags[pack->folder.getChildFile(juce::String::fromUTF8(file.path.c_str())).getFullPathName().toStdString()] = tags;
                    }
                }
                ctx.samplePacks.push_back(row);
            }
        if (browserFolder.empty())
            for (auto& child : root.children())
                if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get())) browser->showCategory(ui::BrowserPanel::packsCategory());
    }
    if (browserSplice) // SPL-3: a logged-in Splice section with a few demo results
    {
        ctx.splice.enabled = true;
        ctx.splice.auth = ui::UiContext::SpliceAuth::LoggedIn;
        ctx.splice.credits = 680;
        ctx.splice.query = "piano";
        ctx.splice.page = 1;
        ctx.splice.totalPages = 505;
        ctx.splice.totalRecords = 25250;
        const auto row = [](const char* name, const char* pack, double bpm, const char* key, const char* chord,
                            int price, bool licensed, bool loop) {
            ui::UiContext::SpliceRow r;
            r.uuid = name; r.name = name; r.fileName = name; r.pack = pack; r.bpm = bpm; r.musicalKey = key;
            r.chordType = chord; r.priceCredits = price; r.licensed = licensed; r.loop = loop;
            r.category = loop ? "loop" : "oneshot";
            return r;
        };
        ctx.splice.results = {
            row("Saffron_100_Am_Piano04.wav", "Minimal Piano Loops", 100, "a", "minor", 1, false, true),
            row("Dreamhouse_Keys_124_C.wav", "Deep House Keys", 124, "c", "major", 1, true, true),
            row("vox_chop_need_B.wav", "Chilled Vocal Chops", 0, "b", "", 1, false, false),
            row("808_main_mavrik_C.wav", "808 Bass Shots", 0, "c", "", 1, false, false)};
        for (auto& child : root.children())
            if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get())) browser->showCategory(ui::BrowserPanel::Splice);
    }
    if (browserCategory >= 0)
        for (auto& child : root.children())
            if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
            {
                browser->showCategory(browserCategory);
                if (! browserQuery.empty())
                {
                    browser->focusSearch();
                    for (const auto ch : browserQuery) { ui::KeyEvent key; key.textChar = (uint32_t) (unsigned char) ch; browser->keyPressed(key); }
                }
            }
    if (! browserFolder.empty() && browserCategory != ui::BrowserPanel::AllItems)
        for (auto& child : root.children())
            if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
            {
                browser->showFolder(browserFolder);
                if (! browserQuery.empty() && browserCategory < 0) // UI-6b: a folder search covers its subfolders
                {
                    browser->focusSearch();
                    for (const auto ch : browserQuery) { ui::KeyEvent key; key.textChar = (uint32_t) (unsigned char) ch; browser->keyPressed(key); }
                }
            }
    for (auto& child : root.children())
        if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
            for (const auto& filter : browserFilters) browser->toggleTagFilter(filter);
    if (ctx.preferencesOpen)
        for (auto& child : root.children())
            if (auto* p = dynamic_cast<ui::PreferencesPanel*>(child.get()))
                p->setTab(static_cast<ui::PreferencesPanel::Tab>(prefsTab));
    for (const auto& label : browserOpen)
        for (auto& child : root.children())
            if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
            {
                const int index = browser->rowIndex(label);
                const auto box = browser->disclosureBounds(index), origin = browser->boundsInRoot();
                if (box.isEmpty()) { std::fprintf(stderr, "warning: --browser-open: no row \"%s\" with a disclosure\n", label.c_str()); continue; }
                ui::MouseEvent event; event.x = origin.x + box.centreX(); event.y = origin.y + box.centreY();
                root.dispatchMouseDown(event); root.dispatchMouseUp(event);
            }
    if (! revealPath.empty())
    {
        ctx.browserReveal = revealPath;
        ctx.browserVisible = true;
        root.layout();
        for (int i = 0; i < 3; ++i) root.tickTree();
        if (! ctx.browserReveal.empty()) std::fprintf(stderr, "warning: --reveal: %s was not listed\n", revealPath.c_str());
    }
    if (! similarPath.empty())
    {
        engine::SimilarSearch search;
        search.reference = similarPath;
        const juce::File reference(juce::String::fromUTF8(similarPath.c_str()));
        search.roots = {reference.getParentDirectory().getFullPathName().toStdString(),
                        reference.getParentDirectory().getParentDirectory().getFullPathName().toStdString()};
        engine::SoundFeatureCache cache(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_ui_snapshot_SoundFeatures.cache"));
        if (! similarRoots.empty())
        {
            search.roots = similarRoots;
            search.maxCandidates = 100000;
            const auto indexStart = juce::Time::getMillisecondCounterHiRes();
            const int indexed = engine::indexSoundLibrary(search, cache, {}, {});
            std::printf("library index: %d sounds (%.0f ms)\n", indexed, juce::Time::getMillisecondCounterHiRes() - indexStart);
        }
        std::string error;
        const auto started = juce::Time::getMillisecondCounterHiRes();
        const auto matches = engine::findSimilarSounds(search, cache, {}, {}, &error);
        std::printf("similar to %s (%.0f ms)%s\n", reference.getFileName().toRawUTF8(), juce::Time::getMillisecondCounterHiRes() - started,
                    error.empty() ? "" : (": " + error).c_str());
        for (size_t i = 0; i < matches.size() && i < 25; ++i)
            std::printf("  %2zu  %.3f  %s\n", i + 1, (double) matches[i].distance, matches[i].path.c_str());
        auto& similar = ctx.similarSamples;
        similar.active = true;
        similar.reference = similarPath;
        similar.clip = clipTrack >= 0 ? ctx.selectedClipLocation() : model::ClipLocation{};
        similar.message = error.empty() ? std::string{} : "Nothing found: " + error;
        for (const auto& match : matches) similar.results.emplace_back(match.path, match.distance);
        ++similar.revision;
        ctx.browserVisible = true;
        root.layout();
        root.tickTree();
        if (! browserQuery.empty())
            for (auto& child : root.children())
                if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
                {
                    browser->focusSearch();
                    for (const auto ch : browserQuery) { ui::KeyEvent key; key.textChar = (uint32_t) (unsigned char) ch; root.dispatchKey(key); }
                }
    }
    if (browserSelection >= 0)
        for (auto& child : root.children())
            if (auto* browser = dynamic_cast<ui::BrowserPanel*>(child.get()))
            {
                const auto row = browser->listRowBounds(browserSelection), origin = browser->boundsInRoot();
                ui::MouseEvent event; event.x = origin.x + row.centreX(); event.y = origin.y + row.centreY();
                root.dispatchMouseDown(event); root.dispatchMouseUp(event);
            }
    if (! fileDragPaths.empty() && ! root.dispatchFileDragMove(fileDragX, fileDragY, fileDragPaths))
        std::fprintf(stderr, "warning: --file-drag paths hold no audio file\n");
    if (! samplerZones.empty() && ctx.song)
        if (auto* track = model::trackAt(*loaded.song, ctx.selectedTrack))
        {
            for (auto& device : track->devices)
                if (device.type == "MultiSampler")
                {
                    device.plain["ViewSettings/ZoneEditorVisible"] = 1;
                    ctx.samplerViews[device.id].zoneTab = samplerZones == "v" ? 1 : samplerZones == "s" ? 2 : 0;
                    break;
                }
            root.layout();
        }
    if (! rackView.empty() && ctx.song)
        if (const auto* track = ctx.trackAt(ctx.selectedTrack))
        {
            const auto has = [&](char letter) { return rackView.find(letter) != std::string::npos; };
            for (const auto& device : track->devices)
                if (device.kind == model::DeviceKind::Rack)
                {
                    auto& view = ctx.rackViews[device.id];
                    view.macros = has('m');
                    view.chains = has('c');
                    view.zones = has('k') ? 1 : has('v') ? 2 : has('s') ? 3 : 0;
                    ctx.selectedRackId = has('d') ? device.id : -1000;
                    if (has('p')) ctx.rackMapId = device.id;
                    break;
                }
            root.layout();
        }
    if (deviceScroll >= 0)
        for (auto& child : root.children())
            if (auto* detail = dynamic_cast<ui::DetailView*>(child.get())) detail->navigateOverview(deviceScroll);
    if (devicePage >= 0)
    {
        std::function<void(ui::Widget&)> select = [&](ui::Widget& widget) {
            if (auto* face = dynamic_cast<ui::DeviceFace*>(&widget)) { if (deviceSection >= 0) face->selectSection(deviceSection); face->selectPage(devicePage); }
            if (ui::samplerFacePage(widget) >= 0) ui::selectSamplerFacePage(widget, devicePage); // DEV-14b
            if (auto* resynth = dynamic_cast<ui::ResynthEditor*>(&widget)) resynth->selectPage(devicePage);
            if (auto* lfo = dynamic_cast<ui::CurveLfoEditor*>(&widget)) lfo->selectPage(devicePage);
            for (const auto& child : widget.children()) select(*child);
        };
        select(root);
    }
    if (midiTool >= 0)
    {
        std::function<void(ui::Widget&)> show = [&](ui::Widget& widget) {
            if (auto* panel = dynamic_cast<ui::ClipControls*>(&widget)) panel->showTool((ui::midiedit::Tool) std::clamp(midiTool, 0, 17));
            for (const auto& child : widget.children()) show(*child);
        };
        show(root);
    }
    if (pianoRows > 0)
    {
        std::function<void(ui::Widget&)> zoom = [&](ui::Widget& widget) {
            if (auto* roll = dynamic_cast<ui::PianoRoll*>(&widget)) roll->view.rowHeight = pianoRows;
            for (const auto& child : widget.children()) zoom(*child);
        };
        zoom(root);
    }
    if (benchFrames > 0)
    {
        std::printf("warmup: %d frames (excluded)\n", benchWarmup);
        const double basePpb = ctx.pixelsPerBeat, baseScroll = ctx.scrollBeats;
        auto sweep = [&](int i) {
            if (benchDevices)
            {
                for (const auto& child : root.children())
                    if (auto* detail = dynamic_cast<ui::DetailView*>(child.get()))
                        detail->navigateOverview((float) (0.5 + 0.5 * std::sin((double) i * 0.05)));
                return;
            }
            if (! benchSweep)
                return;
            // zoom in and out between 0.5x and 8x of the starting zoom, scrolling a little each frame
            const double phase = std::sin((double) i * 0.35);
            ctx.pixelsPerBeat = basePpb * std::pow(4.0, phase * 0.75 + 0.25);
            ctx.scrollBeats = baseScroll + (double) i * 0.05;
        };
        if (benchGpu)
        {
            const float zoom = std::clamp(ctx.uiZoom, 0.5f, 3.0f);
            const ui::Rect logical{0, 0, (float) width / zoom, (float) height / zoom};
            const auto gpu = gfx::benchmarkMetalOffscreen((int) std::lround((float) width * scale), (int) std::lround((float) height * scale),
                                                          benchFrames, [&](SkCanvas& canvas, int i) {
                                                              sweep(i);
                                                              root.setBounds(logical);
                                                              root.tickTree();
                                                              root.setBounds(logical);
                                                              canvas.scale(scale * zoom, scale * zoom);
                                                              root.paintTree(canvas, root.context().theme);
                                                          }, benchWarmup);
            if (! gpu.ok)
            {
                std::fprintf(stderr, "error: no Metal device\n");
                return 1;
            }
            const double n = std::max(1, gpu.frames);
            std::printf("bench %d frames (Metal): %.2f ms/frame on the CPU (worst %.2f), GPU wait %.2f ms/frame\n", gpu.frames,
                        gpu.cpuMs / n, gpu.worstCpuMs, gpu.gpuWaitMs / n);
            return 0;
        }
        const auto times = gfx::benchmarkFrames(root, width, height, scale, benchFrames, sweep, benchWarmup);
        const double n = std::max(1, times.frames);
        std::printf("bench %d frames: %.2f ms/frame (tick %.2f, layout %.2f, paint %.2f), worst %.2f ms\n", times.frames,
                    (times.tickMs + times.layoutMs + times.paintMs) / n, times.tickMs / n, times.layoutMs / n, times.paintMs / n, times.worstFrameMs);
        return 0;
    }
    if (! gfx::renderToPng(root, width, height, scale, out))
    {
        std::fprintf(stderr, "error: rendering failed\n");
        return 1;
    }
    std::printf("wrote %s (%dx%d @%.1fx)\n", out.c_str(), width, height, scale);
    if (! mixChannels.empty())
    {
        // Exercise the same channel-table button after the report has been drawn.
        ui::MouseEvent click;
        click.x = 225;
        click.y = 151;
        root.dispatchMouseDown(click);
        root.dispatchMouseUp(click);
        if (! gfx::renderToPng(root, width, height, scale, mixChannels)) return 1;
        for (int i = 0; i < 3; ++i)
        {
            click.x = i == 1 ? 180.f : 365.f;
            click.y = i == 0 ? 151.f : i == 1 ? (height > 700 ? 332.f : 245.f) : 59.f;
            root.dispatchMouseDown(click);
            root.dispatchMouseUp(click);
            if (i == 1 && heavyPassage >= 0 && mixPassages > 0 && height > 700)
            {
                if (! gfx::renderToPng(root, width, height, scale, mixChannels + ".sub.png")) return 1;
                click.x = 34 + ((float) heavyPassage + .5f) * (float) (width - 68) / (float) mixPassages;
                click.y = 252;
                root.dispatchMouseDown(click);
                root.dispatchMouseUp(click);
            }
            const auto name = mixChannels + (i == 0 ? ".passage.png" : i == 1 ? ".sub.png" : ".links.png");
            if (! gfx::renderToPng(root, width, height, scale, name)) return 1;
        }
    }
    return 0;
}
