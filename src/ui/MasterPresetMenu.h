#pragma once
// MAS-11: the preset menu of Sonora Master, shared by the Master View and the device's face (app and VST3).
// Folders become submenus: Global first (the whole chain), then one per module.

#include "devices/native/SonoraMasterPresets.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace sonora::ui
{
// Item ids are 1 + the entry's index. An empty list gives one disabled line that says where presets are looked for.
juce::PopupMenu buildMasterPresetMenu(const std::vector<devices::MasterPresetEntry>& entries);
// One line for the status text: "Warm Master: 3 modules" or "...: partial, 2 notes".
std::string masterPresetSummary(const devices::MasterPresetResult&);
// Scans, shows the menu at the pointer, applies the chosen preset to `device` and reports it. `alive` guards the
// device and the callback's owner.
void showMasterPresetMenu(devices::SonoraMaster& device, std::function<double()> bpm, std::weak_ptr<int> alive,
                          std::function<void(const devices::MasterPresetResult&)> done);
} // namespace sonora::ui
