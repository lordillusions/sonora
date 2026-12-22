#pragma once
// Sonora Stutter (PLG-18, reworked by PLG-23): a granular voice stutter. It records its input all the time and, while it
// is engaged, replays what was just sung as a stream of grains instead of the input: stretched slower and slower until it
// stands still, rewound, shattered into fragments, frozen into a pad, spread into a wide cloud, sunk into a resonant
// tunnel, or retriggered as a classic stutter roll.
//
// One knob plays it: Motion, from Slow (long, swelling grains that barely move) to Fast (short, tight grains racing). Each
// Mode gives Motion its own character; while Macro is on, Motion drives the grain controls (Grain, Shape, Every, Speed,
// Width, Jitter, Space) and the face shows them moving. Turning one of them by hand switches Macro off and keeps the
// values it had (detachMacro), so the sound does not jump.
//
// The grains: every `Every` ms (or a note value when Sync is on, on the transport's grid while it plays) a grain of
// `Grain` ms starts reading the recording at the read head, with a fade in/out set by Shape (0: hard gate, 1: it swells
// in and out). The read head starts where the stutter was engaged and moves through the recording at Speed (1 = real
// time, 0.25 = four times slower, 0 = frozen, negative = backwards), inside the Capture window (the last beat, bar, two or
// four bars before the engage point, or the whole recording); it wraps around at the window's edges. Pitch transposes the
// grains, Width pans odd grains left and even ones right, Jitter scatters their position and timing. Tone filters the
// grains (left: darker, right: thinner), Space adds a diffuse room that rings on after the stutter stops, Mix keeps some of
// the dry voice under it, Level sets the stutter's volume (the dry input passes untouched while it is idle).
//
// It is engaged by the Hold control (latched, automatable), the face's hold pad (momentary) or MIDI notes: the white keys
// of any octave play a mode while held (C Swell, D Rewind, E Shatter, F Freeze, G Spread, A Tunnel, B Retrigger), black
// keys the selected mode. Every new note re-anchors the read head at that moment. No latency.
//
// Auto (PLG-23c, presets PLG-23d) plays it by itself: one click and a preset plays a choreography of stutters (rolls,
// stretches, backspins, freezes, a tape stop...) on the song's bars while the voice is there. Each preset is a cycle of 2,
// 4 or 8 bars with moves at fixed beats; every move engages one mode for its length with Motion, Pitch, Speed and Tone
// ramps of its own. A move only starts when the voice was heard in the last beat and a half, and it grabs the last thing
// sung (if the voice just stopped, the read point goes back to the last syllable). Follow: the cycle sits on the
// transport's bars (Bars), or starts when the voice comes in after a bar of silence (Voice, and always when the
// transport is stopped). Amount: how many of the preset's moves play (1/3: the main ones; all of them at the top). The
// voice detector: an envelope against a self-tuning noise floor (Sensitivity). The hand (pad, MIDI, Hold) still wins.
//
// Display data (the face): the input and output waveforms of the last seconds, the grains (when, where they read, which
// side), the read head, the capture window and the settings that play, written by the audio thread into atomics.

