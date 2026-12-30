// UI-25c: MIDI files dropped from Finder or the browser become MIDI clips (io/midi/MidiFileImport).
#include "TestFramework.h"

#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "io/midi/MidiFileExport.h"
#include "io/midi/MidiFileImport.h"

#include <juce_core/juce_core.h>

#include <cmath>

using namespace sonora;

namespace
{
int trackOfKind(const model::Song& song, model::TrackKind kind)
{
    for (size_t i = 0; i < song.tracks.size(); ++i)
        if (song.tracks[i].kind == kind) return (int) i;
    return -1;
}

model::MidiNote note(double start, double duration, int pitch, float velocity)
{
    model::MidiNote n; n.start = start; n.duration = duration; n.pitch = pitch; n.velocity = velocity; return n;
}

void appendTrack(std::vector<uint8_t>& file, const std::vector<uint8_t>& body)
{
    file.insert(file.end(), {'M', 'T', 'r', 'k'});
    for (int shift = 24; shift >= 0; shift -= 8) file.push_back((uint8_t) (body.size() >> shift));
    file.insert(file.end(), body.begin(), body.end());
}
} // namespace

TEST_CASE("MIDI import: a file Sonora exports reads back with the same notes, tempo and meter")
{
    model::Clip clip;
    clip.kind = model::Clip::Kind::Midi;
    clip.loop = {0.0, 8.0, 0.0, true};
    clip.notes = {note(0.0, 1.0, 36, 100), note(1.5, 0.5, 43, 80), note(6.0, 1.0, 48, 127)};
    const auto bytes = io::midiClipToSmf(clip, 140.0, 3, 4, 960);
    io::ImportedMidi read;
    std::string error;
    REQUIRE(io::parseSmf(bytes.data(), bytes.size(), read, error));
    REQUIRE(read.notes.size() == 3);
    CHECK_NEAR(read.notes[0].start, 0.0, 1e-9);
    CHECK_NEAR(read.notes[0].duration, 1.0, 1e-9);
    CHECK(read.notes[0].pitch == 36);
    CHECK_NEAR(read.notes[0].velocity, 100.0f, 1e-6);
    CHECK_NEAR(read.notes[1].start, 1.5, 1e-9);
    CHECK(read.notes[1].pitch == 43);
    CHECK_NEAR(read.notes[2].start, 6.0, 1e-9);
    CHECK_NEAR(read.notes[2].velocity, 127.0f, 1e-6);
    CHECK_NEAR(read.tempo, 140.0, 0.01);
    CHECK(read.timeSigNumerator == 3);
    CHECK(read.timeSigDenominator == 4);
    CHECK(read.endBeats >= 7.0 - 1e-9);
}

TEST_CASE("MIDI import: format 1 tracks merge, running status and note-on velocity 0 end notes, a track name names the clip")
{
    std::vector<uint8_t> file{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 3, 0x01, 0xe0}; // format 1, 3 chunks, 480 ppq
    // Conductor track: tempo 120 and a name.
    appendTrack(file, {0x00, 0xff, 0x51, 0x03, 0x07, 0xa1, 0x20,
                       0x00, 0xff, 0x03, 0x05, 'P', 'i', 'a', 'n', 'o',
                       0x00, 0xff, 0x2f, 0x00});
    // Channel 1: C4 for one beat via running status (note-on velocity 0 ends it), then E4 held 2 beats with a real
    // note-off; a sysex in between must not break running status handling.
    appendTrack(file, {0x00, 0x90, 60, 100,
                       0x83, 0x60, 60, 0,             // +480, running status, velocity 0 = off
                       0x00, 0xf0, 0x03, 0x7e, 0x01, 0xf7,
                       0x00, 0x90, 64, 90,
                       0x87, 0x40, 0x80, 64, 0x40,    // +960
                       0x00, 0xff, 0x2f, 0x00});
    // Channel 10: a kick at beat 0 that is never released, and an end of track at beat 5.
    appendTrack(file, {0x00, 0x99, 36, 127,
                       0x89, 0x60, 0xb9, 7, 100,      // +1248 = 2.6 beats, controller (ignored)
                       0x86, 0x30, 0xff, 0x2f, 0x00}); // +816 -> tick 2064... end of track
    io::ImportedMidi read;
    std::string error;
    REQUIRE(io::parseSmf(file.data(), file.size(), read, error));
    CHECK(read.name == "Piano");
    REQUIRE(read.notes.size() == 3);
    // Sorted by start, then pitch.
    CHECK(read.notes[0].pitch == 36);
    CHECK(read.notes[1].pitch == 60);
    CHECK_NEAR(read.notes[1].duration, 1.0, 1e-9);
    CHECK(read.notes[2].pitch == 64);
    CHECK_NEAR(read.notes[2].start, 1.0, 1e-9);
    CHECK_NEAR(read.notes[2].duration, 2.0, 1e-9);
    CHECK_NEAR(read.notes[0].duration, 2064.0 / 480.0, 1e-9); // held to its track's end
    CHECK_NEAR(read.endBeats, 2064.0 / 480.0, 1e-9);
    CHECK_NEAR(read.tempo, 120.0, 0.01);

    io::ImportedMidi bad;
    const std::vector<uint8_t> junk{'R', 'I', 'F', 'F', 0, 0, 0, 0};
    CHECK(! io::parseSmf(junk.data(), junk.size(), bad, error));
    CHECK(error == "Not a MIDI file");
    std::vector<uint8_t> smpte{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0xe7, 0x28};
    CHECK(! io::parseSmf(smpte.data(), smpte.size(), bad, error));
    CHECK(io::isMidiFile("/x/Groove.MID"));
    CHECK(io::isMidiFile("/x/a.midi"));
    CHECK(! io::isMidiFile("/x/a.wav"));
}

