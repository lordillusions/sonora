#pragma once
// LIB-6 Missing media: which sample files a set references but cannot find, and an automatic search for them, following
// the reference's File Manager > Missing Media Files (Live 12 manual 5.6 "Locating Missing Samples").
//
// A candidate is a file with the missing file's name (case-insensitive) under one of the searched folders. Candidates
// are ranked by what the set remembers about the file (model::FileRef): the content check (the reference's OriginalCrc,
// a CRC-16 of the file's first 16 KB, polynomial 0x8005, measured on real sets), the size, then the
// modification date. As in the reference, a single candidate is accepted and several need the user's choice, except
// that a top candidate whose size and content both match is accepted too (equal files in several places are one file).
// The automatic search when a set opens (confidentOnly) accepts only such verified matches.
//
// Runs on any thread: findMissingMedia reads the model and checks files; searchMissingMedia only reads the disk.

#include "core/SampleReplace.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sonora::io
{

// The reference's FileRef/OriginalCrc of a file / of a buffer (its first 16 KB).
uint16_t referenceFileCrc(const juce::File& file);
uint16_t referenceCrc(const void* data, size_t bytes);
constexpr size_t kReferenceCrcBytes = 16384;

// What the reference stores to recognise a file later (FileRef/OriginalFileSize, FileRef/OriginalCrc, SampleRef/LastModDate,
// seconds since 1970). All 0 when the file cannot be read. Sonora writes them for samples it places or replaces, so a moved
// file can be found again by either application.
struct FileIdentity
{
    int64_t size = 0;
    int crc = 0;
    int64_t modDate = 0;
};
FileIdentity fileIdentity(const juce::File& file);

struct MediaUse
{
    int track = -1;          // trackAt() index
    std::string trackName;
    std::string owner;       // the clip's name, or the device's name for a Simpler / Sampler zone
    bool device = false;
};

struct MediaCandidate
{
    std::string path;
    int root = -1;           // index into MediaSearchOptions::roots that found it
    int64_t size = 0;
    bool sizeMatches = false, crcMatches = false, dateMatches = false;
    int score() const { return (crcMatches ? 4 : 0) + (sizeMatches ? 2 : 0) + (dateMatches ? 1 : 0); }
};

struct MissingMedia
{
    model::FileRef ref;             // identifies the file (model::sameSampleFile)
    std::string name;               // file name
    std::string expectedPath;       // where the set looks for it
    std::vector<MediaUse> uses;
    std::vector<MediaCandidate> candidates; // after a search, best first
    int chosen = -1;                // the candidate to use (picked automatically or by hand); -1: still missing
    bool searched = false;
};

struct MediaReport
{
    int referenced = 0;             // distinct sample files the set references
    std::vector<MissingMedia> missing;
};

// Every distinct sample file the set references that resolveSamplePath cannot find, in track order.
MediaReport findMissingMedia(const model::Song& song);

struct MediaSearchOptions
{
    std::vector<std::string> roots;   // folders searched with all their sub-folders, in priority order
    bool confidentOnly = false;       // accept only verified matches (automatic search when a set opens)
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(int scannedFiles)> progress; // every few hundred files
    int maxFiles = 3'000'000;
};

// Lists candidates for every entry and picks one where the rules above allow. Entries the user already resolved by hand
// (chosen >= 0 and not searched) keep their choice. Returns how many entries have a choice afterwards.
int searchMissingMedia(std::vector<MissingMedia>& files, const MediaSearchOptions& options);

// The candidate the search accepts on its own, or -1.
int automaticChoice(const MissingMedia& file, bool confidentOnly);

// Ranks one file as a candidate for `missing` (size, date and content checks).
MediaCandidate rateCandidate(const model::FileRef& missing, const juce::File& file, int root = -1);

// The folder a set's project-relative references start from (the set's own folder).
juce::File setFolderOf(const model::Song& song);
// The reference's project folder: the nearest folder holding "Ableton Project Info" at or above the set's folder (or the
// set's folder when there is none). "Search Project" searches it.
juce::File projectFolderOf(const model::Song& song);

// The reference a file found for a missing one gets: absolute, and project-relative when it lies in the set's folder.
model::FileRef foundFileRef(const model::Song& song, const std::string& path);

// One relink per entry with a choice (model::relinkSamples).
std::vector<model::SampleRelink> relinksFor(const model::Song& song, const std::vector<MissingMedia>& files);

} // namespace sonora::io
