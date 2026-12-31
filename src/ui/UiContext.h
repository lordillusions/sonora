#pragma once
// Everything the views need to render and to issue commands, in one place.
// AppController fills it for the real app; tools/ui_snapshot fills only what it has.
// All pointers may be null (headless snapshot) — views must cope with that.

#include "core/AutomationEdits.h"
#include "core/DeviceGroups.h"
#include "core/Edit.h"
#include "core/Model.h"
#include "core/ToneBands.h"
#include "core/SampleReplace.h"
#include "core/Scales.h"
#include "engine/ExportFormat.h"
#include "engine/PeakCache.h"
#include "devices/native/WavetableEffects.h"
#include "midi/ControlTarget.h"
#include "ui/GridModel.h"
#include "ui/InlineEdit.h"
#include "ui/ValueEntry.h"
#include "ui/Rect.h"
#include "ui/Theme.h"
#include "ui/BrowserDrag.h"
#include "ui/BrowserTags.h"

#include <algorithm>
#include <compare>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <unordered_map>

namespace sonora::engine
{
class Transport;
class DjMixer;
class ReferencePlayer;
class ControlBank;
class MasterMonitor;
struct MasterPlan;
struct MixAdjustment;
struct MasterScanRequest;
struct MasterScanResult;
struct EngineGraph;
} // namespace sonora::engine

namespace sonora::midi
{
class MidiManager;
}
namespace sonora::dsp { struct CurveGraph; }

namespace sonora::ui
{
struct KeyEvent;
class ShortcutMap;

enum class MainView
{
    Session,
    Arrangement
};

// What the bottom panel shows: the device chain of the selected track, or the selected clip's editor.
// Export dialog (File > Export Audio): what to render and in which file format.
struct ExportSettings
{
    int target = 0;      // 0 Main, 1 All Individual Tracks, 2 + n: the track with control index n
    int range = 0;       // 0 Entire Arrangement, 1 Loop Selection, 2 Custom
    double startBar = 1.0, endBar = 5.0; // Custom range, bar numbers (the end bar is not included)
    int tail = 0;        // 0 none, 1 1 s, 2 2 s, 3 4 s, 4 8 s, 5 until silent
    bool normalize = false, mono = false, dither = true;
    engine::ExportFormat format = engine::ExportFormat::Wav;
    int mp3Kbps = 320, oggKbps = 192;
    int& bitrate() { return format == engine::ExportFormat::Mp3 ? mp3Kbps : oggKbps; }
    int bitDepth = 24;   // 16, 24, 32 (float, WAV only)
};

// Progress / outcome of the export that is running or finished (written by the app, read by the dialog).
struct ExportState
{
    bool mixCheck = false;
    bool masterScan = false; // in-memory analysis, never writes an audio file
    enum class Phase { Idle, Running, Done, Failed } phase = Phase::Idle;
    float progress = 0.0f;
    std::string message;           // failure reason or short status
    std::string detail;            // current render phase
    bool cancelling = false;
    std::vector<std::string> files;
    float integratedLufs = -200.0f, loudnessRange = 0.0f, truePeakDb = -200.0f, samplePeakDb = -200.0f;
    double seconds = 0.0;
};

// COL-5: a collab session as the views see it (filled by app/AppCollab.cpp; plain data, no collab types).
struct CollabView
{
    enum class State { None, Starting, Joining, Active, Reconnecting, Ended };
    enum class Role { Host, Editor, Listener };
    struct Participant
    {
        int id = 0;
        std::string name;
        Role role = Role::Editor;
        int color = 0;      // index into collabColor()
        bool self = false;
        std::string safetyCode; // four words to compare with this person ("" for yourself)
        bool hasChat = true;    // false: an older Sonora that can't see the chat (COL-9)
        bool micOn = false, talking = false, mutedHere = false; // COL-7 voice (mutedHere: only on this machine)
        bool cameraOn = false;                                  // COL-8
    };
    // COL-8: the latest frame of someone's camera (opaque BGRA rows; shared with the decoder, never copied).
    struct VideoTile
    {
        int id = 0;
        std::string name;
        int color = 0;
        bool self = false, micOn = false, talking = false;
        int width = 0, height = 0;
        std::shared_ptr<const std::vector<uint32_t>> pixels;
        uint64_t serial = 0; // new frame when it changes
    };
    // COL-9: one line of the session chat.
    struct ChatLine
    {
        int author = 0;
        std::string name, text;
        int color = 0;
        int64_t timeMs = 0;
        bool self = false, pending = false, history = false;
        std::string failed; // own line the host did not pass on, and why
    };
    // What the host allows (COL-9). Before a session: the saved defaults for the next one.
    struct Policy
    {
        bool chat = true, voice = true, video = true;
    };
    // Another participant's pointer and selection, in musical coordinates.
    struct Cursor
    {
        int id = 0;
        std::string name;
        int color = 0;
        int view = 0;          // 0 Arrangement, 1 Session, 2 clip editor
        int trackId = -1;
        double beat = -1.0;
        int pitch = -1;
        int clipUid = -1;      // the clip they have open
        int selectedClipUid = -1;
        int selectedTrackFrom = -1, selectedTrackTo = -1; // track ids
        double selectionStart = -1.0, selectionEnd = -1.0;
        float age = 0.0f;      // seconds since it last moved (fades out)
    };
    struct LanSession
    {
        std::string label, address;
    };
    State state = State::None;
    bool host = false, canEdit = true, followTransport = true, networkAvailable = false;
    std::string sessionName, status, invite, endedReason;
    float progress = -1.0f;
    std::vector<Participant> participants;
    std::vector<Cursor> cursors;
    std::vector<std::pair<std::string, std::string>> joinRequests; // peer, name
    std::vector<LanSession> lanSessions;
    std::vector<std::string> notices; // newest last
    std::string displayName, relayUrl;
    bool relayIsDefault = true; // relayUrl is the project's server (the panel then names no address)
    bool shareOnLan = false;    // the panel's choice before sharing: internet (default) or this Wi-Fi
    Policy policy;              // in a session: the session's; before: the defaults
    std::vector<ChatLine> chat; // oldest first
    int unread = 0;             // lines from others since the chat was last open
    bool chatAvailable = false;
    std::string chatUnavailable; // why the composer is off
    bool voiceSupported = false, videoSupported = false; // COL-7 / COL-8 built in
    // COL-7 voice: this person's mic and options.
    bool voiceAvailable = false;
    std::string voiceUnavailable;
    bool micOn = false, pushToTalk = false, pushToTalkHeld = false, duck = true, talking = false, noMicInput = false;
    float micLevel = 0.0f; // linear peak
    // COL-8 camera.
    bool videoAvailable = false, cameraOn = false, showVideo = true;
    std::string videoUnavailable;
    std::vector<VideoTile> videoTiles; // this person's preview first
    bool active() const { return state != State::None && state != State::Ended; }
};

// The participant palette (COL-5): distinct, readable on the light and dark themes. 0 is the host.
inline uint32_t collabColor(int index)
{
    static constexpr uint32_t colors[] = {0xff2f80edu, 0xffeb5757u, 0xff27ae60u, 0xfff2994au, 0xff9b51e0u, 0xff00a3a3u, 0xffd94f9bu, 0xff8d6e00u};
    return colors[((index % 8) + 8) % 8];
}

enum class DetailTab
{
    Devices,
    Clip,
    Monitor // loudness, spectrum, scope and stereo meters of the Main output
};

struct UiContext
{
    Theme theme;
    engine::DjMixer* dj = nullptr;
    engine::ReferencePlayer* referencePlayer = nullptr;
    bool mastering = false;
    std::vector<int> masterBypassIds;
    std::function<void()> toggleMastering;
    std::function<void(const std::vector<engine::MixAdjustment>&)> applyMixAdjustments;
    double masterCue = -1; // explicit start marker on the Master overview
    std::function<void(const engine::MasterPlan&)> applyMasterPlan;
    std::function<uint64_t()> masterVersion;
    std::function<void(const engine::MasterScanRequest&, std::function<void(const engine::MasterScanResult&)>)> scanMaster;
    std::function<void(const std::vector<int>&, const model::ToneGains&)> distributeTones;
    std::function<void(int, int, float)> addMasterDevice; // track, tone range (-1 for Main chain), initial dB
    bool djVisible = false, assistantVisible = false;
    std::function<void()> toggleDj, toggleAssistant;
    std::function<void(const std::vector<std::string>&, int)> djEnqueue;