TEST_CASE("MIDI import: drops on a MIDI track stack end to end in whole bars, in one undo step")
{
    auto song = io::parseAls(*io::createNewSetDom(), "/tmp/sonora_midi_drop.als").song;
    REQUIRE(song != nullptr);
    const int midi = trackOfKind(*song, model::TrackKind::Midi);
    REQUIRE(midi >= 0);
    const auto tracksBefore = song->tracks.size();
    const auto clipsBefore = song->tracks[(size_t) midi].arrangementClips.size();

    io::ImportedMidi a; a.name = "Bass"; a.notes = {note(0, 0.5, 40, 100), note(4.5, 1.0, 43, 90)}; a.endBeats = 5.5; // 2 bars
    io::ImportedMidi b; b.name = "Chords"; b.notes = {note(0, 4, 60, 70)}; b.endBeats = 4.0;                         // 1 bar
    auto plan = io::placeMidiFiles(*song, {a, b}, {midi, 4.0, -1, false});
    REQUIRE(plan.command.apply != nullptr);
    CHECK(plan.placed == 2);
    CHECK(plan.firstTrack == midi);
    CHECK(! plan.newTrackForKind);
    CHECK(plan.command.label == "Insert 2 MIDI Files");
    plan.command.apply(*song);
    CHECK(song->tracks.size() == tracksBefore);
    const auto& clips = song->tracks[(size_t) midi].arrangementClips;
    REQUIRE(clips.size() == clipsBefore + 2);
    const auto& bass = clips[clipsBefore];
    CHECK(bass.kind == model::Clip::Kind::Midi);
    CHECK(bass.name == "Bass");
    CHECK_NEAR(bass.currentStart, 4.0, 1e-9);
    CHECK_NEAR(bass.currentEnd, 12.0, 1e-9);
    CHECK_NEAR(bass.loop.loopEnd, 8.0, 1e-9);
    REQUIRE(bass.notes.size() == 2);
    CHECK(bass.notes[1].pitch == 43);
    CHECK_NEAR(clips[clipsBefore + 1].currentStart, 12.0, 1e-9);
    CHECK_NEAR(clips[clipsBefore + 1].currentEnd, 16.0, 1e-9);
    plan.command.revert(*song);
    CHECK(song->tracks[(size_t) midi].arrangementClips.size() == clipsBefore);
}

