#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include "midi/ControlTarget.h"

namespace sonora::engine
{
// DJ-1. Analysis reads one excerpt per queue entry. Only the two decks decode full tracks.
struct DjAnalysis
{
    double bpm = 0, beat = 0, energy = 0, duration = 0;
    // Seconds in the source file. A zero exit means there is no reliable section boundary.
    double intro = 0, outro = 0, end = 0, level = 0, confidence = 0;
    // Confirmed kick attacks in source seconds, available after decoding the deck.
    std::shared_ptr<const std::vector<double>> kicks;
    int root = -1;
    bool minor = false;
    std::string key() const;
    double compatibility(const DjAnalysis& other) const;
};
DjAnalysis analyseDj(const juce::AudioBuffer<float>&, double rate);
struct DjFormat
{
    std::string label;
    double duration = 0;
    bool lossless = false;
};
DjFormat inspectDjFile(const juce::File&);

struct DjTrack
{
    juce::AudioBuffer<float> audio;
    double rate = 0;
    DjAnalysis analysis;
    // Approximate stereo band RMS around each point in the decoded track.
    // Built on the decoder worker, immutable once the deck takes ownership.
    struct Spectrum { float mid = 0, high = 0; };
    std::vector<Spectrum> spectrum;
    double spectrumStep = 0;
    Spectrum spectrumAt(double seconds) const noexcept;
    struct Peak { float level = 0, bass = 0; };
    std::array<Peak, 2048> peaks{};
};
std::unique_ptr<DjTrack> readDjTrack(const juce::File&, bool full);

// UI commands briefly exclude the callback via the device manager's existing lock. Decoding,
// analysis and releasing old buffers are outside it. render() is called only by live output.
class DjMixer
{
public:
    explicit DjMixer(juce::CriticalSection& callbackLock) : lock_(callbackLock) {}
    struct Plan
    {
        double start = 0, entry = 0, duration = 0, speed = 1;
        int bars = 0;
        bool matched = false, kickLocked = false;
    };
    struct Bands
    {
        float low = 1, mid = 1, high = 1;
    };
    struct Deck
    {
        double seconds = 0, speed = 1;
        float gain = 1, peak = 0;
        bool playing = false, roll = false;
        float low = 0, mid = 0, high = 0, filter = 0, echo = 0, reverb = 0, flanger = 0;
        float matchGain = 1;
    };
    struct State
    {
        Deck decks[2];
        double crossfade = 0;
        bool automatic = false, fading = false;
        int lead = 0;
        int finished = -1;
        bool startPending = false, mixQueued = false;
        int mixBars = 16;
        Plan plan;
        Bands mix[2];
    };
    State status() const;
    const DjTrack* track(int d) const { return audio_[d].get(); } // UI thread only
    void load(int d, std::unique_ptr<DjTrack>);
    void play(int d);
    void cue(int d);
    void seek(int d, double fraction);
    void trim(int d, float gain);
    void control(int d, midi::DjControl, const midi::ControlChange&);
    static float value(const State&, int d, midi::DjControl);
    static Plan plan(const DjAnalysis&, const DjAnalysis&, double speed, double now, bool early = false, int bars = 16);
    static Bands mixBands(double progress, bool incoming) noexcept;
    void setMixBars(int bars);
    void crossfade(double value);
    void automatic(bool on);
    void mixNow();
    void stop();
    void render(float* const* outputs, int channels, int count, double rate) noexcept;
private:
    struct Effects
    {
        struct Channel
        {
            std::vector<float> delay, feedback, room, loop;
            float bass = 0, treble = 0, filter = 0, damp = 0;
        };
        Channel channels[2];
        int head = 0, valid = 0, rollStart = -1, rollFrames = 0, rollOffset = 0;
        double phase = 0;
        Deck smooth;
        Effects();
        void reset();
        void process(float* samples, const Deck&, double rate, double bpm, Bands);
    };
    struct Grain
    {
        double offset = 0, previous = 0;
        int remaining = 0, overlap = 0;
        void read(const DjTrack&, double pos, double rate, double speed, float* samples);
    };
    Grain grains_[2];
    std::unique_ptr<Effects> effects_[2];
    void replan();
    void transition(const Plan&);
    juce::CriticalSection& lock_;
    std::unique_ptr<DjTrack> audio_[2];
    State state_;
    double fadeSeconds_ = 0, fadeDuration_ = 0;
    double followSpeed_ = 1, nextSync_ = 0;
    int syncBeat_ = 0;
    void followKick(int lead) noexcept;
    void updateBands(int lead, double progress, double rate) noexcept;
    DjTrack::Spectrum balance_, balanceTarget_;
    int balanceCountdown_ = 0;
};
}