#include "devices/NativeDevice.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace sonora::devices
{
class Stutter final : public NativeDevice
{
public:
    enum Mode { Swell, Rewind, Shatter, Freeze, Spread, Tunnel, Retrigger, kModes };
    enum Param
    {
        ModeParam, Motion, Macro, Hold, Capture, Sync, Grain, Shape, Every, Speed, Pitch, Width, Jitter, Tone, Space, Mix,
        Output, Auto, AutoPreset, AutoFollow, AutoAmount, Sensitivity, NumParams
    };
    enum Follow { FollowBars, FollowVoice, kFollows };
    static constexpr const char* kFollowNames[kFollows] = {"Bars", "Voice"};
    static constexpr const char* kModeNames[kModes] = {"Swell", "Rewind", "Shatter", "Freeze", "Spread", "Tunnel", "Retrigger"};
    static constexpr const char* kModeKeys[kModes] = {"C", "D", "E", "F", "G", "A", "B"};
    static constexpr int kCaptures = 5;
    static constexpr const char* kCaptureNames[kCaptures] = {"1 Beat", "1 Bar", "2 Bars", "4 Bars", "All"};
    static constexpr double kCaptureBeats[kCaptures] = {1.0, 4.0, 8.0, 16.0, 0.0}; // 0: the whole recording
    static constexpr double kHistorySeconds = 20.0;
    static constexpr int kMaxGrains = 48;
    static constexpr int kPressCurrent = 100; // press(): engage with the selected mode

    // What the grains do now: from Motion (Macro on) or from the knobs.
    struct Settings
    {
        float grainMs = 120, shape = 0.6f, everyMs = 60, speed = 0.25f, width = 0.3f, jitter = 0.1f, space = 0.15f;
        float pitch = 0;            // semitones
        float detune = 0;           // Spread: odd grains down, even grains up (semitones)
        float scatter = 0;          // Shatter: chance of a reversed or octave-shifted fragment
        float tunnelMs = 0, tunnelFeedback = 0; // Tunnel: the resonant tube (0 ms: off)
        float toneShift = 0;        // added to Tone
        bool reverseGrains = false; // Rewind: every grain plays backwards
        bool fixedSlice = false;    // Retrigger: grains repeat the slice before the engage point
        double everyBeats = 0;      // > 0: on the tempo grid (Sync, Retrigger)
    };
    // The settings Motion gives a mode (Sync: grid-locked note values at this tempo). Pure; for the face and tests.
    static Settings macroSettings(int mode, float motion, double tempo, bool sync);
    // Snaps a time to the nearest note value at a tempo (1/64 .. 1 bar, triplets too); returns its length in beats.
    static double snapToNote(double ms, double tempo);
    static const char* noteName(double beats);

    // ---- Auto presets (PLG-23d)
    static constexpr float kModeSpeed = -99.0f; // Move::speed: the mode's own
    struct Move
    {
        float at = 0, length = 1;                       // beats from the cycle's start (4/4)
        int mode = Swell;
        float motion0 = 0.5f, motion1 = 0.5f;           // Motion at the start and at the end (a ramp)
        float pitch0 = 0, pitch1 = 0;                   // semitones, a ramp (added to the Pitch control)
        float speed0 = kModeSpeed, speed1 = kModeSpeed; // read speed, a ramp
        float tone0 = 0, tone1 = 0;                     // added to Tone, a ramp
        float mix = 1;                                  // 1 replaces the voice; less keeps the dry voice under it
        float space = -1;                               // -1: the mode's own
        int tier = 1;                                   // 1 always; 2 from Amount 34 %; 3 from Amount 67 %
        const char* label = "";                         // short, on the face's timeline
    };
    static constexpr int kMaxMoves = 10;
    struct Preset
    {
        const char* name = "";
        const char* blurb = "";  // what it does, in words
        double cycleBeats = 16;  // the choreography's length
        int count = 0;
        std::array<Move, kMaxMoves> moves{};
    };
    static constexpr int kPresets = 8;
    static const Preset& preset(int index);
    static int tierFor(float amount) { return amount < 0.34f ? 1 : amount < 0.67f ? 2 : 3; }
    // The move playing at a position of a preset's cycle at a tier (-1: none). The latest-starting one wins.
    static int moveAt(const Preset&, double position, int tier);
    // The next move to start after a position (wrapping around the cycle; -1: none) and how many beats away.
    static int nextMove(const Preset&, double position, int tier, double& beatsAway);
    // What a move plays at progress t (0..1) of its length. Pure; for the face and tests.
    static Settings moveSettings(const Move&, float t, double tempo);

    Stutter();
    std::string name() const override { return "Sonora Stutter"; }
    void prepare(double sampleRate, int maxBlockSize) override;
    void reset() override;
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void setHostInfo(const HostInfo& info) override { host_ = info; }
    std::vector<UiGroup> uiGroups() const override;

    // The settings playing now (or that would play): Macro or knobs, with Sync applied. Any thread.
    Settings settings() const;
    double tempo() const { return host_.tempo > 0 ? host_.tempo : 120.0; }
    // Message thread: copies what Motion drives into the knobs and switches Macro off.
    void detachMacro();
    // Momentary engage from the face or tests: a mode, kPressCurrent, or -1 to release. Read by the audio thread.
    void press(int mode) { pressed_.store(mode, std::memory_order_relaxed); }
    int pressedMode() const { return pressed_.load(std::memory_order_relaxed); }

    // ---- display (message thread reads; audio thread writes)
    static constexpr int kBins = 384;
    static constexpr double kInputSeconds = 12.0, kOutputSeconds = 4.0;
    static constexpr int kGrainLog = 64;
    struct GrainMark
    {
        int64_t at = 0;     // absolute sample where it started
        int64_t read = 0;   // absolute recording sample it read from (its start)
        int length = 0;     // samples
        float pan = 0;
        bool reversed = false;
    };
    struct View
    {
        bool engaged = false;
        bool autoOn = false, autoEngaged = false, voiced = false; // Auto: on, engaged by itself, the voice speaking now
        int autoPreset = 0, autoMove = -1;                        // the preset, the move playing (-1: none)
        double autoPosition = -1;                                 // beats into the preset's cycle (-1: no clock yet)
        float autoProgress = 0;                                   // of the move playing
        bool autoResting = false;                                 // the clock runs but no voice: moves are skipped
        float envDb = -100, thresholdDb = -60;                    // the voice detector's level and threshold
        std::array<uint8_t, kBins> voice{};                       // per input bin: 1 where the voice was detected
        int mode = 0;
        int64_t now = 0, anchor = 0, head = 0, windowStart = 0;
        double sampleRate = 44100;
        int inputBins = 0, outputBins = 0;        // bins filled so far (up to kBins)
        int64_t inputNewest = 0, outputNewest = 0; // absolute sample of the newest bin's end
        std::array<float, kBins> inMin{}, inMax{}, outMin{}, outMax{}; // oldest first
        std::vector<GrainMark> grains;            // newest last
        Settings playing;
        float level = 0;                          // output peak, recent
    };
    void readView(View&) const;

private:
    struct GrainVoice
    {
        bool active = false;
        double read = 0, step = 1; // recording position, samples per output sample (negative: backwards)
        int pos = 0, length = 1, fade = 1;
        float gainL = 1, gainR = 1, amp = 1;
    };
    struct Room // a small stereo feedback-delay network (Space)
    {
        std::array<std::vector<float>, 4> lines;
        std::array<int, 4> length{}, index{};
        std::array<float, 4> damp{};
        void prepare(double sampleRate);
        void clear();
        void process(float inL, float inR, float& outL, float& outR);
    };
    struct Tube // a resonant feedback comb per side (Tunnel)
    {
        std::vector<float> line[2];
        int index = 0;
        float damp[2]{};
        void prepare(double sampleRate);
        void clear();
        void process(float& l, float& r, float delaySamples, float feedback);
    };

    void engage(int64_t at);
    void detectVoice(float inL, float inR);
    void runAuto(int sampleInBlock, bool manual);
    void spawnGrain(const Settings&, int64_t now);
    float random01();
    void readRecording(double index, float& l, float& r) const;
    int64_t captureSamples() const;
    void publishBins(float inL, float inR, float outL, float outR);

    double sampleRate_ = 44100.0;
    HostInfo host_;
    std::vector<float> history_[2];
    int64_t written_ = 0;
    int historyMask_ = 0;
    std::array<GrainVoice, kMaxGrains> grains_{};
    bool engaged_ = false;
    int playingMode_ = 0;
    int64_t anchor_ = 0, windowStart_ = 0;
    double head_ = 0;
    double untilGrain_ = 0;
    bool firstGrain_ = true;
    bool transportPlaying_ = false;
    double expectedBeat_ = 0;
    Settings rampSettings_;
    int64_t rampStart_ = 0;
    float engage_ = 0;
    float toneState_[2][2]{};
    float inPeak_ = 0, peakDecay_ = 0.9999f, wetGain_ = 1, guardRelease_ = 0.0003f; // the peak guard
    Room room_;
    Tube tube_;
    static constexpr uint32_t kSeed = 0x9e3779b9u;
    uint32_t noise_ = kSeed;
    int midiNote_ = -1, midiMode_ = -1;
    bool midiFresh_ = false;
    int lastPressed_ = -1;
    std::atomic<int> pressed_{-1};

    // Auto: the voice detector and the preset it plays
    float env_ = 0, envDb_ = -100, floorDb_ = -80, thresholdDb_ = -60, envAttack_ = 0.01f, envRelease_ = 0.0003f;
    int detectCounter_ = 0;
    bool voiced_ = false;
    int64_t silent_ = 1 << 30, lastVoiced_ = -1, onsetGap_ = 0;
    bool phraseStarted_ = false; // this sample (onsetGap_: how long it was silent before)
    bool autoActive_ = false, autoFresh_ = false;
    int autoMode_ = 0, autoMoveIndex_ = -1, autoPresetIndex_ = 0;
    float autoMix_ = 1, mixScale_ = 1; // the move's Mix; the one the stutter playing uses (1 by hand)
    int64_t autoAnchor_ = 0, autoKey_ = -1;
    double freeBeat_ = 0, zeroBeat_ = 0, autoPosition_ = -1;
    bool zeroValid_ = false, clockPlaying_ = false, autoResting_ = false, autoStarted_ = false;
    std::atomic<int> autoMoveShown_{-1}, autoPresetShown_{0};
    std::atomic<float> autoProgress_{0};
    std::atomic<double> autoPositionShown_{-1};
    std::atomic<bool> voicedShown_{false}, autoShown_{false}, autoRestingShown_{false};
    std::atomic<float> envShown_{-100}, thresholdShown_{-60};
    bool binVoiced_ = false;
    std::array<std::atomic<uint8_t>, kBins> inVoice_{};

    // display
    int inBinSamples_ = 1, outBinSamples_ = 1, inCount_ = 0, outCount_ = 0;
    float inLo_ = 0, inHi_ = 0, outLo_ = 0, outHi_ = 0;
    std::array<std::atomic<float>, kBins> inMin_{}, inMax_{}, outMin_{}, outMax_{};
    std::atomic<int> inWrite_{0}, outWrite_{0}, inFilled_{0}, outFilled_{0};
    std::atomic<int64_t> inNewest_{0}, outNewest_{0}, now_{0}, anchorShown_{0}, headShown_{0}, windowShown_{0};
    std::atomic<bool> engagedShown_{false};
    std::atomic<int> modeShown_{0};
    std::atomic<float> level_{0};
    struct GrainLogEntry
    {
        std::atomic<int64_t> at{0}, read{0};
        std::atomic<int> length{0};
        std::atomic<float> pan{0};
        std::atomic<bool> reversed{false};
    };
    std::array<GrainLogEntry, kGrainLog> grainLog_{};
    std::atomic<uint32_t> grainLogNext_{0};
    int grainParity_ = 0;
};
} // namespace sonora::devices
