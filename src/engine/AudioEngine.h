#pragma once
// Owns the audio device and runs the EngineGraph on the audio thread.
//
// Graph hand-over (lock-free, see docs/ARCHITECTURE.md "Threads"):
//   message thread: buildGraph() -> pending_.exchange(newGraph)
//   audio thread:   if retired_ slot is empty, take pending_ and move current to retired_
//   message thread: timer deletes whatever is in retired_
// This guarantees the audio thread never sees a deleted graph and never frees memory.

#include "core/Model.h"
#include <algorithm>
#include "engine/AudioCapture.h"
#include "engine/EngineGraph.h"
#include "engine/DjMixer.h"
#include "engine/EngineWorkers.h"
#include "engine/MasterMonitor.h"
#include "engine/Metronome.h"
#include "engine/RecordingManager.h"
#include "engine/SampleCache.h"
#include "engine/AudioClipPlayer.h" // SPL-4: AudioPlayState for the synced preview
#include "engine/ClipPlayers.h"     // SPL-4: PreparedClip
#include "engine/Transport.h"
#include "engine/VoiceTap.h"
#include "midi/InputBlock.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <set>

namespace sonora::plugins
{
class PluginHost;
}
namespace sonora::midi
{
class MidiManager;
class MidiClockOut;
}

namespace sonora::engine
{

class AudioEngine final : private juce::AudioIODeviceCallback, private juce::Timer
{
public:
    AudioEngine(plugins::PluginHost& host, midi::MidiManager& midi);
    ~AudioEngine() override;

    // Opens the saved (or default) output. Returns an error string or "". COM-15: never an input: macOS asks for the
    // microphone as soon as an input opens, so the saved input is only remembered and enableRecordingInputs() opens it
    // when recording, monitoring or the collab mic needs it.
    juce::String initialiseAudio(const juce::XmlElement* savedState = nullptr);
    // The device state to save in the settings: the current one, with the remembered input while none is open.
    std::unique_ptr<juce::XmlElement> audioStateForSettings() const;
    // COM-15: `saved` without its input device and channels (a combined device keeps its output). `inputDevice` and
    // `inputChannels` receive what was removed.
    static std::unique_ptr<juce::XmlElement> withoutInputs(const juce::XmlElement& saved, juce::String& inputDevice, juce::String& inputChannels);
    juce::AudioDeviceManager& deviceManager() { return deviceManager_; }

    // Builds and installs a graph for the song. Message thread. Returns the build log.
    std::vector<std::string> loadSong(const model::Song& song);
    // UI-51: starts `device`'s plug-in ahead of loadSong(), which then uses that instance (message thread). False when
    // nothing was started: not a plug-in, not installed, or it failed (loadSong() reports those).
    bool preloadPlugin(const model::Device& device);

    // Prepares and installs an already built graph (loadSong() uses this; tests inject custom graphs).
    void installGraph(std::unique_ptr<EngineGraph> graph);

    // Optional MIDI clock/transport output (MIDI-6). Not owned; must outlive the engine's callbacks.
    void setClockOut(midi::MidiClockOut* clock) { clockOut_ = clock; }

