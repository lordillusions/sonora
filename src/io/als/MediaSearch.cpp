#include "io/als/MediaSearch.h"
#include "io/als/AlsReader.h"

#include <algorithm>
#include <map>
#include <set>

namespace sonora::io
{

uint16_t referenceCrc(const void* data, size_t bytes)
{
    // CRC-16 with polynomial 0x8005, initial value 0, no reflection, no final xor (CRC-16/UMTS).
    const auto* p = static_cast<const uint8_t*>(data);
    uint16_t crc = 0;
    for (size_t i = 0; i < bytes; ++i)
    {
        crc = (uint16_t) (crc ^ (uint16_t) (p[i] << 8));
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) != 0 ? (uint16_t) ((crc << 1) ^ 0x8005) : (uint16_t) (crc << 1);
    }
    return crc;
}

uint16_t referenceFileCrc(const juce::File& file)
{
    juce::FileInputStream in(file);
    if (! in.openedOk()) return 0;
    juce::HeapBlock<char> buffer(kReferenceCrcBytes);
    const auto read = in.read(buffer.getData(), (int) kReferenceCrcBytes);
    return read > 0 ? referenceCrc(buffer.getData(), (size_t) read) : 0;
}

FileIdentity fileIdentity(const juce::File& file)
{
    FileIdentity id;
    if (! file.existsAsFile()) return id;
    id.size = file.getSize();
    id.crc = referenceFileCrc(file);
    id.modDate = file.getLastModificationTime().toMilliseconds() / 1000;
    return id;
}

