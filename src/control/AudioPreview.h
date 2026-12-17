#pragma once
#include "control/ControlService.h"

namespace sonora::control
{
// AGT-12. Only the file picker or a validated clip in the active set can supply a path.
// All decoding, rendering, analysis and encoding happens on a worker.
AudioWork audioPreview(juce::File, double offset, double seconds, juce::var receipt,
                       std::optional<model::Clip> clip = {}, double tempo = 0, bool session = false,
                       std::shared_ptr<engine::SampleSlot> slot = {});
juce::var previewSummary(const juce::var& result);
}