    // Width of the Arrangement track headers: title + [I/O] + mixer + meters.
    float arrangementHeaderWidth() const { return theme.metrics.arrangementHeaderWidth - (ioVisible ? 0.0f : 81.0f); }

    // ---- data (not owned)
    const model::Song* song = nullptr;
    engine::Transport* transport = nullptr;
    std::shared_ptr<engine::ControlBank> controls;
    engine::EngineGraph* graph = nullptr; // latest graph: device processors for the detail view
    midi::MidiManager* midi = nullptr;

    std::string trackDisplayName(int index) const { return song ? model::displayTrackName(*song, index) : std::string{}; }

    // ---- UI state
    MainView mainView = MainView::Arrangement;
    int selectedTrack = 0;     // ControlBank index space: tracks..., returns..., main
    int selectedSessionScene = 0;
    int launchedScene = -1; // the last scene launched from anywhere; "next scene" continues below it
    bool sessionTrackSelection = false; // header/range selection, separate from the track containing the focused clip
    bool browserVisible = true;
    bool detailVisible = true;
    bool automationVisible = false; // arrangement automation lanes are on (UI-5)
    // UI-46: control indices whose automation lane shows while automationVisible; empty shows every track's lane.
    // A (Automation Mode) toggles only the selected track's lane.
    std::vector<int> automationTracks;
    static constexpr float automationLaneHeight = 70.0f;
    bool showsAutomation(int controlIndex) const
    {
        return automationVisible
               && (automationTracks.empty() || std::find(automationTracks.begin(), automationTracks.end(), controlIndex) != automationTracks.end());
    }
    // UI-65: each track's automation lanes, top to bottom, as the target id each one shows (Live's lanes below the track).
    // A track without an entry has one lane that picks its own target. Ids below -1 are plugin parameters the set does not
    // list yet (AutomationEditor::pendingTargetId). Kept while lanes are hidden, like Live keeps them folded.
    std::map<int, std::vector<int>> automationLaneTargets;
    bool automationAutomatedOnly = false; // "Show Automated Parameters Only" at the bottom of the lane choosers
    // UI-88: View > Show This Track's Automation Only (Opt+Shift+A) shows one track's automated lanes and no other track's.
    // The lanes shown before it, restored when it is toggled off. Stale once the lanes changed in between (see
    // AutomationEditor::trackAutomationOnlyActive).
    struct AutomationOnlyTrack
    {
        const model::Song* song = nullptr;
        int track = -1;
        bool visible = false;
        std::vector<int> tracks;
        std::map<int, std::vector<int>> laneTargets;
    };
    std::optional<AutomationOnlyTrack> automationOnlyTrack;
    int automationLaneCount(int controlIndex) const
    {
        const auto it = automationLaneTargets.find(controlIndex);
        return it == automationLaneTargets.end() || it->second.empty() ? 1 : (int) it->second.size();
    }
    float automationHeight(int controlIndex) const
    {
        return showsAutomation(controlIndex) ? automationLaneHeight * (float) automationLaneCount(controlIndex) : 0.0f;
    }
    // Shows or hides the automation lane of one track (the A key and View > Automation Mode).
    void toggleAutomationLane(int controlIndex)
    {
        if (! automationVisible) automationTracks.clear();
        if (showsAutomation(controlIndex))
        {
            if (automationTracks.empty()) automationVisible = false; // "every track" mode: A turns it off
            else automationTracks.erase(std::remove(automationTracks.begin(), automationTracks.end(), controlIndex), automationTracks.end());
            if (automationTracks.empty()) automationVisible = false;
        }
        else
        {
            automationTracks.push_back(controlIndex);
            automationVisible = true;
        }
        if (! automationVisible) selectedAutomationTrack = -1;
    }
    bool ioVisible = true;
    bool mixerVisible = true;
    bool sendsVisible = true;
    std::unordered_map<std::string, std::array<int, 2>> pluginPadAssignments; // per-document UI bindings
    int countInBars = 0; // persistent application preference: 0, 1, 2, 4
    std::function<void(int)> setCountInBars;
    std::function<int()> audioInputChannelCount;
    std::function<std::vector<std::pair<std::string, std::string>>()> midiInputDevices; // id, display name
    std::function<void(int track, bool armed)> armTrack;
    int selectedAutomationTrack = -1;
    int selectedDeviceId = -1;     // device (Device View) the user last clicked on the selected track; Delete removes it
    // Deletes the selected device through applyEdit. False when nothing is selected.
    bool deleteSelectedDevice()
    {
        if (song == nullptr || ! applyEdit || selectedDeviceId < 0) return false;
        const auto* track = trackAt(selectedTrack);
        if (track == nullptr) return false;
        const int id = selectedDeviceId;
        for (const auto& d : track->devices)
            if (d.id == id)
            {
                selectedDeviceId = -1;
                applyEdit(model::removeDevice(*song, selectedTrack, id));
                return true;
            }
        return false;
    }
    // DEV-15c: device multi-selection in the Device View (Shift+click = range, Cmd+click = toggle on a device's title), for
    // Group (Cmd+G) / Ungroup (Shift+Cmd+G). The selected devices are in one list of `deviceSelectionTrack`: the track's chain
    // (path {}) or a rack chain (path {rack index, chain index}, model::deviceListAt). On the track's chain selectedDeviceId
    // is the device clicked last and always part of the selection.
    int deviceSelectionTrack = -1, deviceSelectionAnchor = -1;
    std::vector<int> deviceSelectionPath;
    std::set<int> deviceSelection;
    std::function<void()> groupSelectedDevices, ungroupSelectedDevice;
    std::function<bool()> deviceChainFocused; // the Device View has the keyboard focus (Cmd+G groups devices, not tracks)
    void selectDevice(int track, const std::vector<int>& path, int id, bool shift, bool cmd)
    {
        const auto* t = song != nullptr ? trackAt(track) : nullptr;
        const auto* list = t != nullptr ? model::deviceListAt(*t, path) : nullptr;
        if (list == nullptr) return;
        const auto indexOf = [list](int deviceId) {
            for (size_t i = 0; i < list->size(); ++i) if ((*list)[i].id == deviceId) return (int) i;
            return -1;
        };
        if (indexOf(id) < 0) return;
        const bool same = deviceSelectionTrack == track && deviceSelectionPath == path && track == selectedTrack;
        if (! same || (! shift && ! cmd))
        {
            deviceSelection = {id};
            deviceSelectionAnchor = id;
        }
        else if (shift)
        {
            const int anchor = indexOf(deviceSelectionAnchor) >= 0 ? indexOf(deviceSelectionAnchor) : indexOf(id);
            const int at = indexOf(id);
            deviceSelection.clear();
            for (int i = std::min(anchor, at); i <= std::max(anchor, at); ++i) deviceSelection.insert((*list)[(size_t) i].id);
        }
        else if (deviceSelection.count(id) > 0 && deviceSelection.size() > 1) deviceSelection.erase(id);
        else { deviceSelection.insert(id); deviceSelectionAnchor = id; }
        deviceSelectionTrack = selectedTrack = track;
        deviceSelectionPath = path;
        if (path.empty()) selectedDeviceId = deviceSelection.count(id) > 0 ? id : *deviceSelection.begin();
        else selectedDeviceId = -1; // Delete removes track-level devices only
    }
    // The selected devices of the selection's list, in chain order (empty when that list is gone).
    std::vector<int> selectedDeviceIds() const
    {
        std::vector<int> out;
        const auto* t = song != nullptr ? trackAt(selectedTrack) : nullptr;
        if (t == nullptr) return out;
        const bool valid = deviceSelectionTrack == selectedTrack;
        const auto* list = model::deviceListAt(*t, valid ? deviceSelectionPath : std::vector<int>{});
        if (list == nullptr) return out;
        const bool topLevel = ! valid || deviceSelectionPath.empty();
        for (const auto& d : *list)
        {
            const bool picked = topLevel ? (d.id == selectedDeviceId || (valid && deviceSelection.count(selectedDeviceId) > 0 && deviceSelection.count(d.id) > 0))
                                         : deviceSelection.count(d.id) > 0;
            if (picked) out.push_back(d.id);
        }
        return out;
    }
    std::vector<int> selectedDevicePath() const
    {
        return deviceSelectionTrack == selectedTrack ? deviceSelectionPath : std::vector<int>{};
    }
    // Whether Group / Ungroup apply to the device selection (adjacent devices that fit one rack / one rack with one chain).
    bool canGroupSelectedDevices() const
    {
        const auto* t = song != nullptr ? trackAt(selectedTrack) : nullptr;
        const auto* list = t != nullptr ? model::deviceListAt(*t, selectedDevicePath()) : nullptr;
        int first = 0, count = 0;
        return list != nullptr && ! t->frozen && ! t->deactivated && model::groupableDevices(*list, selectedDeviceIds(), first, count)
               && ! model::groupRackType(*list, first, count).empty();
    }
    bool canUngroupSelectedDevice() const
    {
        const auto* t = song != nullptr ? trackAt(selectedTrack) : nullptr;
        const auto* list = t != nullptr ? model::deviceListAt(*t, selectedDevicePath()) : nullptr;
        const auto ids = selectedDeviceIds();
        if (list == nullptr || t->frozen || t->deactivated || ids.size() != 1) return false;
        for (const auto& d : *list) if (d.id == ids.front()) return model::canUngroupDevice(d);
        return false;
    }
    bool isDeviceSelected(int track, const std::vector<int>& path, int id) const
    {
        if (track != selectedTrack || path != selectedDevicePath()) return false;
        if (path.empty() && id == selectedDeviceId) return true;
        const auto ids = selectedDeviceIds();
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    }
    // Track multi-selection (Shift = range, Cmd = toggle on a track header): the extra tracks besides `selectedTrack`.
    std::set<int> trackSelection;
    int trackSelectionAnchor = -1;
    struct TrackDrag
    {
        const model::Song* song = nullptr;
        uint64_t structure = 0;
        std::vector<int> tracks;
    };
    std::optional<TrackDrag> trackDrag; // Root owns motion, target preview, cancellation and commit
    void beginTrackDrag()
    {
        if (song && ! recording && ! recordingRequested)
            trackDrag = TrackDrag{song, trackStructure(), selectedTrackIndices()};
    }
    bool isTrackSelected(int index) const { return index == selectedTrack || trackSelection.count(index) > 0; }
    void selectTrack(int index, bool shift, bool cmd)
    {
        if (shift)
        {
            const int anchor = trackSelectionAnchor >= 0 ? trackSelectionAnchor : selectedTrack;
            trackSelection.clear();
            for (int i = std::min(anchor, index); i <= std::max(anchor, index); ++i)
                trackSelection.insert(i);
            selectedTrack = index;
            trackSelectionAnchor = anchor;
        }
        else if (cmd)
        {
            if (trackSelection.empty())
                trackSelection.insert(selectedTrack);
            if (trackSelection.count(index) > 0 && trackSelection.size() > 1)
            {
                trackSelection.erase(index);
                selectedTrack = *trackSelection.begin();
            }
            else
            {
                trackSelection.insert(index);
                selectedTrack = index;
            }
            trackSelectionAnchor = selectedTrack;
        }
        else
        {
            trackSelection.clear();
            selectedTrack = trackSelectionAnchor = index;
        }
    }
    // The selected tracks (never returns or main), sorted.
    std::vector<int> selectedTrackIndices() const
    {
        std::set<int> all = trackSelection;
        all.insert(selectedTrack);
        std::vector<int> out;
        for (int i : all)
            if (i >= 0 && i < numTracks())
                out.push_back(i);
        return out;
    }
    std::function<void()> groupSelectedTracks, ungroupSelectedTracks; // Cmd+G / Shift+Cmd+G
    std::function<void()> duplicateSelectedTracks;
    std::function<void()> deleteSelectedTracks;
    std::vector<int> selectedChannelIndices() const
    {
        auto all = trackSelection; all.insert(selectedTrack);
        std::vector<int> result;
        for (int index : all) if (index >= 0 && index < numTracks() + numReturns()) result.push_back(index);
        return result;
    }
    GridSettings arrangementGrid; // Options > Narrow/Widen/Triplet/Snap/Fixed Grid of the Arrangement
    GridSettings clipGrid;        // the same for the MIDI note editor and clip envelopes
    bool clipEditorFocused = false; // the last editor clicked: true = note/envelope editor, false = Arrangement
    GridSettings& activeGrid() { return mainView == MainView::Session || clipEditorFocused ? clipGrid : arrangementGrid; }
    double pixelsPerBeat = 14.0; // arrangement horizontal zoom
    bool waveformZoomEnabled = true;
    float waveformZoom = 1.0f; // display amplitude only; never changes clip/audio gain
    double scrollBeats = 0.0;    // arrangement horizontal scroll
    struct TimeSelection
    {
        bool active = false;
        double start = 0, end = 0;
        int firstTrack = -1, lastTrack = -1;
        bool wholeClip = false; // One click selects time but keeps clip-specific gestures, menus and Cmd+E.
    };
    TimeSelection arrangementSelection;
    // Bounce to New Track renders only this range when the Arrangement time selection (e.g. part of a clip) covers the
    // track; nullopt renders the whole track.
    std::optional<std::pair<double, double>> bounceSelection(int trackIndex) const
    {
        const auto& range = arrangementSelection;
        if (! range.active || mainView != MainView::Arrangement || trackIndex < range.firstTrack || trackIndex > range.lastTrack
            || range.end - range.start <= 1e-6)
            return std::nullopt;
        return std::make_pair(std::max(0.0, range.start), range.end);
    }
    double arrangementCursor = -1; // insertion position, independent of the moving playback cursor
    float scrollTracksY = 0.0f;  // vertical scroll (both views)
    float sessionScrollX = 0.0f, sessionScrollY = 0.0f; // Session grid: track columns / scene rows (saved with the set, UI-57)
    std::string statusText = "Ready";
    // Start/end of a clip being dragged in the Arrangement; the status bar shows it instead of the selection while set.
    std::optional<std::pair<double, double>> dragRange;
    // The range the status bar reads out at its right (Live): a dragged clip, the time selection or the selected
    // Arrangement clip; nullopt when nothing in Arrangement time is selected.
    std::optional<std::pair<double, double>> statusRange() const
    {
        if (dragRange) return dragRange;
        if (song == nullptr || mainView != MainView::Arrangement) return std::nullopt;
        if (arrangementSelection.active && arrangementSelection.end - arrangementSelection.start > 1e-9)
            return std::make_pair(arrangementSelection.start, arrangementSelection.end);
        if (selectedClipScene < 0)
            if (const auto* clip = selectedClip()) return std::make_pair(clip->currentStart, clip->currentEnd);
        return std::nullopt;
    }
    std::vector<std::string> buildLog;
    // UI-51: work the user waits for (opening a set, starting plug-ins, scans). While a task is open the status bar shows
    // the newest one with an activity indicator, the launch splash mirrors it and, unless the task runs in the background
    // while the user keeps working (scans, stems), the canvas shows the busy cursor.
    struct BusyTask { int id = 0; std::string text; float progress = -1; /* 0..1, < 0 unknown */ bool background = false; };
    std::vector<BusyTask> busyTasks;
    int nextBusyId = 1;
    int beginBusy(std::string text, bool background = false)
    {
        busyTasks.push_back({nextBusyId, std::move(text), -1.0f, background});
        return nextBusyId++;
    }
    void updateBusy(int id, std::string text, float progress = -1.0f)
    {
        for (auto& task : busyTasks)
            if (task.id == id) { task.text = std::move(text); task.progress = progress; }
    }
    void endBusy(int id)
    {
        std::erase_if(busyTasks, [id](const BusyTask& task) { return task.id == id; });
    }
    const BusyTask* currentBusy() const { return busyTasks.empty() ? nullptr : &busyTasks.back(); }
    bool waitingForBusy() const
    {
        return std::any_of(busyTasks.begin(), busyTasks.end(), [](const BusyTask& task) { return ! task.background; });
    }
    double cpuUsage = 0.0;
    // UI-82: the CPU meter details (click the CPU box in the control bar). AppController fills it from
    // engine::AudioEngine::loadStats() and the per-track TrackControls::cpuMicros (ENG-14e).
    struct CpuView
    {
        float current = 0, average = 0, peak = 0; // render time of a block / its buffer time
        uint32_t overruns = 0;                    // blocks over their buffer time since the last reset
        int deviceDropouts = -1;                  // the audio driver's own count since the reset (-1: not reported)
        double sampleRate = 0, inputLatencyMs = 0, outputLatencyMs = 0;
        int bufferSize = 0;
        float bufferMicros = 0;
        int threads = 1, helpers = 0;             // threads on the last block; helper threads running
        bool multiCore = true, parallel = false, workgroup = false;
        bool overloaded = false;                  // an overrun in the last two seconds: the CPU box turns red
        struct Track { int index = 0; std::string name; int colorIndex = 0; float micros = 0; };
        std::vector<Track> tracks;                // tracks, returns and Main by cost, highest first
    };
    CpuView cpu;
    bool cpuPanelOpen = false;
    // LIB-6 File Manager > Missing Media Files (MissingMediaPanel, docked at the right like the reference's), filled by
    // AppController (app/AppMissingMedia.cpp). The status bar shows the reference's alert while `missing` > 0; a click opens it.
    struct MissingMediaView
    {
        struct Candidate { std::string path; bool sizeMatches = false, crcMatches = false, dateMatches = false; };
        struct Row
        {
            std::string name, expectedPath;
            std::string location = "Missing"; // or where it was found: "Project", "Search Folder", "Library", "Chosen"
            std::string foundPath;            // the file the set uses now (resolved rows)
            std::vector<Candidate> candidates;
            std::vector<std::string> uses;    // "Track > clip / device"
            bool resolved = false;
        };
        std::vector<Row> rows;            // missing files first, then the ones found since the set opened
        int referenced = 0, missing = 0;  // distinct sample files the set references / of them missing now
        bool searching = false;
        int scanned = 0;                  // files looked at by the running search
        std::string result;               // what the last search did ("Found 21 of 22 files")
        std::string searchFolder;         // "Search Folder" (Set Folder...), persisted
        bool searchFolderOn = false, searchProjectOn = true, searchLibraryOn = true;
        bool searchOnOpen = true;         // Sonora: search on its own when a set opens (verified matches only)
    };
    MissingMediaView missingMedia;
    bool missingMediaOpen = false;
    std::function<void()> missingMediaSearch;                        // Go
    std::function<void()> missingMediaSetFolder;                     // Set Folder (a native folder chooser)
    std::function<void()> missingMediaOptionsChanged;                // a Yes / No switch changed (persisted)
    std::function<void(int row, int candidate)> missingMediaChoose;  // use this candidate for the row
    std::function<void(int row)> missingMediaLocate;                 // the row's hot-swap button: choose the file by hand
    std::function<void(int row, const std::string& path)> missingMediaUseFile; // a browser sample dropped on the row
    Rect cpuAnchor; // the CPU box in root coordinates (the panel opens under it)
    std::function<void()> resetCpuStats;
    std::function<void(bool)> setMultiCore;
    int midiActivityFrames = 0;
    std::vector<std::string> projectFiles; // .als found in the user's folders (browser "Places")
    std::vector<std::string> pluginNames;  // scanned plugins (browser "Plug-ins")
    struct BrowserPlugin { std::string label, identifier, vendor, format; bool instrument = false; std::string category{}; };
    std::vector<BrowserPlugin> browserPlugins;
    // LIB-2: the reference library's device presets (io::scanDevicePresets, read on a worker): listed under their device in
    // Instruments / Audio Effects / MIDI Effects and, for instruments, in Sounds by folder. Sorted by device tag, folder,
    // name. Advance browserContentRevision after publishing.
    struct BrowserPreset { std::string path, name, folder, deviceTag, deviceName; };
    std::vector<BrowserPreset> devicePresets;
    BrowserTags browserTags;
    std::function<void()> browserTagsChanged;
    std::optional<BrowserDrag> browserDrag;
    float browserDragX = 0, browserDragY = 0;
    // scene == -1: Arrangement at beat; scene >= 0: Session slot. Devices append to the track.
    std::function<void(const BrowserDrag&, int track, double beat, int scene)> dropBrowserItem;
    // Native sample/chain editing; message thread. chain == -1 addresses a top-level sampler.
    std::function<void(const BrowserDrag&, int track, int device, int chain, int zone, int child)> dropDeviceItem;
    std::function<void(int track, int device, std::function<void(model::Device&)>, std::string)> editDevice;
    // PLG-22: the Sidechain panel's Gain (linear) / Mix (0..1) into the model, without rebuilding the device (it already
    // runs with them) and without an undo step per knob move, like the other live device knobs.
    std::function<void(int track, int device, float gain, float mix)> setDeviceSidechainLevels;
    std::set<int> sidechainPanelsClosed; // PLG-22: device ids whose Sidechain panel the arrow folded away
    std::function<void(int track, int device, int oscillator, const std::string& path, int chain, int child)> importWavetable;
    std::function<void(int track, int device, int oscillator, const std::string& path, int chain, int child)> importOscillatorMedia;
    std::function<void(int track, int device, const std::string& path, int chain, int child)> importWavetablePreset;
    std::function<void(int track, int device, int lfo, const dsp::CurveGraph&, int chain, int child)> editWavetableLfo;
    std::function<void(int track, int device, int slot, bool auxiliary, const dsp::CurveGraph&, bool enabled, int chain, int child)> editWavetableModulationCurve;
    struct WavetableModulationView
    {
        int page = 0, selectedSlot = 0;
        bool auxiliary = false, curveOpen = false;
    };
    std::unordered_map<int, WavetableModulationView> wavetableModulationViews;
    struct WavetableRoutingView { int page = 0; bool sources = true; };
    std::unordered_map<int, WavetableRoutingView> wavetableRoutingViews;
    std::function<void(int track, int device, const devices::WavetableEffects::Configuration&, int chain, int child)> setWavetableEffects;
    std::function<void(int track, int device, devices::WavetableEffects::ModuleId, const std::string& path, int chain, int child)> importWavetableImpulseResponse;
    struct WavetableFxView
    {
        int bus = 0, workflow = 0;
        uint32_t module = 0;
        int band = -1, chainPage = 0, controlsPage = 0;
        bool inspectorState = false, inspector = false;
        int section = 0, instance = 0, page = 0;
    };
    std::map<int, WavetableFxView> wavetableFxViews;
    int selectedRackId = -1, selectedRackChain = 0;
    int rackMacroToMap = 0;
    std::map<int, int> drumPadBanks;
    // UI-66: a rack's view switches (left strip, zone tabs), keyed by device id like drumPadBanks and seeded from the
    // set's own switches when the rack is first shown. zones: 0 hidden, 1 Key, 2 Velocity, 3 Chain selector.
    struct RackView { bool macros = true, chains = false; int zones = 0; };
    std::map<int, RackView> rackViews;
    int rackMapId = -1; // UI-66: the rack whose macro Map mode is on, -1 none
    // DEV-14b: the Sampler face's view state not saved by the set: the selected sample layer (-1: the part the set marks
    // <Selection>) and the zone editor's tab (0 Key, 1 Velocity, 2 Selector). Keyed by device id like rackViews.
    struct SamplerView { int part = -1; int zoneTab = 0; };
    std::map<int, SamplerView> samplerViews;
    // DEV-14b: writes a device's plain view leaf (the Sampler's ViewSettings/SelectedPage, ZoneEditorVisible ...) into the
    // model so the set saves it, without an undo step or a new processor. `chain` / `child` < 0: a track-level device.
    std::function<void(int track, int device, int chain, int child, const std::string& key, double value)> setDeviceViewValue;
    // Sonora Prism editor placement (UI-27): a floating window or docked in the device chain, chosen per instance.
    // Keyed by track id + device ids because imported device ids repeat across tracks. View state only: never saved.
    struct WavetableKey
    {
        int trackId = -1, deviceId = -1; // the track-level device (the rack, for a Wavetable inside a rack chain)
        int chain = -1, childId = -1;    // rack chain index and the Wavetable's own id, -1 at track level
        auto operator<=>(const WavetableKey&) const = default;
    };
    bool wavetableFloatingDefault = false;          // the app floats every editor not docked by hand; tests/snapshots dock
    std::map<WavetableKey, bool> wavetableFloating; // explicit choices: true floating, false docked
    uint64_t wavetablePlacementRevision = 0;        // the device chain rebuilds when a choice changes
    std::function<void(const WavetableKey&)> openWavetableWindow;  // shows or raises the floating editor
    std::function<void(const WavetableKey&)> closeWavetableWindow; // asynchronous: may be called from inside that window
    std::function<void(const WavetableKey&)> openHushWindow; // PLG-14g: the built-in Sonora Hush face in its own window
    std::function<void(const WavetableKey&)> openKickstractTimeline; // PLG-17e: a Kickstract's timeline in its own window
    std::function<void(const WavetableKey&)> openProFaceWindow; // PLG-23: Stutter, Sweep or Phase Align in its own window
    bool isWavetableFloating(const WavetableKey& key) const
    {
        const auto found = wavetableFloating.find(key);
        return found == wavetableFloating.end() ? wavetableFloatingDefault : found->second;
    }
    void setWavetableFloating(const WavetableKey& key, bool floating)
    {
        wavetableFloating[key] = floating;
        ++wavetablePlacementRevision;
    }
    // UI-83: a Sonora Curve LFO shows only its graph in the chain ("mini" face) or its full face, per instance, with the
    // same keys. (A Prism's mini view is its floating placement above.) Session choices win; without one the device's
    // IsExpanded leaf (saved with the set) decides, then the default (tests/snapshots can fold every instance).
    std::map<WavetableKey, bool> deviceMinimized;
    bool deviceMinimizedDefault = false;
    bool isDeviceMinimized(const WavetableKey& key, const model::Device* device = nullptr) const
    {
        if (const auto found = deviceMinimized.find(key); found != deviceMinimized.end()) return found->second;
        if (device != nullptr)
            if (const auto leaf = device->plain.find("IsExpanded"); leaf != device->plain.end()) return leaf->second < 0.5;
        return deviceMinimizedDefault;
    }
    void setDeviceMinimized(const WavetableKey& key, bool minimized)
    {
        deviceMinimized[key] = minimized;
        ++wavetablePlacementRevision; // the chain rebuilds the box with the other face
    }
    // A track-level edit gives the device a fresh id; its placement and fold state (and nested ones) follow it.
    void renameWavetableDevice(int trackId, int oldId, int newId)
    {
        const auto rename = [&](std::map<WavetableKey, bool>& states) {
            std::map<WavetableKey, bool> renamed;
            for (const auto& [key, state] : states)
            {
                auto moved = key;
                if (key.trackId == trackId && key.deviceId == oldId) moved.deviceId = newId;
                renamed[moved] = state;
            }
            states = std::move(renamed);
        };
        rename(wavetableFloating);
        rename(deviceMinimized);
    }
    std::optional<WavetableKey> wavetableKey(int track, int device, int chain = -1, int child = -1) const
    {
        const auto* t = trackAt(track);
        if (t == nullptr || device < 0 || (size_t) device >= t->devices.size()) return std::nullopt;
        const auto& top = t->devices[(size_t) device];
        if (chain < 0) return WavetableKey{t->id, top.id, -1, -1};
        if ((size_t) chain >= top.chains.size() || child < 0 || (size_t) child >= top.chains[(size_t) chain].devices.size())
            return std::nullopt;
        return WavetableKey{t->id, top.id, chain, top.chains[(size_t) chain].devices[(size_t) child].id};
    }

