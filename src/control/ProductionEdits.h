#pragma once

#include "core/Edit.h"
#include "control/ProductionPresets.h"
#include "control/ProductionVoices.h"

#include <juce_core/juce_core.h>

namespace sonora::control
{

struct ProductionEdit
{
    model::EditCommand command;
    std::string errorCode, message;
    std::vector<int> locatorIds, trackIds;
    int skippedLocators = 0, clipsChanged = 0;
    double endBeat = 0;
};

ProductionEdit buildProductionEdit(const model::Song&, const model::production::Style&, double startBeat,
                                   bool markersOnly, const juce::File& starterMedia,
                                   const ProductionCatalog& catalog = factoryProductionPresets());
ProductionEdit buildBassGrooveEdit(const model::Song&, const model::production::BassPattern&, int trackIndex,
                                  double startBeat);

ProductionEdit replaceTrackBassGroove(const model::Song&, const model::production::BassPattern&, int trackIndex,
                                      const ProductionCatalog& catalog = factoryProductionPresets());

void markProductionTrack(model::Track&, model::production::Role, const std::array<int, 4>& harmony, int referenceScale);
model::production::Role productionTrackRole(const model::Song&, int trackIndex);
int productionVoiceTarget(const model::Song&, int selectedTrack, model::production::Role);
ProductionEdit setProductionScale(const model::Song&, int root, int scale);
ProductionEdit setProductionVoice(const model::Song&, const VoicePreset&, int trackIndex);

} // namespace sonora::control
