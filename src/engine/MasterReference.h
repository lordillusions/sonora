#pragma once
#include "core/ToneBands.h"
#include "dsp/Fft.h"
#include "dsp/Loudness.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace sonora::engine
{
// MAS-1. Identical window, power averaging and band boundaries for Main and the file.
struct MasterProfile
{
    static constexpr int bins = 192;
    using Curve = std::array<float, bins>;
    Curve current{}, mean{};
    std::array<float, 3> energy{};
    std::array<float, 2> image{}; // Mid and Side power above 320 Hz
    std::array<float, model::masterCentres.size()> points{};
    uint64_t frames = 0, audible = 0;
};

// MAS-5. A representative set of active sections, separate from whole-song LUFS.
struct MasterFocus
{
    MasterProfile profile;
    float lufs = dsp::kSilenceDb;
};

class MasterSpectrum
{
public:
    void prepare(double rate);
    void push(const float* l, const float* r, int count);
    const MasterProfile& profile() const { return profile_; }
private:
    void analyse();
    static constexpr int size = 4096;
    dsp::Fft fft_{12};
    std::vector<std::complex<float>> input_ = std::vector<std::complex<float>>(size), work_ = input_;
    std::array<float, size> window_{};
    MasterProfile profile_;
    std::array<double, MasterProfile::bins> sums_{};
    std::array<double, 3> energies_{};
    std::array<double, 2> image_{};
    std::array<double, model::masterCentres.size()> points_{};
    std::array<int, size / 2> pointAt_{};
    double rate_ = 48000;
    int fill_ = 0;
};

struct MasterReference
{
    std::string name;
    juce::AudioBuffer<float> audio;
    double rate = 0;
    MasterProfile profile;
    MasterFocus focus;
    std::array<float, 256> waveform{};
    float lufs = dsp::kSilenceDb, peak = dsp::kSilenceDb;
    static std::unique_ptr<MasterReference> read(const juce::File&, std::atomic<bool>& cancelled);
};

inline float spotifyGain(float integrated, float peak)
{
    if (integrated <= -70) return 0;
    const float wanted = -14 - integrated;
    return std::min(wanted, std::max(0.f, -1.f - peak));
}

// The owner swaps buffers on the message thread under the device callback lock.
// The live callback alone consumes the PCM. No pointer passes through the offline graph.
class ReferencePlayer
{
public:
    explicit ReferencePlayer(juce::CriticalSection& lock) : lock_(lock) {}
    void install(std::unique_ptr<MasterReference> reference);
    const MasterReference* file() const { return file_.get(); } // message thread only
    void render(float* const*, int channels, int n, double rate, bool playing);
    std::atomic<bool> selected{false}, active{false};
    std::atomic<float> trimDb{0}, progress{0}, seek{-1};
private:
    juce::CriticalSection& lock_;
    std::unique_ptr<MasterReference> file_;
    double position_ = 0;
    float mix_ = 0, gain_ = 1;
};
} // namespace sonora::engine
