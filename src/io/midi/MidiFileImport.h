#pragma once
// MIDI files dropped from Finder or the browser (UI-25c): a Standard MIDI File (format 0, 1 or 2) read into notes, and
// the undoable edit that places them as MIDI clips. Like Live, every track and channel of the file goes into one clip,
// the file's tempo is not applied to the set, and the clip lasts until the file's end rounded up to a whole bar.
// No JUCE audio module; the files are read before placeMidiFiles, which never touches the disk.

#include "core/Edit.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sonora::io
{

struct ImportedMidi
{
    std::string path;                 // absolute
    std::string name;                 // the first track name in the file, else the file name
    std::vector<model::MidiNote> notes; // beats from the file's start
    double endBeats = 0;              // the last note end or end-of-track, whichever is later
    double tempo = 0;                 // the file's first tempo (0: none)
    int timeSigNumerator = 0, timeSigDenominator = 0; // the file's first signature (0: none)
};

// .mid / .midi / .smf (extension only).
bool isMidiFile(const std::string& path);

// Parses SMF bytes. Returns false and sets `error` when the data is not a usable MIDI file.
bool parseSmf(const uint8_t* data, size_t size, ImportedMidi& out, std::string& error);
bool readMidiFile(const std::string& path, ImportedMidi& out, std::string& error);

struct MidiDropTarget
{
    int track = -1;   // a MIDI track index, or -1 for a new MIDI track after the last track
    double beat = 0;  // Arrangement start (scene < 0)
    int scene = -1;   // >= 0: Session slot of the first file
    bool oneTrackPerFile = false;
    int launchMode = 0; // of the Session clips it creates
};

struct MidiDropPlan
{
    model::EditCommand command; // no apply when nothing could be placed
    int firstTrack = -1;
    int placed = 0;
    bool newTrackForKind = false; // the target was not a MIDI track: a new MIDI track after it took the files
    std::string error;
};

// Several files stack on the target track (Arrangement: end to end; Session: consecutive slots), or each further file
// gets its own new MIDI track with `oneTrackPerFile`.
MidiDropPlan placeMidiFiles(const model::Song& song, const std::vector<ImportedMidi>& files, MidiDropTarget target);

} // namespace sonora::io
