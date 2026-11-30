// LIB-6: File Manager > Missing Media Files. When a set opens, the sample files it references but cannot find are listed;
// the status bar shows the reference's "Media files are missing" alert, which opens the view. The automatic search
// (io/MediaSearch: name, then size / content / date) runs on its own thread over the project, the search folder and the
// library; found files are relinked in one undo step ("Locate Missing Media", core/SampleReplace relinkSamples) and saved
// like any edit. With Search on Open, the same search runs right after the set opens and accepts verified files only.
#include "app/AppController.h"
#include "engine/AudioFileFormats.h"
#include "platform/ReferenceLibrary.h"
#include "util/Log.h"

namespace sonora::app
{

namespace
{
std::string useText(const io::MediaUse& use)
{
    const auto owner = use.owner.empty() ? std::string(use.device ? "a sampler" : "a clip") : use.owner;
    return (use.trackName.empty() ? std::string("Track") : use.trackName) + " > " + owner;
}

ui::UiContext::MissingMediaView::Row rowFor(const io::MissingMedia& entry)
{
    ui::UiContext::MissingMediaView::Row row;
    row.name = entry.name;
    row.expectedPath = entry.expectedPath;
    for (const auto& candidate : entry.candidates)
        row.candidates.push_back({candidate.path, candidate.sizeMatches, candidate.crcMatches, candidate.dateMatches});
    for (const auto& use : entry.uses) row.uses.push_back(useText(use));
    return row;
}

bool referencedBy(const model::Song& song, const model::FileRef& ref)
{
    bool found = false;
    for (int index = 0; index < model::sampleTrackCount(song) && ! found; ++index)
        if (const auto* track = model::trackAt(song, index))
            model::forEachSampleRef(*track, [&](const model::FileRef& r, bool) { found |= model::sameSampleFile(r, ref); });
    return found;
}
} // namespace

void AppController::setUpMissingMedia()
{
    auto& p = settings();
    auto& v = ui_.missingMedia;
    v.searchFolder = p.getValue("missingMediaFolder").toStdString();
    v.searchFolderOn = p.getBoolValue("missingMediaFolderOn", ! v.searchFolder.empty());
    v.searchProjectOn = p.getBoolValue("missingMediaProjectOn", true);
    v.searchLibraryOn = p.getBoolValue("missingMediaLibraryOn", true);
    v.searchOnOpen = p.getBoolValue("missingMediaOnOpen", true);
    ui_.missingMediaOptionsChanged = [this] { saveMissingMediaOptions(); };
    ui_.missingMediaSearch = [this] {
        if (ui_.missingMedia.searching) { if (missingSearchCancel_) missingSearchCancel_->store(true); return; }
        startMissingMediaSearch(false);
    };
    ui_.missingMediaChoose = [this](int row, int candidate) {
        const auto* shown = row >= 0 && (size_t) row < ui_.missingMedia.rows.size() ? &ui_.missingMedia.rows[(size_t) row] : nullptr;
        if (shown == nullptr || candidate < 0 || (size_t) candidate >= shown->candidates.size()) return;
        const auto path = shown->candidates[(size_t) candidate].path;
        useMissingMediaFile(row, path);
    };
    ui_.missingMediaUseFile = [this](int row, const std::string& path) { useMissingMediaFile(row, path); };
    ui_.missingMediaLocate = [this](int row) {
        if (row < 0 || (size_t) row >= ui_.missingMedia.rows.size()) return;
        const auto& shown = ui_.missingMedia.rows[(size_t) row];
        // Start where the file was expected (or the search folder), so a renamed parent folder is one step away.
        auto start = juce::File(juce::String::fromUTF8(shown.expectedPath.c_str())).getParentDirectory();
        while (! start.isDirectory() && start != start.getParentDirectory()) start = start.getParentDirectory();
        if (! ui_.missingMedia.searchFolder.empty() && ! start.isDirectory())
            start = juce::File(juce::String::fromUTF8(ui_.missingMedia.searchFolder.c_str()));
        const auto title = juce::String("Locate ") + juce::String::fromUTF8(shown.name.c_str());
        missingChooser_ = std::make_unique<juce::FileChooser>(title, start, engine::audioFileWildcard());
        const int generation = documentGeneration_;
        const auto alive = std::weak_ptr<bool>(alive_);
        missingChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                     [this, alive, generation, row](const juce::FileChooser& chooser) {
                                         if (alive.expired() || generation != documentGeneration_) return;
                                         const auto file = chooser.getResult();
                                         if (file.existsAsFile()) useMissingMediaFile(row, file.getFullPathName().toStdString());
                                     });
    };
    ui_.missingMediaSetFolder = [this] {
        const auto current = juce::File(juce::String::fromUTF8(ui_.missingMedia.searchFolder.c_str()));
        missingChooser_ = std::make_unique<juce::FileChooser>(
            "Choose a folder to search for missing files",
            current.isDirectory() ? current : juce::File::getSpecialLocation(juce::File::userMusicDirectory));
        const auto alive = std::weak_ptr<bool>(alive_);
        missingChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                     [this, alive](const juce::FileChooser& chooser) {
                                         if (alive.expired()) return;
                                         const auto folder = chooser.getResult();
                                         if (! folder.isDirectory()) return;
                                         ui_.missingMedia.searchFolder = folder.getFullPathName().toStdString();
                                         ui_.missingMedia.searchFolderOn = true;
                                         saveMissingMediaOptions();
                                         if (ui_.requestRepaint) ui_.requestRepaint();
                                     });
    };
}

