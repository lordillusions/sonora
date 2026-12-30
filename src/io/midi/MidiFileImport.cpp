#include "io/midi/MidiFileImport.h"

#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>

namespace sonora::io
{

namespace
{
uint32_t read32(const uint8_t* p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3]; }
uint16_t read16(const uint8_t* p) { return (uint16_t) (p[0] << 8 | p[1]); }

// A variable-length quantity; false when it runs past `end` or is longer than 4 bytes.
bool readVarLen(const uint8_t*& p, const uint8_t* end, uint32_t& value)
{
    value = 0;
    for (int i = 0; i < 4; ++i)
    {
        if (p >= end) return false;
        const uint8_t b = *p++;
        value = value << 7 | (b & 0x7f);
        if ((b & 0x80) == 0) return true;
    }
    return false;
}

struct OpenNote
{
    uint64_t tick;
    int velocity;
};
} // namespace

bool isMidiFile(const std::string& path)
{
    return juce::File(juce::String::fromUTF8(path.c_str())).hasFileExtension("mid;midi;smf");
}

bool parseSmf(const uint8_t* data, size_t size, ImportedMidi& out, std::string& error)
{
    // Some tools wrap the SMF in a RIFF "RMID" container: the MThd chunk sits inside.
    const uint8_t* begin = data;
    const uint8_t* const end = data + size;
    for (const uint8_t* p = data; p + 14 <= end && p < data + 64; ++p)
        if (std::equal(p, p + 4, "MThd")) { begin = p; break; }
    if (begin + 14 > end || ! std::equal(begin, begin + 4, "MThd")) { error = "Not a MIDI file"; return false; }
    const uint32_t headerLength = read32(begin + 4);
    if (headerLength < 6 || begin + 8 + headerLength > end) { error = "Damaged MIDI file header"; return false; }
    const int format = read16(begin + 8);
    const int trackCount = read16(begin + 10);
    const uint16_t division = read16(begin + 12);
    if (format > 2) { error = "Unsupported MIDI file format " + std::to_string(format); return false; }
    if ((division & 0x8000) != 0) { error = "SMPTE-timed MIDI files are not supported"; return false; }
    const double ppq = division == 0 ? 96.0 : (double) division;

    out.notes.clear();
    out.endBeats = 0;
    out.tempo = 0;
    out.timeSigNumerator = out.timeSigDenominator = 0;
    std::string trackName;
    uint64_t lastTick = 0;
    // Format 2 holds independent sequences: they play one after another.
    uint64_t sequenceOffset = 0;

    const uint8_t* p = begin + 8 + headerLength;
    int tracksRead = 0;
    while (tracksRead < trackCount && p + 8 <= end)
    {
        const uint32_t length = read32(p + 4);
        const bool isTrack = std::equal(p, p + 4, "MTrk");
        const uint8_t* chunk = p + 8;
        const uint8_t* chunkEnd = (size_t) (end - chunk) < length ? end : chunk + length; // a truncated last chunk is read as far as it goes
        p = chunkEnd;
        if (! isTrack) continue; // unknown chunks are skipped, as the SMF spec asks
        ++tracksRead;

        std::map<int, std::deque<OpenNote>> open; // channel << 8 | pitch -> notes still sounding (first in, first out)
        uint64_t tick = sequenceOffset;
        uint8_t status = 0;
        const uint8_t* q = chunk;
        const auto closeNote = [&](int key, uint64_t at) {
            auto found = open.find(key);
            if (found == open.end() || found->second.empty()) return;
            const auto started = found->second.front();
            found->second.pop_front();
            model::MidiNote note;
            note.pitch = key & 0x7f;
            note.start = (double) started.tick / ppq;
            note.duration = std::max(1.0 / ppq, (double) (at - started.tick) / ppq);
            note.velocity = (float) std::clamp(started.velocity, 1, 127);
            out.notes.push_back(note);
        };
        while (q < chunkEnd)
        {
            uint32_t delta = 0;
            if (! readVarLen(q, chunkEnd, delta)) break;
            tick += delta;
            if (q >= chunkEnd) break;
            uint8_t byte = *q;
            if (byte & 0x80) { status = byte; ++q; }
            else if (status == 0 || status >= 0xf0) break; // running status without a channel status: damaged
            if (status == 0xff)
            {
                if (q >= chunkEnd) break;
                const uint8_t type = *q++;
                uint32_t len = 0;
                if (! readVarLen(q, chunkEnd, len) || (size_t) (chunkEnd - q) < len) break;
                if (type == 0x2f) { q = chunkEnd; break; }
                if (type == 0x51 && len == 3 && out.tempo <= 0)
                {
                    const uint32_t micros = (uint32_t) q[0] << 16 | (uint32_t) q[1] << 8 | q[2];
                    if (micros > 0) out.tempo = 60000000.0 / micros;
                }
                else if (type == 0x58 && len >= 2 && out.timeSigNumerator == 0 && q[0] > 0 && q[1] < 8)
                {
                    out.timeSigNumerator = q[0];
                    out.timeSigDenominator = 1 << q[1];
                }
                else if (type == 0x03 && trackName.empty() && len > 0)
                    trackName = juce::String::createStringFromData(q, (int) len).trim().toStdString();
                q += len;
                status = 0; // meta and sysex events cancel running status
                continue;
            }
            if (status == 0xf0 || status == 0xf7)
            {
                uint32_t len = 0;
                if (! readVarLen(q, chunkEnd, len) || (size_t) (chunkEnd - q) < len) break;
                q += len;
                status = 0;
                continue;
            }
            const int kind = status & 0xf0;
            const int dataBytes = kind == 0xc0 || kind == 0xd0 ? 1 : 2;
            if (chunkEnd - q < dataBytes) break;
            const int d1 = q[0] & 0x7f, d2 = dataBytes > 1 ? q[1] & 0x7f : 0;
            q += dataBytes;
            const int key = (status & 0x0f) << 8 | d1;
            if (kind == 0x90 && d2 > 0) open[key].push_back({tick, d2});
            else if (kind == 0x80 || kind == 0x90) closeNote(key, tick);
        }
        // Notes never released end where their track ends.
        for (auto& [key, notes] : open)
            while (! notes.empty()) closeNote(key, std::max(tick, notes.front().tick + 1));
        lastTick = std::max(lastTick, tick);
        if (format == 2) sequenceOffset = tick;
    }
    if (tracksRead == 0) { error = "The MIDI file has no tracks"; return false; }

    std::stable_sort(out.notes.begin(), out.notes.end(), [](const model::MidiNote& a, const model::MidiNote& b) {
        return std::abs(a.start - b.start) > 0 ? a.start < b.start : a.pitch < b.pitch;
    });
    out.endBeats = (double) lastTick / ppq;
    for (const auto& note : out.notes) out.endBeats = std::max(out.endBeats, note.start + note.duration);
    if (! trackName.empty()) out.name = trackName;
    return true;
}