    // Replaces arrangement/session clips and arrangement automation of one track while audio runs (message thread). `trackIndex` is the
    // ControlBank / node index; `song` is the edited model. Cheap: only that track's clips are rebuilt.
    // `shift`: scene rows moved with this change; the audio thread renumbers what is playing and queued with it.
    void updateTrackClips(int trackIndex, const model::Song& song, bool takesOnly = false, const SlotShift* shift = nullptr);
    // Message thread: prepare inserted processors, briefly pause the device callback to edit the
    // chain, retain existing instances/state, refresh bindings and latency, then resume.
    std::vector<std::string> updateTrackDevices(int trackIndex, const model::Song& song);
    // loadSong that hands running devices to the new graph instead of creating them again. Creating them again made every
    // Insert / Delete / Duplicate / Group Track take seconds on a set with plug-ins and could deadlock: SoundID Reference
    // blocks forever in its initialise when a second instance is created on the message thread (ENG-17).
    struct KeepRunning
    {
        // Same set, structural edit (tracks inserted, deleted, moved, grouped): a top-level device of a track that is still
        // there, built from the same device, carries over whole (native or plug-in, its live values, voices and tails), and
        // skips prepare when the rate and block size did not change. Off: only plug-in instances carry over.
        bool wholeDevices = true;
        // Tracks the edit itself replaced (by id): nothing of theirs carries over whole.
        std::set<model::TrackId> rebuild;
        // Another set (open, revert, collab snapshot): a plug-in instance carries over only to a device with saved state of
        // its own, which is applied to it, so no state leaks from the previous set.
        bool restoreSavedState = false;
    };
    std::vector<std::string> reloadSongKeepingPlugins(const model::Song& song) { return reloadSongKeepingPlugins(song, KeepRunning{}); }
    std::vector<std::string> reloadSongKeepingPlugins(const model::Song& song, const KeepRunning& keep);
    // Running instances the last reloadSongKeepingPlugins / updateTrackDevices handed over (DEV-15c: plug-ins moved into
    // or out of a rack by updateTrackDevices).
    int lastReusedPlugins() const { return lastReused_; }
    int lastReusedDevices() const { return lastReusedDevices_; } // whole device processors (native ones too) carried over
    bool changingDevices() const { return changingDevices_; } // message thread: a device update or reprepare is running
    // ENG-18: how long the last device update / structure rebuild held the audio callback off (ms, 0 when audio was off).
    double lastAudioHoldMs() const { return lastHoldMs_; }
    void reprepareGraph(); // message thread; retains instances, controls and transport on device changes
    bool graphPreparedForDevice() const
    { return latest_ && juce::approximatelyEqual(latest_->preparedSampleRate, sampleRate_) && latest_->preparedBlockSize >= blockSize_; }
    std::function<void()> beforeReprepare, afterReprepare; // UI drops processor pointers during prepare

    void previewSample(const std::string& path); // message thread; empty path stops audition
    // SPL-4: audition a sample matched to the project (warped to the project tempo from sourceBpm, transposed by
    // `semitones`), starting on the next bar when the transport plays. sourceBpm <= 0 plays it natively (one-shots).
    struct PreviewRequest { std::string path; double sourceBpm = 0; int semitones = 0; bool syncToProject = false; };
    void previewSample(const PreviewRequest& request); // message thread; empty path stops audition
    bool previewPlaying() const { return previewPlaying_.load(); }
    void setPreviewPaused(bool paused) { previewPaused_.store(paused, std::memory_order_relaxed); } // SPL: pause/resume audition
    bool previewPaused() const { return previewPaused_.load(std::memory_order_relaxed); }
    void setPreviewGain(float gain) { previewGain_.store(std::clamp(gain, 0.0f, 2.0f), std::memory_order_relaxed); } // SPL: audition volume

    // ---- offline render (Export). beginOffline()/endOffline() on the message thread; renderOffline() on one worker
    // thread in between. The device callback is removed meanwhile, so nothing is heard and nothing else may touch
    // the graph (the UI shows a modal dialog; edits are blocked by the caller).
    struct OfflineBlock
    {
        int numFrames = 0;
        const float* mainL = nullptr;
        const float* mainR = nullptr;
        const std::vector<std::array<const float*, 2>>* stems = nullptr; // one entry per requested stem node (post-fader, delay compensated)
    };
    bool beginOffline();
    void endOffline();
    bool offlineActive() const { return offline_; }
    // Renders from `startBeat` in blocks. `nextBlockSize(positionBeats, samplesPerBeat, maxBlock)` returns how many frames to
    // render next (<= maxBlock, 0 ends the render); `onBlock` receives the audio. `stemNodes` are node indices to capture individually.
    // False means the graph or clock failed. A partial render must never be committed.
    // For pre-mixer bounces only the requested stems are meaningful, Main may be skipped.
    bool renderOffline(double startBeat, const std::vector<int>& stemNodes,
                       const std::function<int(double positionBeats, double samplesPerBeat, int maxBlock)>& nextBlockSize,
                       const std::function<void(const OfflineBlock&)>& onBlock, bool preMixer = false, int sessionScene = -1,
                       OfflineMasterRoute* route = nullptr);