void AppController::saveMissingMediaOptions()
{
    const auto& v = ui_.missingMedia;
    auto& p = settings();
    p.setValue("missingMediaFolder", juce::String::fromUTF8(v.searchFolder.c_str()));
    p.setValue("missingMediaFolderOn", v.searchFolderOn);
    p.setValue("missingMediaProjectOn", v.searchProjectOn);
    p.setValue("missingMediaLibraryOn", v.searchLibraryOn);
    p.setValue("missingMediaOnOpen", v.searchOnOpen);
    p.saveIfNeeded();
}

void AppController::missingMediaSongInstalled()
{
    if (missingSearchCancel_) missingSearchCancel_->store(true);
    missingSearchCancel_.reset();
    ui_.missingMedia.searching = false;
    ui_.missingMedia.result.clear();
    missingEntries_.clear();
    resolvedMedia_.clear();
    refreshMissingMedia();
    if (! ui_.missingMedia.rows.empty())
        logf("missing media: %d of %d referenced files are missing", ui_.missingMedia.missing, ui_.missingMedia.referenced);
    if (ui_.missingMedia.missing > 0 && ui_.missingMedia.searchOnOpen) startMissingMediaSearch(true);
}

void AppController::refreshMissingMedia()
{
    auto& v = ui_.missingMedia;
    if (! song_ || (collabGuest() && inCollabSession())) // a guest's samples come from the host
    {
        missingEntries_.clear();
        resolvedMedia_.clear();
        v.rows.clear();
        v.missing = v.referenced = 0;
        return;
    }
    auto report = io::findMissingMedia(*song_);
    for (auto& entry : report.missing) // keep what the last search learned about each file
        for (const auto& old : missingEntries_)
            if (model::sameSampleFile(old.ref, entry.ref))
            {
                entry.candidates = old.candidates;
                entry.searched = old.searched;
            }
    missingEntries_ = std::move(report.missing);
    // Rows found earlier stay listed while the set still uses the file they were relinked to (an undo takes them back).
    std::erase_if(resolvedMedia_, [&](const ResolvedMedia& r) { return ! referencedBy(*song_, r.ref); });
    v.referenced = report.referenced;
    v.missing = (int) missingEntries_.size();
    v.rows.clear();
    for (const auto& entry : missingEntries_) v.rows.push_back(rowFor(entry));
    for (const auto& resolved : resolvedMedia_) v.rows.push_back(resolved.row);
    if (ui_.requestRepaint) ui_.requestRepaint();
}