    // ---- browser (UI-6)
    // UI-54: advance after publishing projectFiles, browserPlugins, browserFiles or folder children.
    // Message-thread only; the browser retains its derived rows/tags until the source changes.
    uint64_t browserContentRevision = 0;
    struct BrowserFile { std::string path; bool directory = false; };
    std::vector<BrowserFile> browserFiles;
    std::map<std::string, std::vector<BrowserFile>> browserFolderChildren;
    std::vector<std::string> browserPlaces;
    std::string browserFolder;
    bool browserLoading = false;
    // UI-6b: every file and folder below browserSearchRoot (recursive), read on a worker for searching a folder.
    std::string browserSearchRoot;
    std::vector<BrowserFile> browserSearchFiles;
    bool browserSearchLoading = false;
    std::function<void(const std::string&)> openBrowserFolder, expandBrowserFolder, indexBrowserFolder, previewSample;
    std::function<void()> addBrowserFolder;
    // LIB-3: a file the browser shows on its next tick: it opens the file's folder (whichever Place holds it, or the folder
    // itself) and selects and scrolls to the file's row. Set through ui::showInBrowser (ui/SampleFiles.h).
    std::string browserReveal;
    // LIB-4 Show Similar Files: the browser's "Similar to" list, filled by the app from a worker (engine/SoundSimilarity).
    struct SimilarSamples
    {
        bool active = false, running = false;
        std::string reference;                // the file the results sound like
        model::ClipLocation clip{};           // the clip the search came from (uid -1: a browser row): Enter/Swap replace its file
        int done = 0, total = 0;              // progress while running
        std::vector<std::pair<std::string, float>> results; // path, distance; nearest first
        std::string message;                  // why nothing was found
        uint64_t revision = 0;                // advance after any change
    };
    SimilarSamples similarSamples;
    // LIB-4c: the library sound index (Places, the Samples folder, User Library, packs, the reference's Core Library sounds)
    // that Show Similar Files ranks against. Built in the background by the app; `indexed` = sounds described so far.
    struct SoundIndex
    {
        bool running = false;
        int done = 0, total = 0, indexed = 0;
    };
    SoundIndex soundIndex;
    // LIB-5c: Replace Sample... opens the browser on the clip's similar list with a "Replace sample of <clip>" bar (like the
    // reference's Hot-Swap): while it is up, double-click / Enter on any sample row (similar list, folders, search results)
    // puts that file into the clip in the remembered scope. Its x, Escape (with nothing else to clear) or the clip going away
    // ends it.
    struct SampleSwap
    {
        bool active = false;
        model::ClipLocation clip{};
    };
    SampleSwap sampleSwap;
    std::function<void(const std::string& path, const model::ClipLocation& clip)> findSimilarSamples;
    std::function<void()> cancelSimilarSamples; // also leaves the list
    // LIB-5: replacing a clip's sample. The scope is remembered (This Clip / All Clips on This Track / All Clips in the Set).
    model::SampleScope sampleReplaceScope = model::SampleScope::Track; // LIB-5d: every clip of the file on the track
    std::function<void(const model::ClipLocation&, const std::string& path)> replaceClipSample; // decodes on a worker
    // The next (+1) / previous (-1) file of the similar list (searched first when needed) replaces the clip's file.
    std::function<void(const model::ClipLocation&, int direction)> swapSimilarSample;
    // ---- LIB-1 sample packs (docs/SAMPLE_PACKS.md): the Browser's Packs list, filled by app/AppSamplePacks.cpp.
    struct SamplePack
    {
        enum class State { Available, Queued, Downloading, Verifying, Installing, Installed, Update, Failed };
        std::string id, name, version, description, licence, folder, message; // folder: set when installed
        std::vector<std::string> styles, types;
        int64_t bytes = 0, received = 0; // archive size; downloaded so far (a paused download keeps it)
        State state = State::Available;
        std::string credit = {}; // PLG-27h: the credit line music made with this pack needs (CC BY); empty: none needed
    };
    // Off: no feed/key in this build. Hidden: nothing fetched until the user asks ("Get Packs...").
    enum class SamplePackList { Off, Hidden, Loading, Ready, Failed };
    SamplePackList samplePackList = SamplePackList::Off;
    std::string samplePackListMessage, samplePacksRoot;
    std::vector<SamplePack> samplePacks;
    std::map<std::string, BrowserTags::Tags> samplePackFileTags; // installed file path -> its pack's and pack.json's tags
    std::function<void()> showSamplePackList, refreshSamplePacks;
    std::function<void(const std::string& id)> downloadSamplePack, cancelSamplePack, removeSamplePack;
    // ---- SPL: Splice browser integration (docs/SPLICE_INTEROP.md). Off by default; filled by app/AppSplice.cpp.
    struct SpliceRow
    {
        std::string uuid, name, fileName, pack, provider, musicalKey, chordType, category, previewUrl;
        std::vector<std::string> tags;
        double bpm = 0;
        int durationMs = 0, priceCredits = 0;
        bool licensed = false, loop = false;
        std::string localPath; // set once the WAV is downloaded (placement / repeat preview)
        enum class Busy { None, Previewing, Buying, Downloading } busy = Busy::None;
    };
    enum class SpliceAuth { Disabled, LoggedOut, AwaitingLogin, LoggedIn, Error };
    struct SpliceState
    {
        bool enabled = false;               // the Preference (off by default)
        SpliceAuth auth = SpliceAuth::Disabled;
        std::string username, message, loginUserCode, loginUrl, query;
        int credits = -1;                   // -1 unknown
        bool loading = false;
        std::vector<SpliceRow> results;
        int page = 1, totalPages = 0, totalRecords = 0;
        bool loadingMore = false;           // fetching the next page (infinite scroll)
        std::string playingUuid;            // the row currently auditioned (preview highlight)
        bool paused = false;                // the audition is paused (play/pause button)
        bool matchKey = true;               // transpose the preview and placement to the project key (toggle)
        float previewGain = 0.5f;           // audition volume (0..2)
        std::string category;               // "" all, "loop", "oneshot" — a remote filter
        bool describe = false;              // "Describe a sound": semantic search (needs an entitled account)
        uint64_t revision = 0;              // bump on any change (with browserContentRevision) so the browser re-reads
    };
    SpliceState splice;
    std::function<void(const std::string& query)> spliceSearch;
    std::function<void()> spliceLoadMore; // SPL: fetch and append the next page (infinite scroll)
    std::function<void(const std::string& uuid)> spliceBuy;     // the "+" button: buy with credits
    std::function<void(const std::string& uuid)> splicePreview; // audition (tempo/key synced), "" stops
    std::function<void()> spliceLogin, spliceSignOut;
    std::function<void(bool)> spliceSetEnabled;
    std::function<void(int)> splicePreviewTransport; // SPL: 0 stop, 1 play/pause toggle
    std::function<void(bool)> spliceSetMatchKey;     // SPL: pitch-match on/off
    std::function<void(float)> spliceSetPreviewGain; // SPL: audition volume (0..1 from the slider)
    std::function<void(const std::string&)> spliceSetCategory; // SPL: "" / "loop" / "oneshot", re-runs the search
    std::function<void(bool)> spliceSetDescribe; // SPL-9: "describe the sound" semantic search on/off