    RecordingManager& recorder() { return recorder_; }
    juce::String enableRecordingInputs(int requiredChannels = 2); // the remembered input first, else the first one
    int inputChannelCount() const;

    Transport& transport() { return transport_; }
    DjMixer& dj() { return dj_; }
    ReferencePlayer& reference() { return reference_; }
    AudioCapture& audioCapture() { return audioCapture_; } // TRK-4: last minute of the interface inputs
    const AudioCapture& audioCapture() const { return audioCapture_; }
    VoiceTap& voiceTap() { return voiceTap_; } // COL-7: collab voice in/out on the live callback only
    MasterMonitor& monitor() { return monitor_; } // loudness / spectrum / scope of the Main output
    std::shared_ptr<ControlBank> controls() const { return controls_; }

    // The most recently built graph. Message thread only. Safe to dereference until the
    // next loadSong(): only *older* graphs are ever deleted.
    EngineGraph* latestGraph() const { return latest_; }

    // The audio callback body. Called by the device on the audio thread; tests and offline
    // tools may call it directly when no audio device is open (never concurrently with a device).
    void renderBlock(float* const* outputs, int numOutputs, int numSamples,
                     const float* const* inputs = nullptr, int numInputs = 0);

    // Samples still decoding in the background / files that could not be read (ENG-8).
    int pendingSampleLoads() const { return samples_.pendingLoads(); }
    std::vector<std::string> failedSamples() const { return samples_.failedFiles(); }
    SampleCache& sampleCache() { return samples_; }

    double sampleRate() const { return sampleRate_; }
    int blockSize() const { return blockSize_; }
    double cpuUsage() const { return deviceManager_.getCpuUsage(); }

    // ---- ENG-14e multi-core rendering and the CPU meter details (UI-82). Message thread unless noted.
    struct LoadStats
    {
        float current = 0, average = 0, peak = 0; // render time of a block / its buffer duration (1 = the whole buffer)
        uint32_t overruns = 0;   // blocks that took longer than their buffer since the last reset
        uint64_t blocks = 0;     // blocks measured since the last reset
        float bufferMicros = 0;  // duration of the last block's buffer
        int threads = 1;         // threads that rendered the last block (1: the callback thread alone)
        int workers = 0;         // helper threads running
        bool multiCore = true;   // the setting (Preferences > Audio, SONORA_ENGINE_THREADS=1 forces it off)
        bool parallel = false;   // the last block was rendered on several threads
        bool workgroup = false;  // the helpers joined the audio device's workgroup (macOS)
    };
    LoadStats loadStats() const;
    void resetLoadStats() { resetLoad_.store(true, std::memory_order_release); } // the audio thread clears at its next block
    // On by default. Off: every block renders on the callback thread only (the helper threads are stopped).
    void setMultiCore(bool on);
    bool multiCore() const { return multiCore_.load(std::memory_order_relaxed); }
    // Tests and tools: threads in all (1 = serial, 0 = automatic: performance cores), and the smoothed work per block
    // below which a block renders serially anyway (0 = always parallel when the graph allows it).
    void setEngineThreads(int threads);
    void setParallelThresholdMicros(double micros) { parallelThresholdMicros_.store(micros, std::memory_order_relaxed); }

    bool placeholderInstruments = true;
    // Diagnostics (off by default): after every device check the track buffer for NaN / inf / huge values
    // and call `onBadAudio(trackName, deviceName, inMagnitude, outMagnitude)` per occurrence. Used by tools/engine_probe.
    bool debugCheckDevices = false;
    std::function<void(const std::string& track, const std::string& device, float inMagnitude, float outMagnitude)> onBadAudio;

private:
    // loadSong with what reloadSongKeepingPlugins hands over: `reuse` carries the take callbacks; `prepared` are carried-over
    // devices already prepared at the current rate and block size. Same set: queued sample loads stay wanted.
    void preloadNewPlugins(const model::Song& song, const KeepRunning& keep); // ENG-18
    std::vector<std::string> buildAndInstall(const model::Song& song, devices::BuildContext reuse,
                                             const std::shared_ptr<std::vector<const devices::DeviceProcessor*>>& prepared, bool sameSet);
    std::shared_ptr<std::atomic<bool>> lifetime_ = std::make_shared<std::atomic<bool>>(true);
    void queueReprepare(); // device callbacks may outlive shutdown in the message queue
    bool changingDevices_ = false, reprepareQueued_ = false; // message thread only
    int lastReused_ = 0;
    int lastReusedDevices_ = 0;
    double lastHoldMs_ = 0.0;
    double preparedCaptureRate_ = 0.0; // ENG-18: AudioCapture / monitor prepared for this rate and these inputs
    std::vector<bool> preparedCaptureInputs_;
    // juce::AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs,
                                          int numOutputs, int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    // juce::Timer — garbage collects retired graphs.
    void timerCallback() override;

