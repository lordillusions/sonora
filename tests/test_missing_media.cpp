// LIB-6 missing media: the reference's file CRC, finding what a set misses, the automatic search and its rules, the
// one-step relink (undo / redo) and that a relinked set saves and reloads pointing at the found files.
#include "TestFramework.h"

#include "core/SampleReplace.h"
#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "io/als/MediaSearch.h"
#include "io/als/SampleDrop.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>

using namespace sonora;

namespace
{
void writeTone(const juce::File& file, double hz, double seconds)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    std::vector<float> audio((size_t) (seconds * 44100.0));
    for (size_t i = 0; i < audio.size(); ++i) audio[i] = 0.5f * (float) std::sin(6.283185307179586 * hz * (double) i / 44100.0);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    REQUIRE(stream != nullptr);
    auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(44100.0).withNumChannels(1).withBitsPerSample(16));
    REQUIRE(writer != nullptr);
    const float* channels[] = {audio.data()};
    REQUIRE(writer->writeFromFloatArrays(channels, 1, (int) audio.size()));
}

juce::File scratch(const char* name)
{
    auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(name);
    folder.deleteRecursively();
    folder.createDirectory();
    return folder;
}

int firstAudioTrack(const model::Song& song)
{
    for (size_t i = 0; i < song.tracks.size(); ++i)
        if (song.tracks[i].kind == model::TrackKind::Audio) return (int) i;
    return -1;
}

const io::MissingMedia* entryNamed(const std::vector<io::MissingMedia>& list, const std::string& name)
{
    for (const auto& m : list)
        if (m.name == name) return &m;
    return nullptr;
}
} // namespace

TEST_CASE("missing media: the reference's OriginalCrc is CRC-16/0x8005 of the first 16 KB")
{
    const char* check = "123456789";
    CHECK(io::referenceCrc(check, 9) == 0xFEE8); // the catalogue check value of CRC-16/UMTS
    CHECK(io::referenceCrc(check, 0) == 0);
    const auto folder = scratch("sonora_media_crc");
    const auto file = folder.getChildFile("data.bin");
    juce::MemoryBlock bytes(40000);
    for (size_t i = 0; i < bytes.getSize(); ++i) static_cast<uint8_t*>(bytes.getData())[i] = (uint8_t) (i * 7 + 3);
    REQUIRE(file.replaceWithData(bytes.getData(), bytes.getSize()));
    CHECK(io::referenceFileCrc(file) == io::referenceCrc(bytes.getData(), io::kReferenceCrcBytes)); // only the head counts
    const auto id = io::fileIdentity(file);
    CHECK(id.size == 40000);
    CHECK(id.crc == (int) io::referenceCrc(bytes.getData(), io::kReferenceCrcBytes));
    CHECK(id.modDate == file.getLastModificationTime().toMilliseconds() / 1000);
    CHECK(io::fileIdentity(folder.getChildFile("none.bin")).size == 0);
    folder.deleteRecursively();
}

