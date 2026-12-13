#pragma once

#include "core/Production.h"

namespace sonora::control
{

struct VoicePreset
{
    std::string_view id, name;
    model::production::Role role;
};

std::span<const VoicePreset> productionVoices();
const VoicePreset* findProductionVoice(std::string_view id);
const VoicePreset& defaultProductionVoice(model::production::Role, model::production::Family);
model::Device productionInstrument(const VoicePreset&, bool withSpace = true);
std::vector<model::MidiNote> productionPhrase(const VoicePreset&, model::production::SectionKind,
                                            int root, int scale, const std::array<int, 4>& harmony);

} // namespace sonora::control