    // SPL-4: `sync` (null when the graph is not ready) carries the project tempo and transport so a warped preview can
    // land on the next bar.
    struct PreviewSync { double tempo = 120; double currentBeat = 0; double barBeats = 4; bool playing = false; };
    void renderPreview(float* const* outputs, int numOutputs, int numSamples, const PreviewSync* sync = nullptr);

    // Clip envelopes (ALS-9) of one track at the block start position.
    void applyClipEnvelopes(TrackNode& node, TrackControls& ctl, double beat);
    static void applyPendingClips(TrackNode& node, TrackControls& controls);
    static void copyTap(juce::AudioBuffer<float>& tap, const juce::AudioBuffer<float>& src, int numSamples);
    void feedSidechains(EngineGraph& graph, TrackNode& node, int numSamples);
    // ENG-14e: one block's shared, read-only inputs for the render jobs (built on the render thread's stack).
    struct BlockContext;
    static void runJob(void* context, int job);
    void renderTrackJob(const BlockContext& b, int job);
    void renderReturnJob(const BlockContext& b, int job);
    void renderMain(const BlockContext& b);
    void automate(const BlockContext& b, TrackNode& node);
    void emitOutput(const BlockContext& b, TrackNode& source, juce::AudioBuffer<float>& target, int nodeIndex);
    void emitSend(const BlockContext& b, TrackNode& source, size_t sendIndex, juce::AudioBuffer<float>& target);
    void publishLoad(EngineGraph& graph, int64_t blockTicks, int numSamples, int threads, bool parallel);
    void startWorkers(const juce::AudioWorkgroup& workgroup); // message thread
    void processNode(TrackNode& node, const TrackControls& ctl, int numSamples, const devices::HostInfo& host,
                     MasterTap* tap = nullptr);
    void renderClips(TrackNode& node, const BlockSegment* segs, int numSegs, double tempo);
    // Arrangement + session clips of one track, including quantised launches / stops (ENG-6).
    void renderTrackClips(TrackNode& node, TrackControls& ctl, const BlockSegment* segs, int numSegs, double tempo,
                          const Transport::BlockStart& bs, int numSamples, devices::HostInfo& trackHost,
                          const Recorder::CaptureRange* ranges);

    plugins::PluginHost& host_;
    midi::MidiManager& midi_;
    juce::AudioDeviceManager deviceManager_;
    DjMixer dj_{deviceManager_.getAudioCallbackLock()};
    ReferencePlayer reference_{deviceManager_.getAudioCallbackLock()};
    juce::String savedInputDevice_, savedInputChannels_; // COM-15: the saved input, opened only when needed
    SampleCache samples_;
    juce::ThreadPool loaderPool_{2}; // declared after samples_: destroyed (jobs drained) first
    Transport transport_;

    std::atomic<EngineGraph*> pending_{nullptr};
    std::atomic<EngineGraph*> retired_{nullptr};
    EngineGraph* current_ = nullptr; // audio thread only
    std::shared_ptr<ControlBank> controls_;
    EngineGraph* latest_ = nullptr;
    std::unique_ptr<model::Song> lastSong_; // to rebuild on sample-rate change

