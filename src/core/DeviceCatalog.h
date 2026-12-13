#pragma once
// Static knowledge about Live's built-in device element names.
// Source of truth for the names: the schema shipped with Live
// (Contents/App-Resources/Schema/12.0_*.txt) and real .als files. See docs/ALS_FORMAT.md.

#include <span>
#include <string>
#include <string_view>

namespace sonora::model
{

struct Device;
struct Track;

enum class DeviceRole
{
    Instrument,
    AudioEffect,
    MidiEffect,
    Unknown
};

struct CatalogEntry
{
    std::string_view xmlTag;      // element name in .als
    std::string_view displayName; // what Live shows
    DeviceRole role;
    bool implemented; // true when Sonora has a native implementation (src/devices/native)
};

// Shared role resolution uses plugin metadata, never display-name guesses.
DeviceRole deviceRole(const Device& device);
int instrumentIndex(const Track& track);
bool isMidiOnly(const Track& track);

// Returns nullptr when the tag is not in the catalog (or a "max:" replacement key).
const CatalogEntry* findCatalogEntry(std::string_view xmlTag);
std::span<const CatalogEntry> deviceCatalog();
std::string_view deviceCategory(const CatalogEntry& entry);

// Current display name for saved Prism patches and native devices from before the rename.
std::string prismDisplayName(std::string_view savedName);

// The device a browser entry inserts into a set saved with `schemaVersion` (the header's MinorVersion): the browser's
// Auto Filter is the reference's 12.4 device (AutoFilter2); a set from Live 11 gets the legacy AutoFilter instead, because
// its header cannot be raised to 12.4 without skipping the reference's 11 -> 12 upgrade (AlsWriter raises 12.x headers).
std::string_view insertedDeviceTag(std::string_view xmlTag, std::string_view schemaVersion);

bool isRackTag(std::string_view xmlTag);
bool isMaxForLiveTag(std::string_view xmlTag);
// Max for Live patches Sonora replaces with a native device, keyed by the .amxd file name without extension
// (Device::maxPatch). Returns the device's display name, or an empty view when the patch is not supported (DEV-23).
std::string_view maxForLiveNativeName(std::string_view patchName);
// The same replacements as browser entries: xmlTag is "max:<patch>" (findCatalogEntry resolves it, and
// devices::nativeDeviceModel builds the MxDevice model). Not part of deviceCatalog().
std::span<const CatalogEntry> maxForLiveReplacements();

} // namespace sonora::model
