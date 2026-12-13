#include "control/ProductionEdits.h"

#include "core/ClipGeometry.h"
#include "core/DeviceCatalog.h"
#include "core/Scales.h"
#include "io/als/AlsTemplates.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

namespace sonora::control
{
namespace
{
using namespace model;
namespace prod = model::production;

struct PartInfo
{
    prod::Role role = prod::Role::None;
    std::array<int, 4> harmony{0, 0, 5, 6};
    int referenceScale = 1;
};

constexpr prod::Role pitchedParts[] = {prod::Role::Bass, prod::Role::Lead, prod::Role::Arpeggio, prod::Role::Atmosphere};

std::optional<PartInfo> savedPart(const Track& track)
{
    if (! track.sourceXml) return {};
    const auto& xml = *track.sourceXml;
    const auto start = xml.find("<SonoraProduction ");
    if (start == std::string::npos) return {};
    const auto end = xml.find('>', start);
    if (end == std::string::npos || end - start > 256) return {};
    const auto tag = juce::XmlDocument::parse(juce::String::fromUTF8(xml.data() + start, static_cast<int>(end - start + 1)));
    if (! tag || ! tag->hasTagName("SonoraProduction") || tag->getIntAttribute("Version") != 1) return {};
    const auto role = tag->getStringAttribute("Role").toStdString();
    for (const auto part : pitchedParts)
        if (role == prod::roleName(part))
        {
            PartInfo info;
            info.role = part;
            info.referenceScale = std::clamp(tag->getIntAttribute("Scale", 1), 0, static_cast<int>(kScales.size()) - 1);
            for (size_t i = 0; i < info.harmony.size(); ++i)
                info.harmony[i] = std::clamp(tag->getIntAttribute("Degree" + juce::String(static_cast<int>(i)), info.harmony[i]), 0, 6);
            return info;
        }
    return {};
}

PartInfo partOf(const Song& song, int index)
{
    if (index < 0 || static_cast<size_t>(index) >= song.tracks.size()) return {};
    const auto& track = song.tracks[static_cast<size_t>(index)];
    if (track.kind != TrackKind::Midi) return {};
    if (const auto info = savedPart(track)) return *info;

    // The first previews wrote known track names but did not stamp their identities.
    constexpr std::string_view legacyTracks[] = {"Kick", "Bass", "Hats", "Clap & Percussion", "Lead", "Arpeggio", "Atmosphere", "Transition FX"};
    constexpr int roleOffsets[] = {1, 4, 5, 6};
    for (size_t i = 0; i < std::size(pitchedParts); ++i)
    {
        const int first = index - roleOffsets[i];
        if (first < 0 || track.name != legacyTracks[static_cast<size_t>(roleOffsets[i])]
            || static_cast<size_t>(first) + std::size(legacyTracks) > song.tracks.size()) continue;
        bool matches = true;
        for (size_t t = 0; t < std::size(legacyTracks); ++t)
        {
            const auto& neighbor = song.tracks[static_cast<size_t>(first) + t];
            matches &= neighbor.kind == TrackKind::Midi && neighbor.name == legacyTracks[t];
        }
        if (! matches) continue;
        PartInfo info;
        info.role = pitchedParts[i];
        for (const auto& style : factoryProductionPresets().styles)
            if (style.root == song.scaleRoot && style.scale == song.scaleName)
            { info.harmony = style.harmony; info.referenceScale = style.scale; break; }
        return info;
    }
    return {};
}

ProductionEdit failure(std::string code, std::string message)
{
    ProductionEdit result;
    result.errorCode = std::move(code);
    result.message = std::move(message);
    return result;
}

std::vector<ClipLocation> pitchedClips(const Track& track, int trackIndex)
{
    std::vector<ClipLocation> clips;
    for (const auto& clip : track.arrangementClips)
        if (clip.kind == Clip::Kind::Midi) clips.push_back(ClipLocation::arrangement(trackIndex, clip.uid));
    for (size_t i = 0; i < track.slots.size(); ++i)
        if (const auto& clip = track.slots[i].clip; clip && clip->kind == Clip::Kind::Midi)
            clips.push_back(ClipLocation::session(trackIndex, clip->uid, static_cast<int>(i)));
    return clips;
}

prod::SectionKind sectionOf(const Clip& clip)
{
    using K = prod::SectionKind;
    const auto name = juce::String::fromUTF8(clip.name.c_str()).toLowerCase();
    if (name.contains("break")) return K::Break;
    if (name.contains("intro")) return K::Intro;
    if (name.contains("outro")) return K::Outro;
    if (name.contains("build") || name.contains("rise")) return K::Build;
    if (name.contains("theme") || name.contains("preview") || name.contains("bridge")) return K::Theme;
    return K::Drop;
}

std::optional<Clip> revoiceClip(const Song& song, const Clip& original, bool arrangement, const VoicePreset& preset,
                               const PartInfo& info)
{
    constexpr double epsilon = 1e-9;
    const auto [first, last] = clipEditorRange(original, arrangement, song.tempo);
    if (! std::isfinite(first) || ! std::isfinite(last) || std::abs(first) > 1000000 || std::abs(last) > 1000000
        || last - first <= epsilon || last - first > 16384) return {};
    const int root = original.inKey ? original.scaleRoot : song.scaleRoot;
    const int scale = original.inKey ? original.scaleName : song.scaleName;
    const auto source = productionPhrase(preset, sectionOf(original), root, scale,
        prod::changeHarmonyScale(info.harmony, info.referenceScale, scale));
    auto clip = original;
    std::erase_if(clip.notes, [first, last](const auto& note) {
        return note.start < last - epsilon && note.start + note.duration > first + epsilon;
    });
    std::set<int> keptNoteIds;
    for (const auto& note : clip.notes)
        if (note.noteId >= 0) keptNoteIds.insert(note.noteId);
    const auto removed = std::erase_if(clip.noteExpressions, [&](const auto& expression) {
        return ! keptNoteIds.contains(expression.noteId);
    });
    clip.noteExpressionsEdited |= removed > 0;
    for (double beat = first; beat < last - epsilon; beat += 16)
        for (const auto& note : source)
        {
            if (beat + note.start >= last - epsilon) continue;
            auto shifted = note;
            shifted.start += beat;
            shifted.duration = std::min(shifted.duration, last - shifted.start);
            clip.notes.push_back(shifted);
        }
    std::stable_sort(clip.notes.begin(), clip.notes.end(), [](const MidiNote& a, const MidiNote& b) {
        return a.start < b.start || (! (b.start < a.start) && a.pitch < b.pitch);
    });
    clip.scaleRoot = root;
    clip.scaleName = scale;
    clip.inKey = true;
    return clip;
}

bool hasInstrumentAutomation(const Track& track, const std::vector<int>& targetIds)
{
    const auto contains = [&](const auto& envelope) {
        return envelope.targetId >= 0 && std::find(targetIds.begin(), targetIds.end(), envelope.targetId) != targetIds.end();
    };
    if (std::any_of(track.automation.begin(), track.automation.end(), contains)) return true;
    for (const auto& clip : track.arrangementClips)
        if (std::any_of(clip.envelopes.begin(), clip.envelopes.end(), contains)) return true;
    for (const auto& slot : track.slots)
        if (slot.clip && std::any_of(slot.clip->envelopes.begin(), slot.clip->envelopes.end(), contains)) return true;
    for (const auto& lane : track.takeLanes)
        for (const auto& clip : lane.clips)
            if (std::any_of(clip.envelopes.begin(), clip.envelopes.end(), contains)) return true;
    return false;
}

} // namespace

void markProductionTrack(Track& track, prod::Role role, const std::array<int, 4>& harmony, int referenceScale)
{
    if (! track.sourceXml || role == prod::Role::None) return;
    auto xml = juce::XmlDocument::parse(juce::String::fromUTF8(track.sourceXml->c_str()));
    if (! xml) return;
    // The source track fragment already round-trips through ALS and the collaboration codec.
    // Keep the marker there so detached imports and duplicated tracks carry the same identity.
    auto* info = xml->createNewChildElement("SonoraProduction");
    info->setAttribute("Version", 1);
    info->setAttribute("Role", juce::String(std::string(prod::roleName(role))));
    info->setAttribute("Scale", referenceScale);
    for (size_t i = 0; i < harmony.size(); ++i)
        info->setAttribute("Degree" + juce::String(static_cast<int>(i)), harmony[i]);
    track.sourceXml = std::make_shared<const std::string>(xml->toString().toStdString());
}

prod::Role productionTrackRole(const Song& song, int trackIndex) { return partOf(song, trackIndex).role; }

int productionVoiceTarget(const Song& song, int selectedTrack, prod::Role role)
{
    if (productionTrackRole(song, selectedTrack) == role) return selectedTrack;
    int found = -1;
    for (size_t i = 0; i < song.tracks.size(); ++i)
        if (productionTrackRole(song, static_cast<int>(i)) == role)
        {
            if (found >= 0) return -1;
            found = static_cast<int>(i);
        }
    return found;
}

ProductionEdit setProductionScale(const Song& song, int root, int scale)
{
    if (root < 0 || root > 11 || scale < 0 || scale >= static_cast<int>(kScales.size()))
        return failure("invalid_request", "Choose a valid production key and scale");
    ProductionEdit result;
    std::vector<EditCommand> edits;
    const auto key = prod::keyName(root, scale);
    const std::string label = "Retune Production Parts to " + key;
    bool found = false;
    for (size_t i = 0; i < song.tracks.size(); ++i)
    {
        if (productionTrackRole(song, static_cast<int>(i)) == prod::Role::None) continue;
        found = true;
        const auto& track = song.tracks[i];
        const auto clipLocations = pitchedClips(track, static_cast<int>(i));
        for (const auto& location : clipLocations)
        {
            const auto* original = findClip(song, location);
            if (original->inKey && original->scaleRoot == root && original->scaleName == scale) continue;
            if (track.frozen) return failure("frozen_track", "Unfreeze the production tracks before retuning their notes");
            if (original->linkGroup >= 0) return failure("linked_clip", "Unlink the production clips before changing their key");
            auto clip = *original;
            const int oldRoot = clip.inKey ? clip.scaleRoot : song.scaleRoot;
            const int oldScale = clip.inKey ? clip.scaleName : song.scaleName;
            for (auto& note : clip.notes) note.pitch = prod::changeScalePitch(note.pitch, oldRoot, oldScale, root, scale);
            clip.scaleRoot = root;
            clip.scaleName = scale;
            clip.inKey = true;
            edits.push_back(modifyClip(song, location, std::move(clip), label));
            ++result.clipsChanged;
        }
    }
    if (! found) return failure("no_production_tracks", "Add a production template to retune its pitched tracks");
    if (auto edit = model::setScale(song, root, scale); edit.apply) edits.push_back(std::move(edit));
    if (! song.inKey)
    {
        EditCommand activateScale;
        activateScale.apply = [](Song& target) { target.inKey = true; };
        activateScale.revert = [](Song& target) { target.inKey = false; };
        edits.push_back(std::move(activateScale));
    }
    if (edits.empty()) return failure("no_change", "Production tracks already use " + key);
    result.message = "Production key set to " + key + " (" + std::to_string(result.clipsChanged) + " clips)";
    result.command = compose(label, std::move(edits));
    return result;
}

ProductionEdit setProductionVoice(const Song& song, const VoicePreset& preset, int trackIndex)
{
    const auto info = partOf(song, trackIndex);
    if (info.role != preset.role) return failure("incompatible_track", "Select the matching production track for this preset");
    const auto& track = song.tracks[static_cast<size_t>(trackIndex)];
    if (track.frozen || track.deactivated) return failure("unavailable_track", "Activate or unfreeze the production track first");
    const auto label = "Set " + std::string(prod::roleName(info.role)) + " Preset to " + std::string(preset.name);
    ProductionEdit result;
    std::vector<EditCommand> edits;
    size_t noteCount = 0;
    for (const auto& location : pitchedClips(track, trackIndex))
    {
        const auto* original = findClip(song, location);
        if (original->notes.empty()) continue;
        if (original->linkGroup >= 0) return failure("linked_clip", "Unlink the production clips before changing their phrases");
        auto clip = revoiceClip(song, *original, location.kind == ClipLocation::Kind::Arrangement, preset, info);
        if (! clip) return failure("invalid_clip", "A production clip has invalid or oversized content markers");
        noteCount += clip->notes.size();
        if (noteCount > 262144) return failure("capacity", "The track exceeds the phrase tool's note limit");
        edits.push_back(modifyClip(song, location, std::move(*clip), label));
        ++result.clipsChanged;
    }
    const bool hasLegacySpace = std::any_of(track.devices.begin(), track.devices.end(), [](const Device& device) {
        return device.type == "AudioEffectGroupDevice" && (device.displayName == "Atmosphere Space" || device.displayName == "Psy Delay & Reverb");
    });
    for (const auto& device : track.devices)
        if (deviceRole(device) == DeviceRole::Instrument && hasInstrumentAutomation(track, deviceTargetIds(device)))
            return failure("automation_conflict", "The existing instrument has automation. Remove its automation before changing the preset.");

    auto device = productionInstrument(preset, ! hasLegacySpace);
    Song ids;
    ids.nextDeviceId = song.nextDeviceId;
    ids.nextPointeeId = song.nextPointeeId;
    allocateDeviceIds(ids, device);
    device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
    auto instrument = insertTrackDevice(song, trackIndex, std::move(device));
    auto applyInstrument = std::move(instrument.apply);
    instrument.apply = [insert = std::move(applyInstrument), nextDevice = ids.nextDeviceId, nextPointee = ids.nextPointeeId](Song& target) {
        target.nextDeviceId = std::max(target.nextDeviceId, nextDevice);
        target.nextPointeeId = std::max(target.nextPointeeId, nextPointee);
        target.pointeeIdsAllocated = true;
        insert(target);
    };
    edits.push_back(std::move(instrument));
    result.trackIds = {track.id};
    result.message = std::string(preset.name) + " applied to " + track.name;
    result.command = compose(label, std::move(edits));
    return result;
}

} // namespace sonora::control