TEST_CASE("MIDI import: an audio target or empty space gets a new MIDI track; Session drops fill slots; saves and reloads")
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_midi_drop");
    folder.deleteRecursively();
    REQUIRE(folder.createDirectory());
    io::NewSetOptions options; options.scenes = 2;
    const auto source = folder.getChildFile("Drop.als");
    std::string error;
    REQUIRE(io::writeAlsDom(*io::createNewSetDom(options), source, error));
    auto loaded = io::loadAls(source);
    REQUIRE(loaded);
    auto& song = *loaded.song;
    const int audio = trackOfKind(song, model::TrackKind::Audio);
    REQUIRE(audio >= 0);
    const auto tracksBefore = song.tracks.size();

    io::ImportedMidi a; a.name = "Lead"; a.notes = {note(0, 1, 72, 110), note(2, 1, 74, 100)}; a.endBeats = 3;
    {
        auto onAudio = io::placeMidiFiles(song, {a}, {audio, 0.0, -1, false});
        REQUIRE(onAudio.command.apply != nullptr);
        CHECK(onAudio.newTrackForKind);
        CHECK(onAudio.firstTrack == audio + 1);
        auto copy = song;
        onAudio.command.apply(copy);
        REQUIRE(copy.tracks.size() == tracksBefore + 1);
        CHECK(copy.tracks[(size_t) audio].kind == model::TrackKind::Audio);
        CHECK(copy.tracks[(size_t) audio + 1].kind == model::TrackKind::Midi);
        REQUIRE(copy.tracks[(size_t) audio + 1].arrangementClips.size() == 1);
    }

    auto plan = io::placeMidiFiles(song, {a, a}, {-1, 0.0, 1, false, 2}); // Session: slots 1 and 2 (a scene is added)
    REQUIRE(plan.command.apply != nullptr);
    CHECK(plan.command.structureChanged);
    plan.command.apply(song);
    REQUIRE(song.tracks.size() == tracksBefore + 1);
    const auto& created = song.tracks.back();
    CHECK(created.kind == model::TrackKind::Midi);
    CHECK(created.name == "Lead");
    CHECK(song.scenes.size() == 3);
    REQUIRE(created.slots[1].clip.has_value());
    REQUIRE(created.slots[2].clip.has_value());
    CHECK(created.slots[1].clip->notes.size() == 2);
    CHECK(created.slots[1].clip->launchMode == 2); // the Default Launch Mode

    const auto saved = folder.getChildFile("Saved.als");
    REQUIRE(io::saveAls(song, saved).ok);
    auto again = io::loadAls(saved);
    REQUIRE(again);
    REQUIRE(again.song->tracks.size() == tracksBefore + 1);
    const auto& reloaded = again.song->tracks.back();
    CHECK(reloaded.kind == model::TrackKind::Midi);
    REQUIRE(reloaded.slots.size() == 3);
    REQUIRE(reloaded.slots[2].clip.has_value());
    const auto& clip = *reloaded.slots[2].clip;
    CHECK(clip.name == "Lead");
    REQUIRE(clip.notes.size() == 2);
    CHECK(clip.notes[0].pitch == 72);
    CHECK_NEAR(clip.notes[1].start, 2.0, 1e-9);
    CHECK_NEAR(clip.loop.loopEnd, 4.0, 1e-9);

    plan.command.revert(song);
    CHECK(song.tracks.size() == tracksBefore);
    CHECK(io::placeMidiFiles(song, {a}, {(int) song.tracks.size() + 2, 0.0, -1, false}).command.apply == nullptr);
    CHECK(io::placeMidiFiles(song, {}, {audio, 0.0, -1, false}).command.apply == nullptr);
    folder.deleteRecursively();
}

TEST_CASE("MIDI import: a .mid file on disk keeps the file name when its track is only named \"Track 1\"")
{
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Sonora Groove.mid");
    std::vector<uint8_t> bytes{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96};
    appendTrack(bytes, {0x00, 0xff, 0x03, 0x07, 'T', 'r', 'a', 'c', 'k', ' ', '1',
                        0x00, 0x90, 50, 64, 0x60, 0x80, 50, 0, 0x00, 0xff, 0x2f, 0x00});
    REQUIRE(file.replaceWithData(bytes.data(), bytes.size()));
    io::ImportedMidi read;
    std::string error;
    REQUIRE(io::readMidiFile(file.getFullPathName().toStdString(), read, error));
    CHECK(read.name == "Sonora Groove");
    REQUIRE(read.notes.size() == 1);
    CHECK_NEAR(read.notes[0].duration, 1.0, 1e-9);
    file.deleteFile();
    CHECK(! io::readMidiFile(file.getFullPathName().toStdString(), read, error));
}
