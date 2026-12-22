#pragma once
// MAS-10. Sonora Master: one device holding the whole mastering chain as modules, in the order
// Equalizer, Dynamics, Stabilizer, Clarity, Impact, Low End Focus, Exciter, Imager, Maximizer.
// The modules (src/dsp/master) are our own implementations of behaviour measured on the reference suite
// (docs/SONORA_MASTER.md). A module that is off costs nothing and adds no latency.

#include "devices/NativeDevice.h"
#include "dsp/AudioDisplayTap.h"
#include "dsp/master/Clarity.h"
#include "dsp/master/Dynamics.h"
#include "dsp/master/Equalizer.h"
#include "dsp/master/Exciter.h"
#include "dsp/master/Imager.h"
#include "dsp/master/Impact.h"
#include "dsp/master/LowEndFocus.h"
#include "dsp/master/Maximizer.h"
#include "dsp/master/Stabilizer.h"

namespace sonora::devices
{
// Filled while the parameter list is built, so it has to exist before NativeDevice is constructed.
struct SonoraMasterLayout
{
    struct Binding
    {
        enum Kind { Float, Percent, Int, Bool } kind; // Percent: the parameter is a 0..1 fraction (the app's "%" unit), the module takes 0..100
        void* target;
    };
    static constexpr int moduleCount = 9;
    std::vector<Binding> bindings_;
    std::vector<DeviceProcessor::UiGroup> groups_;
    int enable_[moduleCount]{}, first_[moduleCount]{};
    int chain_ = 0; // first of the nine position parameters (MAS-10h), after the last module
};

class SonoraMaster final : private SonoraMasterLayout, public NativeDevice
{
public:
    enum Module { Eq, Dyn, Stab, Clar, Imp, Lef, Exc, Img, Max };
    using SonoraMasterLayout::moduleCount;
    static const char* moduleName(int module);

    SonoraMaster();
    std::string name() const override { return "Sonora Master"; }
    std::vector<UiGroup> uiGroups() const override { return groups_; }
    void prepare(double rate, int maxBlock) override;
    void reset() override;
    int latencySamples() const override { return latency_.load(std::memory_order_relaxed); }
    void process(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    int enableIndex(int module) const { return enable_[module]; }
    int firstParameter(int module) const { return first_[module]; }
    int parameterCount(int module) const { return (module + 1 < moduleCount ? first_[module + 1] : chain_) - first_[module]; }
    // MAS-10h. Processing order: every module has a position 1..9; equal positions keep the default order.
    int positionIndex(int module) const { return chain_ + module; }
    void order(int modules[moduleCount]) const;       // from the parameter values; any thread
    void setOrder(const int modules[moduleCount]);    // writes positions 1..9
    int find(const std::string& id) const;

    // MAS-12, the one-click assistant listens to the input (before the modules) for a few seconds. Message thread;
    // the audio thread fills buffers allocated in prepare(). Silence before the music starts is not recorded.
    static constexpr double learnSeconds = 8.0;
    void startLearn();
    void cancelLearn();
    float learnProgress() const;      // -1 idle, 0..1 while listening, 1 when full
    // When full: hands over the recording and goes back to idle.
    bool takeLearned(std::vector<float>& left, std::vector<float>& right, double& rate);

    dsp::AudioDisplayTap outputTap; // Only the expanded face requests the spectrum.

    // Meters and curves for the UI. Any thread.
    dsp::master::Stabilizer& stabilizer() { return stabilizer_; }
    dsp::master::Clarity& clarity() { return clarity_; }
    dsp::master::Dynamics& dynamics() { return dynamics_; }
    float maximizerReduction() const { return maximizer_.reduction(); }
    // The equaliser curve from the current parameter values, on a UI-side copy of the design.
    double eqMagnitudeDb(double hz);

private:
    struct Builder;
    void sync();
    int moduleLatency(int module) const;

    bool on_[moduleCount]{}, was_[moduleCount]{};
    int position_[moduleCount]{}, order_[moduleCount]{0, 1, 2, 3, 4, 5, 6, 7, 8};
    double rate_ = 48000;
    std::atomic<int> latency_{0};
    std::vector<float> scratch_, bypass_[2];     // bypass_: the dry signal held back by the latency while bypassed
    int bypassPos_ = 0;
    std::vector<float> learn_[2];
    std::atomic<int> learnState_{0}, learnFill_{0};  // 0 idle, 1 listening, 2 full
    int exciterModes_[4]{5, 5, 5, 5}, eqShapes_[dsp::master::Equalizer::numBands]{}, eqMode_ = 0, dynDetector_ = 0, dynFilter_ = 0, lefMode_ = 0;

    dsp::master::Equalizer equalizer_, eqView_;
    dsp::master::Dynamics dynamics_;
    dsp::master::Stabilizer stabilizer_;
    dsp::master::Clarity clarity_;
    dsp::master::Impact impact_;
    dsp::master::LowEndFocus lowEnd_;
    dsp::master::Exciter exciter_;
    dsp::master::Imager imager_;
    dsp::master::Maximizer maximizer_;
};
} // namespace sonora::devices