namespace
{
std::string fileNameOf(const std::string& path)
{
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string lower(const std::string& text) { return juce::String::fromUTF8(text.c_str()).toLowerCase().toStdString(); }

std::string expectedPathOf(const model::Song& song, const model::FileRef& ref)
{
    if (! ref.absolutePath.empty()) return ref.absolutePath;
    const auto folder = ref.sourceDirectory.empty() ? setFolderOf(song) : juce::File(juce::String::fromUTF8(ref.sourceDirectory.c_str()));
    return folder.getChildFile(juce::String::fromUTF8(ref.relativePath.c_str())).getFullPathName().toStdString();
}
} // namespace

juce::File setFolderOf(const model::Song& song)
{
    return juce::File(juce::String::fromUTF8(song.sourcePath.c_str())).getParentDirectory();
}

juce::File projectFolderOf(const model::Song& song)
{
    const auto folder = setFolderOf(song);
    for (auto dir = folder; dir.exists() && dir != dir.getParentDirectory(); dir = dir.getParentDirectory())
        if (dir.getChildFile("Ableton Project Info").isDirectory()) return dir;
    return folder;
}

MediaReport findMissingMedia(const model::Song& song)
{
    MediaReport report;
    std::vector<model::FileRef> seen;
    std::map<std::string, bool> exists; // resolved once per distinct reference
    for (int index = 0; index < model::sampleTrackCount(song); ++index)
    {
        const auto* track = model::trackAt(song, index);
        if (track == nullptr) continue;
        auto note = [&](const model::FileRef& ref, const std::string& owner, bool device) {
            if (ref.absolutePath.empty() && ref.relativePath.empty()) return;
            auto known = std::find_if(seen.begin(), seen.end(), [&](const model::FileRef& r) { return model::sameSampleFile(r, ref); });
            if (known == seen.end())
            {
                seen.push_back(ref);
                ++report.referenced;
            }
            const auto key = ref.absolutePath + '\n' + ref.relativePath + '\n' + ref.sourceDirectory;
            auto found = exists.find(key);
            if (found == exists.end()) found = exists.emplace(key, ! resolveSamplePath(song, ref).empty()).first;
            if (found->second) return;
            auto entry = std::find_if(report.missing.begin(), report.missing.end(),
                                      [&](const MissingMedia& m) { return model::sameSampleFile(m.ref, ref); });
            if (entry == report.missing.end())
            {
                MissingMedia m;
                m.ref = ref;
                m.name = fileNameOf(ref.absolutePath.empty() ? ref.relativePath : ref.absolutePath);
                m.expectedPath = expectedPathOf(song, ref);
                report.missing.push_back(std::move(m));
                entry = report.missing.end() - 1;
            }
            entry->uses.push_back({index, track->name, owner, device});
        };
        auto clip = [&](const model::Clip& c) { if (c.kind == model::Clip::Kind::Audio) note(c.sample, c.name, false); };
        for (const auto& c : track->arrangementClips) clip(c);
        for (const auto& slot : track->slots)
            if (slot.clip) clip(*slot.clip);
        for (const auto& lane : track->takeLanes)
            for (const auto& c : lane.clips) clip(c);
        std::function<void(const std::vector<model::Device>&)> devices = [&](const std::vector<model::Device>& list) {
            for (const auto& device : list)
            {
                for (const auto& part : device.sampleParts) note(part.sample, device.displayName, true);
                for (const auto& chain : device.chains) devices(chain.devices);
            }
        };
        devices(track->devices);
    }
    return report;
}

MediaCandidate rateCandidate(const model::FileRef& missing, const juce::File& file, int root)
{
    MediaCandidate c;
    c.path = file.getFullPathName().toStdString();
    c.root = root;
    c.size = file.getSize();
    c.sizeMatches = missing.originalFileSize > 0 && c.size == missing.originalFileSize;
    c.dateMatches = missing.lastModDate > 0 && file.getLastModificationTime().toMilliseconds() / 1000 == missing.lastModDate;
    // The content check needs a read: only worth it when the size agrees (or is unknown).
    if (missing.originalCrc != 0 && (c.sizeMatches || missing.originalFileSize <= 0))
        c.crcMatches = referenceFileCrc(file) == (uint16_t) missing.originalCrc;
    return c;
}

int automaticChoice(const MissingMedia& file, bool confidentOnly)
{
    const auto& list = file.candidates;
    if (list.empty()) return -1;
    const auto& ref = file.ref;
    const auto& top = list.front();
    const bool verified = (ref.originalFileSize <= 0 || top.sizeMatches) && (ref.originalCrc == 0 || top.crcMatches)
                          && (ref.originalFileSize > 0 || ref.originalCrc != 0);
    if (list.size() == 1) return ! confidentOnly || verified ? 0 : -1; // the reference accepts a single candidate
    // Several: only a verified best one (equal files in several folders are the same media; the first root wins).
    if (verified && top.sizeMatches && (ref.originalCrc == 0 ? list[1].score() < top.score() : true)) return 0;
    return -1;
}

int searchMissingMedia(std::vector<MissingMedia>& files, const MediaSearchOptions& options)
{
    std::map<std::string, std::vector<size_t>> wanted; // lower-case name -> entries
    for (size_t i = 0; i < files.size(); ++i)
        if (! (files[i].chosen >= 0 && ! files[i].searched) && ! files[i].name.empty()) wanted[lower(files[i].name)].push_back(i);
    std::vector<std::vector<std::pair<juce::File, int>>> found(files.size());
    std::set<juce::String> seenPaths;
    // Folders inside an earlier root are already covered by it.
    std::vector<juce::File> roots;
    for (const auto& root : options.roots)
    {
        const juce::File dir(juce::String::fromUTF8(root.c_str()));
        roots.push_back(dir);
    }
    int scanned = 0;
    for (size_t r = 0; r < roots.size() && ! wanted.empty(); ++r)
    {
        const auto& dir = roots[r];
        if (! dir.isDirectory()) continue;
        bool covered = false;
        for (size_t q = 0; q < r; ++q) covered |= roots[q].isDirectory() && (dir == roots[q] || dir.isAChildOf(roots[q]));
        if (covered) continue;
        for (const auto& entry : juce::RangedDirectoryIterator(dir, true, "*", juce::File::findFiles))
        {
            if (options.cancel && options.cancel->load()) return 0;
            if (++scanned % 500 == 0 && options.progress) options.progress(scanned);
            if (scanned > options.maxFiles) break;
            const auto& file = entry.getFile();
            const auto it = wanted.find(file.getFileName().toLowerCase().toStdString());
            if (it == wanted.end()) continue;
            if (! seenPaths.insert(file.getFullPathName()).second) continue;
            for (auto index : it->second) found[index].emplace_back(file, (int) r);
        }
    }
    if (options.progress) options.progress(scanned);
    int resolved = 0;
    for (size_t i = 0; i < files.size(); ++i)
    {
        auto& file = files[i];
        const bool keepManual = file.chosen >= 0 && ! file.searched;
        if (! keepManual)
        {
            file.candidates.clear();
            for (const auto& [candidate, root] : found[i]) file.candidates.push_back(rateCandidate(file.ref, candidate, root));
            std::stable_sort(file.candidates.begin(), file.candidates.end(), [](const MediaCandidate& a, const MediaCandidate& b) {
                if (a.score() != b.score()) return a.score() > b.score();
                return a.root < b.root;
            });
            file.searched = true;
            file.chosen = automaticChoice(file, options.confidentOnly);
        }
        if (file.chosen >= 0) ++resolved;
    }
    return resolved;
}

model::FileRef foundFileRef(const model::Song& song, const std::string& path)
{
    model::FileRef ref;
    const juce::File file(juce::String::fromUTF8(path.c_str()));
    ref.absolutePath = file.getFullPathName().toStdString();
    const auto folder = setFolderOf(song);
    if (! song.sourcePath.empty() && file.isAChildOf(folder))
    {
        ref.relativePath = file.getRelativePathFrom(folder).replaceCharacter('\\', '/').toStdString();
        ref.relativePathType = 3;
        ref.sourceDirectory = folder.getFullPathName().toStdString();
    }
    return ref;
}

std::vector<model::SampleRelink> relinksFor(const model::Song& song, const std::vector<MissingMedia>& files)
{
    std::vector<model::SampleRelink> result;
    for (const auto& file : files)
        if (file.chosen >= 0 && (size_t) file.chosen < file.candidates.size())
            result.push_back({file.ref, foundFileRef(song, file.candidates[(size_t) file.chosen].path)});
    return result;
}

} // namespace sonora::io
