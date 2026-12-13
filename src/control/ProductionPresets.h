#pragma once

#include "core/Production.h"

#include <juce_core/juce_core.h>

namespace sonora::control
{

struct ProductionCatalog
{
    std::vector<model::production::Style> styles;
    std::vector<model::production::BassPattern> bassPatterns;
    std::vector<std::string> rejected;
    int customCount = 0;

    const model::production::Style* style(std::string_view id) const;
    const model::production::BassPattern* bass(std::string_view id) const;
};

const ProductionCatalog& factoryProductionPresets();
juce::File productionPresetDirectory();
ProductionCatalog loadProductionPresets(const juce::File& directory);

} // namespace sonora::control
