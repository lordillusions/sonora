#pragma once

#include "ui/UiContext.h"
#include "devices/native/Utility.h"
#include "engine/EngineGraph.h"
#include "engine/MixCheck.h"
#include "engine/Transport.h"

namespace sonora::ui
{
// MAS-21. The target belongs to the envelope. The Utility knob always shows the live gain.
struct MixGain
{
    const model::AutomationEnvelope* envelope = nullptr;
    double cue = 0, barLength = 4;
    float target = 1, current = 1;
    bool duck = false, trim = false, bypass = false, overridden = false, online = false;
    int key = -1;

    static std::string db(float gain)
    {
        if (gain <= .0001f) return "-inf dB";
        const float value = 20 * std::log10(gain);
        if (std::abs(value) < .05f) return "0.0 dB";
        return (value > 0 ? "+" : "") + juce::String(value, 1).toStdString() + " dB";
    }

    std::string scope() const
    {
        if (trim) return "Whole song";
        if (! envelope) return "No gain lane";
        if (duck) return "Kick attacks";
        const auto& points = envelope->points;
        return "Bars " + std::to_string(1 + (int) std::floor(points.front().time / barLength)) +
            "–" + std::to_string((int) std::ceil(points.back().time / barLength));
    }

    std::string status() const
    {
        if (! online) return "Offline";
        if (bypass) return "Bypassed";
        if (overridden) return "Overridden";
        if (! envelope && ! trim) return "Missing lane";
        return {};
    }

    std::string action() const
    {
        if (! online || bypass || ! envelope) return {};
        if (overridden) return "Re-enable";
        if (duck) return "Play dip";
        return "Play bar " + std::to_string(1 + (int) std::floor(cue / barLength));
    }

    void audition(UiContext& ui, int track) const
    {
        if (! ui.transport || ui.recording || ui.recordingRequested || ui.exportOpen || action().empty()) return;
        if (overridden)
        {
            if (ui.reEnableControl) ui.reEnableControl(track, key);
            if (! ui.transport->isPlaying()) ui.transport->setPosition(ui.transport->positionBeats());
            return;
        }
        ui.arrangementCursor = cue;
        if (ui.mastering) ui.masterCue = cue;
        ui.transport->setPosition(cue);
        if (! ui.transport->isPlaying()) ui.transport->play();
    }
};

inline MixGain mixGain(const UiContext& ui, int track, int slot)
{
    MixGain g;
    const auto* lane = ui.song ? ui.trackAt(track) : nullptr;
    if (! lane || (size_t) slot >= lane->devices.size()) return g;
    const auto& device = lane->devices[(size_t) slot];
    g.barLength = 4. * std::max(1, ui.song->timeSigNumerator) / std::max(1, ui.song->timeSigDenominator);
    g.duck = device.displayName == "Mix Check • Bass duck";
    g.trim = device.displayName == "Mix Check • Trim";
    if (ui.graph && (size_t) track < ui.graph->nodes.size())
    {
        const auto& node = ui.graph->nodes[(size_t) track];
        const auto& processors = node.processorForModelDevice;
        if ((size_t) slot < processors.size())
            if (const auto* p = dynamic_cast<devices::Utility*>(processors[(size_t) slot]))
            {
                g.current = p->getParameter(devices::Utility::Gain);
                g.bypass = p->isBypassed();
                g.online = true;
                g.key = engine::automationOverrideKey(engine::AutomationBinding::Kind::DeviceParam, devices::Utility::Gain, slot);
                if (ui.controls && (size_t) node.controlIndex < ui.controls->size())
                    g.overridden = engine::isAutomationOverridden((*ui.controls)[(size_t) node.controlIndex], g.key);
            }
    }
    g.target = g.current;
    for (const auto& param : device.parameters)
    {
        if (param.path != "Gain" || param.automationTargetId < 0) continue;
        for (const auto& env : lane->automation)
        {
            if (env.targetId != param.automationTargetId || env.midiController >= 0 || env.points.empty()) continue;
            g.envelope = &env;
            // Read saved edits too, including gains the owner changed on the automation lane.
            const auto peak = std::max_element(env.points.begin(), env.points.end(), [](const auto& a, const auto& b) {
                return std::abs(a.value - 1.) < std::abs(b.value - 1.);
            });
            g.target = (float) peak->value;
            g.cue = std::max(0., peak->time - (g.duck ? 1. : 0.));
            return g;
        }
    }
    return g;
}
} // namespace sonora::ui
