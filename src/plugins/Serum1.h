#pragma once
#include "plugins/SerumPatch.h"

namespace sonora::plugins
{
SerumPatchResult importSerum1(std::span<const uint8_t> bytes, const std::string& directory);
void prepareSerum1(devices::WavetableSynth&, const model::NativeContent&, std::vector<std::string>& warnings);
}