bool readMidiFile(const std::string& path, ImportedMidi& out, std::string& error)
{
    const juce::File file(juce::String::fromUTF8(path.c_str()));
    out.path = path;
    out.name = file.getFileNameWithoutExtension().toStdString();
    if (! file.existsAsFile()) { error = "File not found"; return false; }
    if (file.getSize() > 64 * 1024 * 1024) { error = "The MIDI file is too large"; return false; }
    juce::MemoryBlock bytes;
    if (! file.loadFileAsData(bytes)) { error = "Could not read the file"; return false; }
    const auto fileName = out.name;
    if (! parseSmf(static_cast<const uint8_t*>(bytes.getData()), bytes.getSize(), out, error)) return false;
    // A generic track name ("Track 1", the sequencer's default) says less than the file's own name.
    const auto name = juce::String(out.name).trim();
    if (name.isEmpty() || name.equalsIgnoreCase("Untitled")
        || (name.startsWithIgnoreCase("Track") && name.substring(5).trim().containsOnly("0123456789")))
        out.name = fileName;
    return true;
}

MidiDropPlan placeMidiFiles(const model::Song& song, const std::vector<ImportedMidi>& files, MidiDropTarget target)
{
    MidiDropPlan plan;
    if (files.empty()) { plan.error = "No MIDI files to place"; return plan; }
    if (target.track >= (int) song.tracks.size()) { plan.error = "Drop MIDI files on a MIDI track"; return plan; }

    model::Song scratch = song;
    // A set with no MIDI clip yet (a new set) copies the clip format from the built-in template, as the app does on load.
    if (! scratch.midiClipTemplate) scratch.midiClipTemplate = std::make_shared<const std::string>(midiClipTemplate());
    std::vector<model::EditCommand> parts;
    const auto run = [&](model::EditCommand command) { command.apply(scratch); parts.push_back(std::move(command)); };
    const auto newTrack = [&](int position, model::TrackId group, const std::string& name) {
        int pointeeEnd = 0;
        auto track = createMidiTrack(scratch, name.empty() ? "MIDI" : name, 4, pointeeEnd);
        if (group >= 0) { track.groupId = group; track.outputRouting = "AudioOut/GroupTrack"; track.outputRoutingEdited = true; }
        run(model::insertTracks({std::move(track)}, pointeeEnd, "Insert MIDI Track", position));
        return position;
    };

    // An audio or group track cannot play notes: a new MIDI track right after it (in its group) takes the files.
    int track = target.track;
    if (track < 0)
        track = newTrack((int) scratch.tracks.size(), -1, files.front().name);
    else if (const auto& t = scratch.tracks[(size_t) track]; t.kind != model::TrackKind::Midi)
    {
        plan.newTrackForKind = true;
        track = newTrack(track + 1, t.kind == model::TrackKind::Group ? t.id : t.groupId, files.front().name);
    }
    plan.firstTrack = track;
    const auto group = scratch.tracks[(size_t) track].groupId;
    const double barBeats = std::max(0.25, song.timeSigNumerator * 4.0 / std::max(1, song.timeSigDenominator));
    double beat = std::max(0.0, target.beat);
    int scene = target.scene;
    for (size_t i = 0; i < files.size(); ++i)
    {
        const auto& file = files[i];
        if (i > 0 && target.oneTrackPerFile) track = newTrack(track + 1, group, file.name);
        const double length = std::max(1.0, std::ceil(file.endBeats / barBeats - 1e-6)) * barBeats;
        model::Clip clip;
        if (! model::makeEmptyMidiClip(scratch, target.scene >= 0 ? 0.0 : beat, length, clip))
        {
            plan.error = "Cannot create a MIDI clip: this set has no MIDI clip to copy the format from";
            plan.command = {};
            plan.placed = 0;
            return plan;
        }
        clip.name = file.name;
        clip.notes = file.notes;
        clip.colorIndex = scratch.tracks[(size_t) track].colorIndex;
        clip.loop.enabled = true;
        if (target.scene >= 0)
        {
            clip.launchMode = target.launchMode;
            run(model::setSessionClip(scratch, track, scene, std::move(clip)));
            if (! target.oneTrackPerFile) ++scene;
        }
        else
        {
            run(model::insertClip(track, std::move(clip), "Insert MIDI File"));
            if (! target.oneTrackPerFile) beat += length;
        }
        ++plan.placed;
    }
    plan.command = model::compose(plan.placed == 1 ? "Insert MIDI File" : "Insert " + std::to_string(plan.placed) + " MIDI Files", std::move(parts));
    return plan;
}

} // namespace sonora::io