    std::function<void()> insertMidiClip, toggleFullScreen;

    // ---- editing (UI-3 / UI-10): the selected Arrangement/Session clip and the document commands
    DetailTab detailTab = DetailTab::Devices;
    engine::MasterMonitor* monitor = nullptr; // analysis of the Main output (null in headless snapshots)
    int monitorView = 0;                      // Monitor tab: 0 spectrum bars, 1 spectrum curve, 2 oscilloscope
    int monitorScopeWindow = 2;               // index into the oscilloscope time windows
    bool monitorScopeTrigger = true;
    bool clipEnvelopesVisible = false;
    bool sampleFollow = false; // audio Clip view "Follow": the sample editor scrolls with the playhead
    // UI-53: Arrangement "Follow" (Playback menu, Cmd+Shift+F; on by default like the reference). Scrolling sideways while
    // playing pauses it; clicking the scrub area or starting playback resumes it.
    bool followPlayhead = true;
    bool followPaused = false;
    int clipEnvelopeController = -1; // MIDI semantic index, independent of XML target IDs
    int selectedClipTrack = -1; // track index (== ControlBank index for tracks), -1 == none
    int selectedClipUid = -1;
    int selectedTakeLane = -1; // stable lane ID, independent of Session scene numbering
    int selectedLocator = -1;  // model::Locator::id of the selected Arrangement locator (UI-3b); the Set button reads "Del"
    std::vector<int> unfoldedTakeTracks; // local lane visibility, indexed by track
    std::vector<float> sessionColumnWidths; // per Session column (tracks, returns, main); 0 = default width
    std::vector<float> laneHeights;         // per Arrangement track; 0 = default height (UI only)
    std::vector<int> collapsedTracks;    // Arrangement lanes shrunk to a single row (UI only, not saved)
    bool showHiddenTracks = false;       // TRK-1: View > Show Hidden Tracks lists hidden tracks again (dimmed)
    int selectedClipScene = -1; // -1 Arrangement, otherwise exact Session slot
    bool scaleHighlight = false; // Scale Mode (view setting; starts from the set's InKey when a set is opened)
    // The set scale (UI-30b): Song::scaleRoot / scaleName, changed through an undoable edit.
    int scaleRoot() const { return song ? ((song->scaleRoot % 12) + 12) % 12 : 0; }
    int scaleName() const { return song ? song->scaleName : 0; }
    // The scale the note editors use: the selected clip's own (Live 12 clips carry one), else the set's.
    int editingScaleRoot() const { const auto* c = selectedClip(); return c ? ((c->scaleRoot % 12) + 12) % 12 : scaleRoot(); }
    int editingScaleName() const { const auto* c = selectedClip(); return c ? c->scaleName : scaleName(); }
    bool pitchInScale(int pitch) const { return model::inScale(pitch, editingScaleRoot(), editingScaleName()); }
    void setScale(int root, int name)
    {
        if (! song || ! applyEdit) return;
        if (auto command = model::setScale(*song, root, name); command.apply) applyEdit(std::move(command));
    }
    bool noteFold = false;
    bool clipMpeVisible = false;
    bool scaleFold = false; // show scale pitches plus any out-of-scale notes already in the clip
    bool pianoPreview = true;
    uint64_t clipZoomRequest = 0; // explicit clip open fits the editor, even when reopening the same clip
    bool recording = false;
    bool recordingIsSession = false; // the running/requested take records into Session slots (the circle button), not the Arrangement
    // ---- control-bar tools (Live's "+", automation arm, re-enable, capture, session record, draw mode, computer keyboard)
    bool arrangementOverdub = false; // MIDI Arrangement Overdub: Arrangement MIDI takes merge into the clips they overlap
    bool automationArm = true;       // moves of mixer / device controls are recorded as automation while recording to the Arrangement
    bool drawMode = false;           // Draw Mode (B): click-drag paints notes, envelope steps and automation
    // UI-77 Automation Write mode (the control bar's pencil-on-breakpoint button, Option+Cmd+A): every control that can be
    // automated is tinted orange; touching one shows its lane (Live's click on a control in Automation Mode), and moving it
    // writes automation: while the transport plays the move is recorded over time (no Record needed), while stopped it
    // sets a breakpoint at the play position.
    bool automationWriteMode = false;
    std::function<void(bool)> setAutomationWriteMode; // the app starts/stops the write capture
    // A control was pressed (down) or released in Automation Write mode (RootWidget calls it).
    std::function<void(const midi::ControlTarget&, bool down)> automationWriteTouch;
    // UI-77c: lanes being written right now, keyed by (control index, target id; AutomationEditor::pendingTargetId for an
    // unlisted plugin parameter): what the lane will hold when the take ends (playing) or when the moved control settles
    // (stopped). The lanes draw these instead of the stored envelope; the app fills and clears them.
    std::map<std::pair<int, int>, model::AutomationEnvelope> automationPreview;
    // UI-76: what goes with an Arrangement clip that is moved, copied or duplicated (Options > Clip Automation):
    // 0 ask when the clip's time range holds automation, 1 always move it with the clip (the reference's default),
    // 2 never (the reference's Lock Envelopes).
    int clipAutomationPolicy = 0;
    std::function<void(int)> setClipAutomationPolicy; // persists the choice
    // A modal question with buttons (the app's prompt window); `done` gets the button index. Unset (tests, tools): the
    // caller uses its default answer.
    std::function<void(const std::string& title, const std::string& message, std::vector<std::string> buttons, int defaultButton,
                       int cancelButton, std::function<void(int)> done)> askChoice;
    // UI-76: the automation lane selection (Shift-click / time selection in a lane) and the automation clipboard.
    struct AutomationSelection
    {
        int track = -1, target = -1;
        bool range = false;
        double start = 0, end = 0;
        std::vector<double> points; // breakpoint times
    };
    AutomationSelection automationSelection;
    model::EnvelopeClip automationClipboard;
    // Re-enables one overridden control (its lane takes it back), as the control's context menu does in the reference.
    std::function<void(int track, int overrideKey)> reEnableControl;
    std::function<void(int track, int deviceSlot)> reEnableDevice; // UI-118: a device switched back on takes its lanes back
    bool computerKeyboard = false;   // the letter keys play the armed MIDI tracks (A W S E D F T G Y H U J K), Z/X octave, C/V velocity
    int computerKeyboardOctave = 3;  // octave of the key "A" (Live names MIDI note 60 "C3")
    int computerKeyboardVelocity = 100;
    // Maps a rectangle in root-widget coordinates to screen coordinates (the canvas sets it), so menus can drop down from the
    // control that opened them like Live's choosers. Unset (tests, ui_snapshot): menus open at the mouse.
    std::function<Rect(const Rect&)> rootToScreen;
    // Shows a list of choices (current ones ticked) and calls pick(index) for the chosen one. Unset: a native popup menu. Tests set it.
    std::function<void(const std::vector<std::string>& labels, const std::vector<bool>& ticked, std::function<void(int)> pick)> showChoices;
    std::function<void()> toggleSessionRecording;           // the circle button: Session recording regardless of the view
    std::function<void()> captureMidi;                       // retroactive MIDI recording of what was just played
    std::function<bool()> captureMidiAvailable;              // notes are waiting in the capture buffer
    std::function<void()> captureAudio;                      // TRK-4: retroactive audio recording of the armed audio inputs
    std::function<bool()> captureAudioAvailable;             // an armed (or selected) audio track has a kept input
    std::function<void()> reEnableAutomation;                // give overridden automated controls back to their lanes
    std::function<bool()> automationOverridden;              // some automated control was moved by hand
    std::function<void(int note, int velocity, bool on)> computerKeyboardNote; // routed to the armed tracks
    bool recordingRequested = false; // waiting for input permission/device setup
    std::function<void()> toggleRecording;
    std::function<void(int track, int scene)> recordSessionClip;
    std::function<int(int track)> recordingSessionScene;
    std::function<int(int)> sessionRecordingPhase; // track -1 queries the aggregate phase
    bool documentDirty = false; // edits since the last save
    std::function<void(model::EditCommand)> applyEdit; // performs, records for undo, refreshes engine + UI
    // Copies the running devices' states (hosted plug-ins included) into the song, before a command reads them (PLG-16f).
    std::function<void()> capturePluginStates;
    // Waveform overview of an audio clip's sample; nullptr while it is being computed (UI-4).
    std::function<std::shared_ptr<const engine::Peaks>(const model::Clip&)> peaks;
    std::function<void(const model::ClipLocation&)> reverseClip; // writes a reversed copy of the clip's sample and swaps it in
    std::function<void(const model::ClipLocation&)> toggleClipWarp; // first activation estimates source tempo on a worker
    std::function<void(const model::ClipLocation&)> separateStems; // splits the clip's sample into stems on new audio tracks; again while running = cancel
    std::function<void()> consolidateSelection;
    std::function<void(int track, bool freeze, bool toNewTrack)> renderTrack;
    std::function<void(const model::ClipLocation&, int mode)> convertAudioToMidi; // Melody, Harmony, Drums, Slices
    std::function<void(const model::ClipLocation&)> stripSilence; // TRK-3, Arrangement audio clips
    std::function<void(int direction)> jumpToTransient;         // TRK-3: insertion cursor to the next/previous transient
    std::function<void(const model::ClipLocation&)> resynthesizeClip;
    // PLG-19: renders the clip's sample through Sonora Sweep (up: reversed riser ending where the clip starts; down: a
    // downlifter starting with it) onto a new audio track. `beats`: the sweep length.
    std::function<void(const model::ClipLocation&, bool up, double beats)> makeSweepFromClip;
    std::function<void(int track, int device, const std::string& path, int chain, int child)> importResynth;
    std::function<void(int track, int device, int chain, int child)> createResynthPhrase;
    bool stemsRunning = false;
    std::function<void(const model::ClipLocation&)> cropClip; // writes the loop region of the clip's sample to a new file and swaps it in
    std::function<void()> undo, redo, saveFile, saveFileAs, newProject, saveCopy, collectAllAndSave;
    std::function<void(bool midi)> insertTrack;
    std::function<void()> insertReturnTrack; // TRK-2: Option+Cmd+T
    std::function<void()> renameSelection;
    TrackRename trackRename; // UI-58: the track name being edited in place
    ValueEntry valueEntry;   // UI-93: a value typed into a dial
    std::function<void(const std::string&)> setWindowTitle;
    std::function<void()> layoutChanged; // a panel size was changed by dragging a divider (persisted by the app)
    std::function<bool()> canUndo, canRedo;
    std::function<std::string()> undoLabel, redoLabel;

