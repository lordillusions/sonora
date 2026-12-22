#pragma once
// MAS-11. Presets of the reference mastering suite, read from the owner's own installation and applied to Sonora Master.
// Interop through the preset file format only (plain XML that lists the parameters a preset changes and the module
// chain): nothing from that product ships with Sonora, and a machine without it simply has no entries here.
//
// A global preset sets the whole chain: the modules it uses are switched on in its order, the others off. A module
// preset only sets its own module. What Sonora Master has no counterpart for (other modules, a few controls) is
// reported in `notes`, never silently faked.

#include "devices/native/SonoraMaster.h"

#include <string>
#include <vector>

namespace sonora::devices
{
struct MasterPresetEntry
{
    std::string folder; // "Global / Genre-Specific Mastering", "Maximizer", "User / Global"
    std::string name;
    std::string path;
    bool global = false;
};
// Presets found on this machine, sorted by folder and name. Empty when the reference suite is not installed.
std::vector<MasterPresetEntry> scanMasterPresets();
// The folders scanMasterPresets reads (tests and the "nothing found" message).
std::vector<std::string> masterPresetRoots();

struct MasterPresetResult
{
    bool ok = false;
    std::string name, comment, error;
    std::vector<std::string> chain;  // the preset's own chain, by the names in the file
    std::vector<std::string> notes;  // what could not be carried over
    int modules = 0;                 // modules of Sonora Master the preset set
    bool complete() const { return ok && notes.empty(); }
};
// `bpm`: tempo-synced times in a preset become milliseconds at this tempo.
MasterPresetResult applyMasterPresetXml(SonoraMaster&, const std::string& xml, double bpm = 120.0);
MasterPresetResult applyMasterPreset(SonoraMaster&, const std::string& path, double bpm = 120.0);
} // namespace sonora::devices