    double sampleRate_ = 44100.0;
    std::array<int, 64> inputPhysicalChannels_{}; // callback index -> physical index, filled in aboutToStart
    int numPhysicalInputs_ = 0;
    int blockSize_ = 512;
    double wrapLead_ = 0.0, wrapLeadAt_ = -1.0; // audio thread: a loop wrap on the last block end carries its lead over
    juce::MidiBuffer liveMidi_;
    midi::InputBlock inputMidiBlock_;
    Metronome metronome_;
    MasterMonitor monitor_;
    AudioCapture audioCapture_;
    VoiceTap voiceTap_;
    RecordingManager recorder_;
    struct Preview
    {
        std::shared_ptr<SampleSlot> sample;
        double position = 0;    // native path: source-sample read position
        double pitchRatio = 1;  // native path: transpose as a resample ratio
        // SPL-4 synced path: a warped, pitched, looping clip driven by the shared time-stretcher.
        bool sync = false;
        bool started = false;   // the next-bar gate has opened
        double startTimelineBeat = -1; // the project beat at which to begin (next bar); -1 until the transport is seen
        double beat = 0;        // the preview's own timeline beat fed to the stretcher
        double loopBeats = 0;   // the sample's length in beats at the project tempo
        PreparedClip clip;
        std::unique_ptr<AudioPlayState> play;
        juce::AudioBuffer<float> scratch;
    };
    std::atomic<Preview*> pendingPreview_{nullptr}, retiredPreview_{nullptr};
    Preview* currentPreview_ = nullptr; // audio thread; freed after callback removal
    std::atomic<bool> previewPlaying_{false};
    std::atomic<bool> previewPaused_{false};     // SPL: audition paused (held silent, position kept)
    std::atomic<float> previewGain_{0.5f};       // SPL: audition volume (0..2)
    std::atomic<midi::MidiClockOut*> clockOut_{nullptr};

    // ENG-14e
    EngineWorkers workers_;
    std::atomic<bool> multiCore_{true};
    int threadsOverride_ = 0;           // message thread: setEngineThreads() / SONORA_ENGINE_THREADS
    struct WorkerConfig { int count = -1; double sampleRate = 0; int blockSize = 0; juce::AudioWorkgroup workgroup; } workerConfig_;
    std::atomic<double> parallelThresholdMicros_{-1.0}; // < 0: automatic (min(250 us, 10 % of the buffer))
    bool parallelNow_ = false;          // audio thread: hysteresis of the automatic choice
    double workAverageMicros_ = 0;      // audio thread: smoothed sum of the job times per block
    double ticksPerMicro_ = 1;
    std::atomic<float> loadCurrent_{0}, loadAverage_{0}, loadPeak_{0}, bufferMicros_{0};
    mutable std::atomic<float> loadRecent_{0}; // highest block since the last loadStats()
    std::atomic<uint32_t> overruns_{0};
    std::atomic<uint64_t> loadBlocks_{0};
    std::atomic<int> threadsUsed_{1};
    std::atomic<bool> parallelUsed_{false}, resetLoad_{false};

    // Offline render state (see beginOffline). The audio path only looks at offlineStemSlot_, which is null in real time.
    struct OfflineSaved
    {
        double position = 0, tempo = 120, loopStart = 0, loopLength = 4;
        bool loopOn = false, metronome = false, deviceWasRunning = false;
    } offlineSaved_;
    struct OfflineNodeState
    {
        std::vector<bool> bypass;
        float volume = 1, pan = 0;
        bool active = true, solo = false;
        std::array<float, TrackControls::kMaxSends> sends{};
        std::vector<std::vector<float>> parameters;
    };
    std::vector<OfflineNodeState> offlineNodes_;
    const std::vector<int>* offlineJobs_ = nullptr; // serial dependency order, owned by renderOffline
    bool offlinePreMixer_ = false; // set before worker render, never changed concurrently with audio
    std::atomic<bool> offline_{false}; // also read by the monitor tap
    std::vector<int> offlineStemSlotStorage_;
    std::vector<juce::AudioBuffer<float>> offlineStemBuffers_;
    OfflineMasterRoute* offlineMaster_ = nullptr;
    const std::vector<int>* offlineStemSlot_ = nullptr; // node index -> stem slot or -1; set only while renderOffline runs
};

} // namespace sonora::engine