    // ---- COL-5 collab sessions (File > Share Session / Join Session, the top bar's people button)
    bool collabOpen = false; // the Collaborate panel
    CollabView collab;
    std::function<void(bool lan)> collabShare;            // host the open set on this Wi-Fi or over the internet (relay)
    std::function<void()> collabJoinLink;                 // asks for an invite link, then joins
    std::function<void(const std::string& address)> collabJoinNearby; // a LAN session from the list: ask the host to let us in
    std::function<void()> collabLeave;                    // guests leave; the host ends the session
    std::function<void()> collabCopyInvite;
    std::function<void()> collabEditName, collabEditRelay;
    std::function<void(int id, CollabView::Role role)> collabSetRole;
    std::function<void(int id)> collabRemove;
    std::function<void(const std::string& peer, bool allow)> collabAnswerJoin;
    std::function<void(bool)> collabSetFollowTransport;
    std::function<void(CollabView::Policy)> collabSetPolicy; // host (or the defaults before a session)
    std::function<void()> collabToggleChat;                  // show or hide the Session Chat dock
    std::function<void(bool)> collabSetMic;                  // COL-7: this person's mic (asks for permission first)
    std::function<void(int option, bool)> collabSetVoiceOption; // 0 push to talk, 1 duck the music
    std::function<void(int id, bool)> collabMuteVoice;      // hear someone or not, on this machine only
    std::function<void(bool down)> collabPushToTalkKey;     // the ` key held / released
    std::function<void(bool)> collabSetCamera;               // COL-8: this person's camera (asks for permission first)
    std::function<void(bool)> collabShowVideo;               // the picture-in-picture tiles on this machine
    bool collabChatOpen = false;
    // Views report where the pointer is (view 0 Arrangement, 1 Session, 2 clip editor; beat < 0 outside the timeline).
    std::function<void(int view, int trackIndex, double beat, int pitch)> collabPointer;