std::vector<std::pair<std::string, std::string>> AppController::missingMediaRoots() const
{
    std::vector<std::pair<std::string, std::string>> roots; // path, location label
    const auto& v = ui_.missingMedia;
    auto add = [&](const juce::File& folder, const char* label) {
        if (folder.isDirectory()) roots.emplace_back(folder.getFullPathName().toStdString(), label);
    };
    if (v.searchProjectOn && song_ && ! song_->sourcePath.empty() && ! isUntitled()) add(io::projectFolderOf(*song_), "Project");
    if (v.searchFolderOn && ! v.searchFolder.empty()) add(juce::File(juce::String::fromUTF8(v.searchFolder.c_str())), "Search Folder");
    if (v.searchLibraryOn)
    {
        if (! ui_.userLibraryPath.empty()) add(juce::File(juce::String::fromUTF8(ui_.userLibraryPath.c_str())), "Library");
        add(platform::referenceUserLibrary(), "Library");
        for (const auto& folder : platform::referencePackFolders()) add(folder, "Library");
        if (! ui_.packsPath.empty()) add(juce::File(juce::String::fromUTF8(ui_.packsPath.c_str())), "Library");
        if (! ui_.samplePacksRoot.empty()) add(juce::File(juce::String::fromUTF8(ui_.samplePacksRoot.c_str())), "Library");
    }
    return roots;
}

void AppController::startMissingMediaSearch(bool onOpen)
{
    auto& v = ui_.missingMedia;
    if (! song_ || v.searching || missingEntries_.empty()) return;
    const auto roots = missingMediaRoots();
    if (roots.empty())
    {
        if (! onOpen) v.result = "Nothing to search: turn on a folder, the project or the library.";
        if (ui_.requestRepaint) ui_.requestRepaint();
        return;
    }
    v.searching = true;
    v.scanned = 0;
    v.result.clear();
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    missingSearchCancel_ = cancel;
    auto pending = missingEntries_;
    for (auto& entry : pending) entry.chosen = -1, entry.searched = false;
    const int generation = documentGeneration_;
    const auto alive = std::weak_ptr<bool>(alive_);
    missingSearchPool_.addJob([this, alive, generation, cancel, entries = std::move(pending), roots, onOpen]() mutable {
        io::MediaSearchOptions options;
        for (const auto& root : roots) options.roots.push_back(root.first);
        options.confidentOnly = onOpen;
        options.cancel = cancel.get();
        options.progress = [this, alive, cancel](int scanned) {
            juce::MessageManager::callAsync([this, alive, cancel, scanned] {
                if (alive.expired() || cancel != missingSearchCancel_) return;
                ui_.missingMedia.scanned = scanned;
            });
        };
        const auto started = juce::Time::getMillisecondCounterHiRes();
        io::searchMissingMedia(entries, options);
        const auto ms = juce::Time::getMillisecondCounterHiRes() - started;
        juce::MessageManager::callAsync([this, alive, generation, cancel, searched = std::move(entries), roots, onOpen, ms]() mutable {
            if (alive.expired() || cancel != missingSearchCancel_) return; // another set, or a newer search
            missingSearchCancel_.reset();
            auto& view = ui_.missingMedia;
            view.searching = false;
            if (generation != documentGeneration_ || ! song_) return;
            if (cancel->load()) { view.result = "Search stopped."; refreshMissingMedia(); return; }
            finishMissingMediaSearch(std::move(searched), roots, onOpen, ms);
        });
    });
    if (ui_.requestRepaint) ui_.requestRepaint();
}