TEST_CASE("missing media: a moved sample folder is found by name, size and content; one undo step; saved and reloaded")
{
    const auto root = scratch("sonora_missing_media");
    const auto project = root.getChildFile("Song Project");
    const auto setFile = project.getChildFile("Song.als");
    project.createDirectory();
    io::NewSetOptions options; options.scenes = 2; options.tempo = 120.0;
    std::string error;
    REQUIRE(io::writeAlsDom(*io::createNewSetDom(options), setFile, error));
    auto song = io::loadAls(setFile).song;
    REQUIRE(song != nullptr);
    const int audio = firstAudioTrack(*song);
    REQUIRE(audio >= 0);

    // Samples outside the project (a sample library), and one inside it.
    const auto library = root.getChildFile("Library");
    const auto kick = library.getChildFile("Drums/Kick.wav"), snare = library.getChildFile("Drums/Snare.wav");
    const auto pad = project.getChildFile("Samples/Imported/Pad.wav");
    writeTone(kick, 60, 0.5);
    writeTone(snare, 200, 0.4);
    writeTone(pad, 330, 1.0);
    auto place = [&](const std::vector<io::DroppedSample>& samples, io::SampleDropTarget target) {
        auto plan = io::placeSamples(*song, samples, target);
        REQUIRE(plan.command.apply != nullptr);
        plan.command.apply(*song);
    };
    const auto path = [](const juce::File& f) { return f.getFullPathName().toStdString(); };
    place({{path(kick), 44100.0, 22050}, {path(snare), 44100.0, 17640}, {path(kick), 44100.0, 22050}}, {audio, 0.0, -1, false});
    place({{path(pad), 44100.0, 44100}}, {audio, 0.0, 0, false});
    {
        // A warp marker the relink must keep (the same media, so its analysis stays valid).
        auto& clip = song->tracks[(size_t) audio].arrangementClips[0];
        clip.warpMarkers = {{0.0, 0.0}, {0.25, 0.5}, {0.5, 1.0}};
    }
    REQUIRE(io::saveAls(*song, setFile).ok);
    {
        // Written the way the reference recognises a file later.
        const auto reloaded = io::loadAls(setFile);
        REQUIRE(reloaded.song != nullptr);
        const auto& ref = reloaded.song->tracks[(size_t) audio].arrangementClips[0].sample;
        CHECK(ref.originalFileSize == kick.getSize());
        CHECK(ref.originalCrc == (int) io::referenceFileCrc(kick));
        CHECK(ref.lastModDate == kick.getLastModificationTime().toMilliseconds() / 1000);
        CHECK(io::findMissingMedia(*reloaded.song).missing.empty());
        CHECK(io::findMissingMedia(*reloaded.song).referenced == 3);
    }

    // The library moves; a different "Snare.wav" (another sound) sits elsewhere, earlier in the search order.
    const auto moved = root.getChildFile("Sample Library");
    REQUIRE(library.moveFileTo(moved));
    const auto decoy = root.getChildFile("Other/Snare.wav");
    writeTone(decoy, 900, 0.4);
    // The project moves too: its own sample still resolves (project-relative).
    const auto movedProject = root.getChildFile("Renamed Project");
    REQUIRE(project.moveFileTo(movedProject));
    const auto movedSet = movedProject.getChildFile("Song.als");
    song = io::loadAls(movedSet).song;
    REQUIRE(song != nullptr);
    auto report = io::findMissingMedia(*song);
    CHECK(report.referenced == 3);
    REQUIRE(report.missing.size() == 3); // the pad too: placed by absolute path, it moved with the project
    const auto* missingKick = entryNamed(report.missing, "Kick.wav");
    REQUIRE(missingKick != nullptr);
    CHECK(missingKick->uses.size() == 2);
    CHECK(missingKick->uses[0].track == audio);
    CHECK(! missingKick->uses[0].device);
    CHECK(missingKick->expectedPath == path(kick));
    REQUIRE(entryNamed(report.missing, "Snare.wav") != nullptr);

    // Search Project finds the pad (now project-relative); nothing else is there.
    model::EditHistory history;
    io::MediaSearchOptions search;
    search.roots = {path(movedProject)};
    CHECK(io::searchMissingMedia(report.missing, search) == 1);
    CHECK(entryNamed(report.missing, "Kick.wav")->candidates.empty());
    {
        const auto* foundPad = entryNamed(report.missing, "Pad.wav");
        REQUIRE(foundPad->candidates.size() == 1);
        CHECK(foundPad->chosen == 0);
        const auto relinks = io::relinksFor(*song, report.missing);
        REQUIRE(relinks.size() == 1);
        CHECK(relinks[0].found.relativePathType == 3);
        CHECK(relinks[0].found.relativePath == "Samples/Imported/Pad.wav");
        auto command = model::relinkSamples(*song, relinks);
        REQUIRE(command.apply != nullptr);
        history.perform(*song, std::move(command));
        report = io::findMissingMedia(*song);
        REQUIRE(report.missing.size() == 2);
    }

    // The decoy's folder first, then the moved library: the right snare wins on size and content.
    search.roots = {path(root.getChildFile("Other")), path(moved)};
    int progressCalls = 0;
    search.progress = [&](int) { ++progressCalls; };
    CHECK(io::searchMissingMedia(report.missing, search) == 2);
    CHECK(progressCalls > 0);
    const auto* foundSnare = entryNamed(report.missing, "Snare.wav");
    REQUIRE(foundSnare->candidates.size() == 2);
    CHECK(foundSnare->chosen == 0);
    CHECK(foundSnare->candidates[0].path == path(moved.getChildFile("Drums/Snare.wav")));
    CHECK(foundSnare->candidates[0].sizeMatches);
    CHECK(foundSnare->candidates[0].crcMatches);
    CHECK(! foundSnare->candidates[1].crcMatches);
    const auto* foundKick = entryNamed(report.missing, "Kick.wav");
    REQUIRE(foundKick->candidates.size() == 1);
    CHECK(foundKick->chosen == 0);
    CHECK(foundKick->candidates[0].dateMatches); // a move keeps the modification date

    // One undo step for every reference.
    const auto relinks = io::relinksFor(*song, report.missing);
    REQUIRE(relinks.size() == 2);
    int relinked = 0;
    auto command = model::relinkSamples(*song, relinks, &relinked);
    REQUIRE(command.apply != nullptr);
    CHECK(relinked == 3); // two kicks and the snare
    CHECK(command.label == "Locate Missing Media");
    CHECK(command.tracks == std::vector<int>{audio});
    CHECK(! command.devicesChanged);
    history.perform(*song, std::move(command));
    CHECK(io::findMissingMedia(*song).missing.empty());
    CHECK(song->tracks[(size_t) audio].arrangementClips[0].sample.relinked);
    history.undo(*song);
    CHECK(io::findMissingMedia(*song).missing.size() == 2);
    history.redo(*song);
    CHECK(io::findMissingMedia(*song).missing.empty());
    // Nothing left to do: no command.
    CHECK(model::relinkSamples(*song, relinks).apply == nullptr);

    // Saved and reloaded: the clips point at the moved files and keep their warp markers and identity.
    REQUIRE(io::saveAls(*song, movedSet).ok);
    const auto again = io::loadAls(movedSet);
    REQUIRE(again.song != nullptr);
    CHECK(io::findMissingMedia(*again.song).missing.empty());
    const auto& clips = again.song->tracks[(size_t) audio].arrangementClips;
    REQUIRE(clips.size() == 3);
    REQUIRE(again.song->tracks[(size_t) audio].slots[0].clip.has_value());
    CHECK(io::resolveSamplePath(*again.song, again.song->tracks[(size_t) audio].slots[0].clip->sample) == path(movedProject.getChildFile("Samples/Imported/Pad.wav")));
    CHECK(io::resolveSamplePath(*again.song, clips[0].sample) == path(moved.getChildFile("Drums/Kick.wav")));
    CHECK(clips[0].warpMarkers.size() == 3);
    CHECK(clips[0].sample.originalCrc == (int) io::referenceFileCrc(moved.getChildFile("Drums/Kick.wav")));
    CHECK(clips[0].lengthSamples == 22050);
    root.deleteRecursively();
}