    // ---- MIDI map mode (Cmd+M): click a control, then move a knob / press a key on the controller
    bool midiMapMode = false;
    bool keyMapMode = false; // Cmd+K: assign unmodified letters/digits to Session clips
    // REQ-3a rebindable menu shortcuts: the app's map (nullptr in tools/tests without one), the hook that runs a rebound key
    // (true = handled), and the callback after an edit in Settings (persist + refresh menus).
    ShortcutMap* shortcuts = nullptr;
    std::function<bool(const KeyEvent&)> userShortcut;
    std::function<void()> shortcutsChanged;
    std::optional<midi::ControlTarget> mapSelection;
    std::function<void(const midi::ControlTarget&, const midi::ControlChange&)> mappedControl;

    // ---- preferences (PreferencesPanel). Rows are fetched on demand through the callbacks below.
    bool preferencesOpen = false;
    int settingsPage = 2;
    bool exportOpen = false;
    ExportSettings exportSettings;
    ExportState exportState;

    // Media edits and scans share this panel. Only the user's settings survive a close.
    void openExportPanel()
    {
        if (exportOpen) return;
        exportState = {};
        exportOpen = true;
    }

    void closeExportPanel()
    {
        exportOpen = false;
        exportState = {};
    }

    std::function<void(const ExportSettings&)> startExport; // asks for the destination, then renders on a worker
    std::function<void()> cancelExport;
    std::function<void(const std::string&)> revealInFinder;
    float uiZoom = 1.0f; // "Zoom Display": scales every metric (UI-11)
    enum class AudioSetting { Output, SampleRate, BufferSize };
    struct AudioSettings
    {
        std::string driver, input, output;
        std::vector<std::string> outputs;
        std::vector<double> sampleRates;
        std::vector<int> bufferSizes;
        double sampleRate = 0, inputLatencyMs = 0, outputLatencyMs = 0;
        int bufferSize = 0;
    };
    std::function<AudioSettings()> audioSettings;
    std::function<void(AudioSetting, const std::string&)> setAudioSetting;
    std::function<void()> loadTheme;
    std::function<void(bool)> useBuiltinTheme;
    std::function<void()> scanAudioUnits;
    std::string userLibraryPath, packsPath, temporaryProjectPath, settingsPath, pluginCachePath;
    std::function<void(bool packs)> chooseLibraryFolder;
    // COM-4 Settings > Updates, wired by MainWindow to app::Updater (empty in tools/tests: the page says so).
    struct UpdateSettings
    {
        bool available = false, automatic = false, canCheck = false, pending = false;
        std::string reason, version, backend;
        std::vector<std::string> channels; // display names; channel indexes into it
        int channel = 0;
    };
    std::function<UpdateSettings()> updateSettings;
    std::function<void()> checkForUpdates;
    std::function<void(bool)> setAutomaticUpdateChecks;
    std::function<void(int)> setUpdateChannel;
    bool browserPreviewEnabled = true;
    struct MidiInputRow
    {
        std::string id, name;
        bool track = false, remote = false;
    };
    struct MidiOutputRow
    {
        std::string id, name;
    };
    std::vector<std::string> pluginFolders;
    std::vector<std::string> failedPlugins; // scan hung / crashed / nothing loadable (blacklisted)
    bool scanning = false;
    std::string midiClockOutputId;
    bool midiClockEnabled = false;

