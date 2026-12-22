#include "plugin/SonoraMasterPlugin.h"

#include "plugin/SonoraMasterPluginEditor.h"
#include "plugins/SonoraPluginState.h"

#include <algorithm>
#include <cmath>

namespace sonora::plugin
{
SonoraMasterPlugin::SonoraMasterPlugin()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
    device_.setBypassed(false); // the host has its own bypass
    const auto& infos = device_.parameters();
    reported_ = std::make_unique<std::atomic<float>[]>(infos.size());
    for (int i = 0; i < (int) infos.size(); ++i)
    {
        const auto& info = infos[(size_t) i];
        const bool logarithmic = (info.unit == "ms" || info.unit == "Hz") && info.minValue > 0;
        const bool integral = info.choices.empty() && ! info.isToggle && info.unit.empty() && info.maxValue <= 4 && info.minValue >= 0
            && info.name.find("Bands") != std::string::npos;
        // "Mode", "Gain" and "Amount" exist in several modules: the host sees the module in front.
        auto named = info;
        for (int module = 0; module < devices::SonoraMaster::moduleCount; ++module)
            if (i >= device_.firstParameter(module) && i < device_.firstParameter(module) + device_.parameterCount(module))
                named.name = std::string(devices::SonoraMaster::moduleName(module)) + " " + info.name;
        auto parameter = std::make_unique<DeviceParameter>(*this, i, named, integral, logarithmic);
        hostParameters_.push_back(parameter.get());
        reported_[(size_t) i].store(device_.getParameter(i));
        addParameter(parameter.release());
    }
    startTimerHz(20);
}

SonoraMasterPlugin::~SonoraMasterPlugin()
{
    stopTimer();
}

bool SonoraMasterPlugin::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto output = layouts.getMainOutputChannelSet();
    return (output == juce::AudioChannelSet::stereo() || output == juce::AudioChannelSet::mono())
        && layouts.getMainInputChannelSet() == output;
}

void SonoraMasterPlugin::setParameterValue(int index, float plainValue)
{
    if (index < 0 || index >= (int) hostParameters_.size()) return;
    device_.setParameter(index, plainValue);
    reported_[(size_t) index].store(device_.getParameter(index)); // the host knows this one already
}

void SonoraMasterPlugin::reportEditorChanges()
{
    // Message thread: a module switched or a maximizer mode chosen moves the latency.
    if (const int latency = device_.latencySamples(); latency != latency_)
    {
        latency_ = latency;
        setLatencySamples(latency);
    }
    for (size_t i = 0; i < hostParameters_.size(); ++i)
    {
        const float value = device_.getParameter((int) i);
        if (std::abs(value - reported_[i].load()) <= 0.0f) continue;
        reported_[i].store(value);
        auto* parameter = hostParameters_[i];
        parameter->beginChangeGesture();
        parameter->sendValueChangedMessageToListeners(parameter->getValue());
        parameter->endChangeGesture();
    }
}

void SonoraMasterPlugin::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    sampleRate_ = sampleRate;
    device_.prepare(sampleRate, samplesPerBlock);
    latency_ = device_.latencySamples();
    setLatencySamples(latency_);
}

void SonoraMasterPlugin::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    device_.process(buffer, midi);
    midi.clear();
}

juce::AudioProcessorEditor* SonoraMasterPlugin::createEditor()
{
    return new SonoraMasterPluginEditor(*this);
}

void SonoraMasterPlugin::getStateInformation(juce::MemoryBlock& destination)
{
    const auto bytes = plugins::encodeParameterState(device_, "SonoraMaster");
    destination.replaceAll(bytes.data(), bytes.size());
}

void SonoraMasterPlugin::setStateInformation(const void* data, int sizeInBytes)
{
    std::string error;
    if (sizeInBytes <= 0 || ! plugins::decodeParameterState(data, (size_t) sizeInBytes, device_, "SonoraMaster", "Sonora Master", error))
        buildLog.push_back("Could not restore the saved state: " + error); // never fail a load
    for (size_t i = 0; i < hostParameters_.size(); ++i) reported_[i].store(device_.getParameter((int) i));
}
} // namespace sonora::plugin

#ifndef SONORA_PLUGIN_NO_ENTRY
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new sonora::plugin::SonoraMasterPlugin();
}
#endif