void AppController::finishMissingMediaSearch(std::vector<io::MissingMedia> entries,
                                             const std::vector<std::pair<std::string, std::string>>& roots, bool onOpen, double ms)
{
    auto& view = ui_.missingMedia;
    // Candidates for every file the search looked at, even the ones it could not decide on.
    for (const auto& searched : entries)
        for (auto& entry : missingEntries_)
            if (model::sameSampleFile(entry.ref, searched.ref))
            {
                entry.candidates = searched.candidates;
                entry.searched = true;
            }
    const int total = (int) entries.size();
    std::vector<ResolvedMedia> found;
    std::vector<model::SampleRelink> relinks;
    for (const auto& entry : entries)
    {
        if (entry.chosen < 0 || (size_t) entry.chosen >= entry.candidates.size()) continue;
        const auto& candidate = entry.candidates[(size_t) entry.chosen];
        const auto ref = io::foundFileRef(*song_, candidate.path);
        relinks.push_back({entry.ref, ref});
        ResolvedMedia resolved{ref, rowFor(entry), entry.ref};
        resolved.row.resolved = true;
        resolved.row.foundPath = candidate.path;
        resolved.row.location = candidate.root >= 0 && (size_t) candidate.root < roots.size() ? roots[(size_t) candidate.root].second : "Found";
        found.push_back(std::move(resolved));
    }
    const bool busy = exporting_ || editingDevices_ || syncingModel_ || ui_.recording || ui_.recordingRequested;
    int applied = 0;
    if (! relinks.empty() && ! busy)
    {
        int references = 0;
        auto command = model::relinkSamples(*song_, relinks, &references);
        if (command.apply && applyEdit(std::move(command)).ok)
        {
            applied = (int) relinks.size();
            for (auto& resolved : found) resolvedMedia_.push_back(std::move(resolved));
        }
    }
    int undecided = 0;
    for (const auto& entry : entries) undecided += entry.chosen < 0 && entry.candidates.size() > 1 ? 1 : 0;
    std::string result = "Found " + std::to_string(applied) + " of " + std::to_string(total) + (total == 1 ? " file" : " files");
    if (undecided > 0) result += ", " + std::to_string(undecided) + " with several candidates to choose from";
    view.result = result + ".";
    refreshMissingMedia();
    logf("missing media: %s search %s in %d ms", onOpen ? "automatic" : "manual", view.result.c_str(), (int) ms);
    if (applied > 0)
        ui_.statusText = "Located " + std::to_string(applied) + (applied == 1 ? " missing file" : " missing files")
                         + (view.missing > 0 ? " (" + std::to_string(view.missing) + " still missing)" : "");
    else if (! onOpen && busy && ! relinks.empty()) ui_.statusText = "Stop recording or rendering, then search again";
    if (ui_.requestRepaint) ui_.requestRepaint();
}

void AppController::useMissingMediaFile(int row, const std::string& path)
{
    if (! song_ || row < 0 || (size_t) row >= ui_.missingMedia.rows.size()) return;
    if (exporting_ || editingDevices_ || syncingModel_ || ui_.recording || ui_.recordingRequested) return;
    const juce::File file(juce::String::fromUTF8(path.c_str()));
    if (! file.existsAsFile() || ! engine::isAudioFile(file))
    {
        ui_.statusText = "Cannot use " + file.getFileName().toStdString() + " as a sample";
        return;
    }
    const bool wasMissing = (size_t) row < missingEntries_.size();
    const size_t resolvedIndex = (size_t) row - missingEntries_.size();
    if (! wasMissing && resolvedIndex >= resolvedMedia_.size()) return;
    const auto from = wasMissing ? missingEntries_[(size_t) row].ref : resolvedMedia_[resolvedIndex].ref;
    const auto ref = io::foundFileRef(*song_, path);
    auto command = model::relinkSamples(*song_, {{from, ref}});
    if (! command.apply) return; // already that file
    // The candidates the row listed, plus this file when it is a new one (chosen by hand or dropped on the row).
    auto shown = ui_.missingMedia.rows[(size_t) row];
    const bool listed = std::any_of(shown.candidates.begin(), shown.candidates.end(), [&](const auto& c) { return c.path == path; });
    if (! listed)
    {
        const auto rated = io::rateCandidate(wasMissing ? from : resolvedMedia_[resolvedIndex].original, file);
        shown.candidates.push_back({path, rated.sizeMatches, rated.crcMatches, rated.dateMatches});
    }
    if (! applyEdit(std::move(command)).ok) return;
    shown.resolved = true;
    shown.foundPath = path;
    shown.location = listed && ! shown.location.empty() && shown.location != "Missing" ? shown.location : "Chosen";
    if (wasMissing) resolvedMedia_.push_back({ref, shown, from});
    else resolvedMedia_[resolvedIndex] = {ref, shown, resolvedMedia_[resolvedIndex].original};
    ui_.statusText = "Using " + file.getFileName().toStdString() + " for " + shown.name;
    refreshMissingMedia();
}

} // namespace sonora::app