    // ---- commands (wired by AppController; empty in headless tools)
    std::function<std::vector<MidiInputRow>()> midiInputRows;
    std::function<void(const std::string& id, bool track, bool remote)> setMidiInputRoles;
    std::function<std::vector<MidiOutputRow>()> midiOutputRows;
    std::function<void(const std::string& id, bool enabled)> setMidiClock;
    std::function<void()> clearFailedPlugins;
    std::function<void(float)> setUiZoom;
    std::function<void()> openFileDialog;
    std::function<void(const std::string& path)> openFile;
    std::function<void(int track, int device)> openPluginEditor;
    // Session launching (ENG-6): quantised by the set's global launch quantisation.
    std::function<void(int track, int scene)> launchClip;
    std::function<void(int track, int scene)> releaseClip; // mouse released on a Gate/Repeat launch button
    std::function<void(int track)> stopTrack;
    std::function<void(int scene)> launchScene;
    // The row below the last scene launched (the first one before any launch), -1 past the last row.
    int nextScene() const
    {
        const int next = launchedScene + 1;
        return song != nullptr && next < (int) song->scenes.size() ? next : -1;
    }
    void launchNextScene()
    {
        if (const int next = nextScene(); next >= 0 && launchScene)
        {
            selectedSessionScene = next;
            launchScene(next);
        }
    }
    std::function<void()> stopAllClips;
    std::function<void()> backToArrangement;
    std::function<void()> scanPlugins;
    std::function<void()> showAudioSettings;
    std::function<void()> requestRepaint;
    // Must be called synchronously right after song/graph/controls change: views drop
    // pointers into the old graph before it can be deleted. Set by the window host.
    std::function<void()> modelChanged;

