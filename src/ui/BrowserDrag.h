#pragma once

#include <string>
#include <vector>

namespace sonora::ui
{
struct BrowserDrag
{
    // TrackDevice (UI-7c): a device's title dragged out of the device view onto another track. Opt held at the drop
    // copies it (same parameters and state); otherwise it moves.
    // DevicePreset (LIB-2): a reference device preset (.adv); value = its absolute path, label = the preset's name.
    // SpliceSample (SPL-5): a Splice search row; value = the asset uuid, label = the file name. The app buys (if needed)
    // and downloads the WAV on drop, then places it warped to the project tempo and transposed to the project key.
    // MidiFile (UI-25c): .mid files from Finder or the browser; value = the first absolute path, files = every path. They
    // become MIDI clips on a MIDI track (another track kind, or the space below the tracks, gets a new MIDI track).
    enum class Kind { Sample, NativeDevice, Plugin, TrackDevice, DevicePreset, SpliceSample, MidiFile } kind = Kind::Sample;
    std::string value, label; // absolute sample/preset path, native tag, or scanned plugin identifier
    std::vector<std::string> files{}; // Sample drags of several files (Finder): every path, `value` is the first
    bool oneTrackPerFile = false;   // Cmd held at the drop: each further file gets its own new audio (or MIDI) track
    int sourceTrack = -1, deviceId = -1; // TrackDevice: where the device is now (UI track index, model device id)
    bool copy = false;                   // TrackDevice: Opt held (follows the latest drag event, then the drop)
    // UI-84: a device or preset dropped on the device chain: the top-level index it was dropped before (the chain's
    // length = after the last device). -1 = no place (track headers, clips, double-click): the insertion policy decides.
    int chainPosition = -1;
    std::vector<int> deviceIds{}; // top-level selection in chain order at drag start, for Option-copy
};
} // namespace sonora::ui