TEST_CASE("missing media: automatic choices follow the reference, and the search on open accepts only verified files")
{
    const auto root = scratch("sonora_missing_choice");
    const auto a = root.getChildFile("A/Hit.wav"), b = root.getChildFile("B/Hit.wav"), other = root.getChildFile("C/Hit.wav");
    writeTone(a, 100, 0.3);
    b.getParentDirectory().createDirectory();
    REQUIRE(a.copyFileTo(b)); // the same file in two places
    writeTone(other, 700, 0.5);
    const auto id = io::fileIdentity(a);

    io::MissingMedia known;
    known.name = "Hit.wav";
    known.ref.absolutePath = "/nowhere/Hit.wav";
    known.ref.originalFileSize = id.size;
    known.ref.originalCrc = id.crc;

    // One candidate of another size: the reference accepts it; the search on open does not.
    known.candidates = {io::rateCandidate(known.ref, other, 0)};
    CHECK(io::automaticChoice(known, false) == 0);
    CHECK(io::automaticChoice(known, true) == -1);
    // The same file twice: verified, the first wins either way.
    auto twins = known;
    twins.candidates = {io::rateCandidate(known.ref, a, 0), io::rateCandidate(known.ref, b, 1)};
    CHECK(twins.candidates[0].score() == twins.candidates[1].score());
    CHECK(io::automaticChoice(twins, true) == 0);
    // Nothing known about the file and two candidates: the user chooses.
    io::MissingMedia unknown;
    unknown.name = "Hit.wav";
    unknown.ref.absolutePath = "/nowhere/Hit.wav";
    unknown.candidates = {io::rateCandidate(unknown.ref, a, 0), io::rateCandidate(unknown.ref, other, 1)};
    CHECK(io::automaticChoice(unknown, false) == -1);
    unknown.candidates.resize(1);
    CHECK(io::automaticChoice(unknown, false) == 0);
    CHECK(io::automaticChoice(unknown, true) == -1); // nothing to verify it with

    // A search: a root inside another is not walked twice; a choice made by hand survives a later search.
    std::vector<io::MissingMedia> list{known};
    io::MediaSearchOptions search;
    search.roots = {root.getFullPathName().toStdString(), root.getChildFile("A").getFullPathName().toStdString()};
    search.confidentOnly = true;
    CHECK(io::searchMissingMedia(list, search) == 1);
    CHECK(list[0].candidates.size() == 3);
    CHECK(list[0].candidates[0].crcMatches);
    CHECK(list[0].candidates[2].path == other.getFullPathName().toStdString());
    list[0].candidates = {io::rateCandidate(list[0].ref, other)};
    list[0].chosen = 0;
    list[0].searched = false; // picked by hand
    io::searchMissingMedia(list, search);
    CHECK(list[0].candidates.size() == 1);
    CHECK(list[0].chosen == 0);
    // Cancelled: nothing changes.
    std::atomic<bool> cancel{true};
    std::vector<io::MissingMedia> fresh{known};
    search.cancel = &cancel;
    CHECK(io::searchMissingMedia(fresh, search) == 0);
    CHECK(! fresh[0].searched);

    // A found file inside the set's folder becomes project-relative.
    model::Song song;
    song.sourcePath = root.getChildFile("Set.als").getFullPathName().toStdString();
    const auto ref = io::foundFileRef(song, a.getFullPathName().toStdString());
    CHECK(ref.relativePathType == 3);
    CHECK(ref.relativePath == "A/Hit.wav");
    CHECK(io::foundFileRef(song, "/elsewhere/Hit.wav").relativePathType == 0);
    root.deleteRecursively();
}