    // ---- helpers
    model::ClipLocation selectedClipLocation() const
    {
        if (selectedTakeLane >= 0) return model::ClipLocation::take(selectedClipTrack, selectedClipUid, selectedTakeLane);
        return selectedClipScene >= 0 ? model::ClipLocation::session(selectedClipTrack, selectedClipUid, selectedClipScene)
                                     : model::ClipLocation::arrangement(selectedClipTrack, selectedClipUid);
    }
    const model::Clip* selectedClip() const
    {
        return song ? model::findClip(*song, selectedClipLocation()) : nullptr;
    }
    // Changes whenever tracks are added, removed, reordered or regrouped, so views rebuild their per-track widgets.
    uint64_t trackStructure() const
    {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        if (song == nullptr) return h;
        for (const auto& t : song->tracks) { mix((uint64_t) (int64_t) t.id); mix((uint64_t) t.kind); mix((uint64_t) (int64_t) t.groupId); }
        for (const auto& t : song->returns) mix((uint64_t) (int64_t) t.id);
        return h;
    }
    int numTracks() const { return song ? (int) song->tracks.size() : 0; }
    int numReturns() const { return song ? (int) song->returns.size() : 0; }
    int numControlTracks() const { return song ? numTracks() + numReturns() + 1 : 0; }
    const model::Track* trackAt(int controlIndex) const
    {
        if (song == nullptr || controlIndex < 0)
            return nullptr;
        if (controlIndex < numTracks())
            return &song->tracks[(size_t) controlIndex];
        if (controlIndex < numTracks() + numReturns())
            return &song->returns[(size_t) (controlIndex - numTracks())];
        if (controlIndex == numTracks() + numReturns())
            return &song->main;
        return nullptr;
    }
};

// UI-65: whether the control a widget maps (its midiTarget) drives a parameter with automation (AutomationEditor.cpp).
bool isControlAutomated(const UiContext& ctx, const midi::ControlTarget& control);

} // namespace sonora::ui
