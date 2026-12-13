#include "control/ProductionEdits.h"

#include "core/ClipGeometry.h"
#include "core/Harmony.h"
#include "core/PatternRandom.h"
#include "core/TimeUtils.h"
#include "devices/DeviceFactory.h"
#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsTemplates.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <set>

namespace sonora::control
{
namespace
{
using namespace model;
namespace prod = model::production;
using K = prod::SectionKind;
enum class Part { Kick, Bass, Hats, Percussion, Lead, Arp, Atmosphere, FX, Count };
enum class Sound { Kick, ClosedHat, OpenHat, Clap, Percussion, Count };
struct Source { const char* name; double seconds; };
constexpr Source sources[] = {{"Psy Kick", 0.115}, {"Closed Hat", 0.075}, {"Open Hat", 0.23}, {"Clap", 0.15}, {"Percussion", 0.13}};
constexpr double sampleRate = 48000;
constexpr double starterMixGain = 0.5; // leave headroom when the groove, hook and FX play together
constexpr int kickPitch = 60, closedHat = 42, openHat = 46, clap = 39, perc = 50;
constexpr double epsilon = 1e-9;

struct Channel { const char* name; int color; double gain, pan; };
constexpr Channel channels[] = {
    {"Kick", 1, 0.88, 0}, {"Bass", 13, 0.85, 0}, {"Hats", 17, 0.39, 0.06}, {"Clap & Percussion", 20, 0.43, -0.05},
    {"Lead", 21, 0.43, 0}, {"Arpeggio", 22, 0.34, -0.12}, {"Atmosphere", 31, 0.30, 0.07}, {"Transition FX", 8, 0.24, 0}
};
static_assert(std::size(channels) == static_cast<size_t>(Part::Count));
static_assert(std::size(sources) == static_cast<size_t>(Sound::Count));

ProductionEdit failed(std::string code, std::string message)
{
    ProductionEdit result;
    result.errorCode = std::move(code);
    result.message = std::move(message);
    return result;
}

bool fourFour(const Song& song)
{
    if (song.timeSigNumerator != 4 || song.timeSigDenominator != 4) return false;
    const int target = song.main.mixer.timeSignatureTargetId;
    return std::none_of(song.main.automation.begin(), song.main.automation.end(), [target](const auto& envelope) {
        return target >= 0 && envelope.targetId == target &&
               std::any_of(envelope.points.begin(), envelope.points.end(), [](const auto& point) {
                   return std::abs(point.value - encodeTimeSignature(4, 4)) > epsilon;
               });
    });
}

bool arrangementSpan(double start, double length)
{
    return std::isfinite(start) && start >= 0 && start + length <= 1000000.0
        && std::abs(start - std::round(start / 4.0) * 4.0) < epsilon;
}

void notesAt(std::vector<MidiNote>& notes, double time, double length, int pitch, float velocity)
{
    MidiNote note;
    note.start = time;
    note.duration = length;
    note.pitch = pitch;
    note.velocity = velocity;
    notes.push_back(note);
}

Clip midiClip(const std::shared_ptr<const std::string>& xml, std::string name, int color, double start,
              double length, double contentLength, bool loop, int root, int scale, std::vector<MidiNote> notes, bool pitched = true)
{
    Clip clip;
    clip.uid = allocateClipUid();
    clip.kind = Clip::Kind::Midi;
    clip.sourceXml = xml;
    clip.name = std::move(name);
    clip.colorIndex = color;
    clip.time = clip.currentStart = start;
    clip.currentEnd = start + length;
    clip.loop = {0.0, contentLength, 0.0, loop};
    clip.resetSourceMarkers = true;
    clip.scaleRoot = root;
    clip.scaleName = scale;
    clip.inKey = pitched;
    std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    assignNoteKeys(notes);
    clip.notes = std::move(notes);
    return clip;
}

// Original, deterministic one-shots. The sampled kick leaves room for a close sixteenth-note bass.
float samplePoint(Sound sound, int frame, int count, double white, double high)
{
    const double t = frame / sampleRate;
    const double fade = std::min(1.0, (count - frame - 1) / (0.004 * sampleRate));
    const auto sine = [](double phase) { return std::sin(2.0 * std::numbers::pi * phase); };
    double value = 0;
    switch (sound)
    {
        case Sound::Kick:
            value = 0.92 * sine(53.0 * t + 2.75 * (1.0 - std::exp(-t / 0.009))) * std::exp(-t / 0.041)
                  + 0.14 * high * std::exp(-t / 0.0018);
            break;
        case Sound::ClosedHat:
        case Sound::OpenHat:
            value = (0.52 * high + 0.10 * sine(7317.0 * t) + 0.08 * sine(9631.0 * t))
                  * std::exp(-t / (sound == Sound::ClosedHat ? 0.012 : 0.051));
            break;
        case Sound::Clap:
            value = (white * 0.3 + high * 0.32) * (0.56 * std::exp(-t / 0.039)
                  + 0.52 * std::exp(-std::abs(t - 0.009) / 0.003)
                  + 0.58 * std::exp(-std::abs(t - 0.019) / 0.003));
            break;
        case Sound::Percussion:
            value = 0.55 * sine(169.0 * t + 0.45 * (1.0 - std::exp(-t / 0.014))) * std::exp(-t / 0.027)
                  + 0.22 * high * std::exp(-t / 0.009);
            break;
        case Sound::Count: break;
    }
    return static_cast<float>(std::clamp(value * fade * std::min(1.0, frame / 8.0), -0.98, 0.98));
}

bool writeSound(Sound sound, const juce::File& file, int frames)
{
    juce::TemporaryFile temp(file);
    std::unique_ptr<juce::OutputStream> stream = temp.getFile().createOutputStream();
    if (! stream) return false;
    auto writer = juce::WavAudioFormat{}.createWriterFor(stream, juce::AudioFormatWriterOptions{}
        .withSampleRate(sampleRate).withNumChannels(1).withBitsPerSample(24));
    if (! writer) return false;
    juce::AudioBuffer<float> audio(1, frames);
    auto* samples = audio.getWritePointer(0);
    double low = 0;
    for (int frame = 0; frame < frames; ++frame)
    {
        const double white = PatternRandom::bipolar(403, static_cast<uint32_t>(sound), static_cast<uint32_t>(frame), 1);
        low += 0.43 * (white - low);
        samples[frame] = samplePoint(sound, frame, frames, white, white - low);
    }
    const bool written = writer->writeFromAudioSampleBuffer(audio, 0, frames);
    writer.reset();
    return written && temp.overwriteTargetFileWithTemporary();
}

using Samples = std::array<SamplePart, std::size(sources)>;

bool prepareSounds(const Song& song, const juce::File& folder, Samples& samples)
{
    if (! folder.createDirectory()) return false;
    const juce::File project = juce::File(juce::String::fromUTF8(song.sourcePath.c_str())).getParentDirectory();
    juce::WavAudioFormat format;
    for (size_t i = 0; i < samples.size(); ++i)
    {
        const auto& source = sources[i];
        const auto file = folder.getChildFile(juce::String(source.name) + ".wav");
        const int frames = static_cast<int>(std::round(source.seconds * sampleRate));
        auto input = file.createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader;
        if (input) reader.reset(format.createReaderFor(input.release(), true));
        const bool valid = reader && reader->lengthInSamples == frames && std::abs(reader->sampleRate - sampleRate) < epsilon;
        reader.reset();
        if (! valid && ! writeSound(static_cast<Sound>(i), file, frames)) return false;
        auto& part = samples[i];
        part.name = source.name;
        part.sampleRate = sampleRate;
        part.sampleEnd = part.lengthSamples = frames;
        part.sample.absolutePath = file.getFullPathName().toStdString();
        if (file.isAChildOf(project))
        {
            part.sample.relativePath = file.getRelativePathFrom(project).toStdString();
            part.sample.relativePathType = 3;
            part.sample.sourceDirectory = project.getFullPathName().toStdString();
        }
    }
    return true;
}

void set(Device& device, std::string_view path, double value)
{
    if (auto plain = device.plain.find(std::string(path)); plain != device.plain.end()) plain->second = value;
    else
        for (auto& parameter : device.parameters)
            if (parameter.path == path) { parameter.value = value; return; }
}

Device simpler(const SamplePart& part)
{
    auto device = devices::nativeDeviceModel("OriginalSimpler");
    device.plain["Globals/PlaybackMode"] = 1;
    set(device, "VolumeAndPan/Volume", -5);
    set(device, "Filter/IsOn", 0);
    device.sampleParts = {part};
    device.samplePartsEdited = true;
    return device;
}

Device drumRack(std::string name, const Samples& samples, bool hats)
{
    auto rack = devices::nativeDeviceModel("DrumGroupDevice");
    rack.displayName = std::move(name);
    rack.chainsEdited = true;
    auto pad = [&](Sound sound, int pitch, double gain, int choke) {
        const auto& part = samples[static_cast<size_t>(sound)];
        Device::Chain chain;
        chain.name = part.name;
        chain.receivingNote = pitch;
        chain.sendingNote = 60;
        chain.chokeGroup = choke;
        chain.volume = gain;
        chain.devices.push_back(simpler(part));
        rack.chains.push_back(std::move(chain));
    };
    if (hats)
    {
        pad(Sound::ClosedHat, closedHat, 0.73, 1);
        pad(Sound::OpenHat, openHat, 0.68, 1);
    }
    else
    {
        pad(Sound::Clap, clap, 0.78, 0);
        pad(Sound::Percussion, perc, 0.64, 0);
    }
    return rack;
}

Device bassSynth()
{
    auto device = devices::nativeDeviceModel("Operator");
    set(device, "Operator.0/WaveForm", 8);
    set(device, "Operator.0/Envelope/AttackTime", 0.3);
    set(device, "Operator.0/Envelope/DecayTime", 62);
    set(device, "Operator.0/Envelope/SustainLevel", 0.64);
    set(device, "Operator.0/Envelope/ReleaseTime", 9);
    set(device, "Filter/Frequency", 158);
    set(device, "Filter/Resonance", 0.20);
    set(device, "Filter/FrequencyKeyScale", 34);
    set(device, "Filter/EnvelopeAmount", 22);
    set(device, "Globals/Volume", 0.48);
    set(device, "Globals/NumVoices", 0);
    return device;
}

prod::Role pitchedRole(Part part)
{
    switch (part)
    {
        case Part::Bass: return prod::Role::Bass;
        case Part::Lead: return prod::Role::Lead;
        case Part::Arp: return prod::Role::Arpeggio;
        case Part::Atmosphere: return prod::Role::Atmosphere;
        case Part::Kick: case Part::Hats: case Part::Percussion: case Part::FX: case Part::Count: return prod::Role::None;
    }
    return prod::Role::None;
}

std::vector<Device> devicesFor(Part part, const Samples& samples, int kickId, prod::Family family)
{
    switch (part)
    {
        case Part::Kick: return {simpler(samples[static_cast<size_t>(Sound::Kick)])};
        case Part::Bass:
        {
            auto comp = devices::nativeDeviceModel("Compressor2");
            set(comp, "Threshold", 0.12);
            set(comp, "Ratio", 3);
            set(comp, "Attack", 0.5);
            set(comp, "Release", 43);
            comp.sidechain = {true, kickId, Sidechain::Tap::PostFx, 1.0, 1.0, true};
            return {bassSynth(), std::move(comp)};
        }
        case Part::Hats: return {drumRack("Psy Hats", samples, true)};
        case Part::Percussion: return {drumRack("Psy Clap & Percussion", samples, false)};
        case Part::Lead:
        case Part::Arp:
        case Part::Atmosphere: return {productionInstrument(defaultProductionVoice(pitchedRole(part), family))};
        case Part::FX:
        {
            auto riser = devices::nativeDeviceModel("SonoraSweep");
            set(riser, "Length", 4);
            set(riser, "Reverse", 0);
            set(riser, "Tail", 0.15);
            set(riser, "Output", -14);
            return {std::move(riser)};
        }
        case Part::Count: return {};
    }
    return {};
}

bool plays(Part part, K section)
{
    switch (part)
    {
        case Part::Kick: return section != K::Break && section != K::Build;
        case Part::Bass: return section == K::Groove || section == K::Theme || section == K::Drop || section == K::Climax || section == K::Outro;
        case Part::Hats: return section != K::Break && section != K::Build;
        case Part::Percussion: return section != K::Break && section != K::Intro;
        case Part::Lead: return section == K::Theme || section == K::Break || section == K::Drop || section == K::Climax;
        case Part::Arp: return section == K::Theme || section == K::Build || section == K::Drop || section == K::Climax;
        case Part::Atmosphere: return section == K::Intro || section == K::Theme || section == K::Break || section == K::Build || section == K::Climax;
        case Part::FX: return section == K::Build;
        case Part::Count: return false;
    }
    return false;
}

std::string_view grooveFor(const prod::Style& style, K section)
{
    return section == K::Climax ? style.peakGroove : style.groove;
}

std::vector<MidiNote> phrase(Part part, const prod::Style& style, const ProductionCatalog& catalog, K section, int root, int scale)
{
    std::vector<MidiNote> notes;
    const auto harmony = prod::changeHarmonyScale(style.harmony, style.scale, scale);
    if (part == Part::Bass)
    {
        std::array<int, 4> offsets{};
        // Keep DJ-friendly passages on the tonic. Carry the section's harmony through the played hook.
        if (section == K::Theme || section == K::Drop || section == K::Climax)
            for (size_t i = 0; i < offsets.size(); ++i)
                offsets[i] = scaleDegreePitch(root, scale, harmony[i], 2) - scaleDegreePitch(root, scale, 0, 2);
        return prod::bassNotes(*catalog.bass(grooveFor(style, section)), root, 4, offsets);
    }
    if (const auto role = pitchedRole(part); role != prod::Role::None)
        return productionPhrase(defaultProductionVoice(role, style.family), section, root, scale, harmony);
    if (part == Part::FX)
    {
        notesAt(notes, 0, 15.75, 60, 106);
        return notes;
    }
    if (part == Part::Percussion && section == K::Build)
    {
        // Last four bars: eighths, sixteenths, then a short gap before the next downbeat.
        for (int i = 0; i < 46; ++i)
        {
            const double beat = i < 16 ? i * 0.5 : 8 + (i - 16) * 0.25;
            notesAt(notes, beat, 0.12, clap, static_cast<float>(50 + i + (i % 2 == 0 ? 8 : 0)));
        }
        return notes;
    }
    const bool peak = section == K::Drop || section == K::Climax;
    const bool sparse = section == K::Intro || section == K::Outro || section == K::Break;
    for (int bar = 0; bar < 4; ++bar)
    {
        const double start = bar * 4.0;
        switch (part)
        {
            case Part::Kick:
                for (int beat = 0; beat < 4; ++beat) notesAt(notes, start + beat, 0.24, kickPitch, 120);
                break;
            case Part::Hats:
                for (int beat = 0; beat < 4; ++beat)
                {
                    if (! sparse || beat % 2 == 1) notesAt(notes, start + beat + 0.24, 0.12, closedHat, 64);
                    notesAt(notes, start + beat + 0.5, 0.15, openHat, 92);
                    if (peak) notesAt(notes, start + beat + 0.75, 0.12, closedHat, beat % 2 == 0 ? 74.0f : 65.0f);
                }
                break;
            case Part::Percussion:
                notesAt(notes, start + 1, 0.18, clap, 104);
                if (section != K::Outro) notesAt(notes, start + 3, 0.18, clap, 102);
                if (peak || bar % 2 == 1) notesAt(notes, start + 2.75, 0.16, perc, 81);
                if (peak) notesAt(notes, start + 3.5, 0.16, perc, 88);
                break;
            case Part::Lead: case Part::Arp: case Part::Atmosphere:
            case Part::Bass: case Part::FX: case Part::Count: break;
        }
    }
    return notes;
}

EditCommand appendPsytranceTracks(const Song& song, const prod::Style& style, double startBeat,
                                   const Samples& samples, const ProductionCatalog& catalog, const std::string& label, std::vector<int>& trackIds)
{
    const auto xml = std::make_shared<const std::string>(io::midiClipTemplate());
    const int root = song.scaleRoot, scale = song.scaleName;
    Song staged;
    staged.main.id = song.main.id;
    staged.scenes.resize(song.scenes.size());
    for (const auto& track : song.tracks) staged.main.id = std::max(staged.main.id, track.id);
    for (const auto& track : song.returns) staged.main.id = std::max(staged.main.id, track.id);
    staged.returns.resize(song.returns.size());
    staged.nextPointeeId = song.nextPointeeId;
    staged.nextDeviceId = song.nextDeviceId;
    const auto patterns = catalog.bassPatterns;
    int kickId = -1;
    for (size_t i = 0; i < std::size(channels); ++i)
    {
        const auto part = static_cast<Part>(i);
        const auto& channel = channels[i];
        auto track = io::createMidiTrack(staged, channel.name, channel.color, staged.nextPointeeId);
        if (part == Part::Kick) kickId = track.id;
        track.mixer.volume = channel.gain * starterMixGain;
        track.mixer.pan = channel.pan;
        const auto role = pitchedRole(part);
        if (role != prod::Role::None) markProductionTrack(track, role, style.harmony, style.scale);
        track.devices = devicesFor(part, samples, kickId, style.family);
        for (auto& device : track.devices)
        {
            allocateDeviceIds(staged, device);
            device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
        }
        const bool pitched = role != prod::Role::None;
        double start = startBeat;
        for (const auto& section : style.sections)
        {
            const K kind = section.kind;
            const double duration = section.bars * 4.0;
            if (plays(part, kind))
            {
                const bool fill = kind == K::Build && (part == Part::Percussion || part == Part::FX);
                const double clipStart = fill ? start + duration - 16 : start, clipLength = fill ? 16 : duration;
                auto name = std::string(section.name);
                if (part == Part::Bass) name += " / " + catalog.bass(grooveFor(style, kind))->name;
                track.arrangementClips.push_back(midiClip(xml, std::move(name), section.color, clipStart, clipLength,
                                                        16, ! fill, root, scale, phrase(part, style, catalog, kind, root, scale), pitched));
            }
            start += duration;
        }

        for (size_t slot = 0; slot < std::min(track.slots.size(), patterns.size()); ++slot)
        {
            const auto& pattern = patterns[slot];
            if (part == Part::Bass)
                track.slots[slot].clip = midiClip(xml, std::string(pattern.name), channel.color, 0, 16, 16, true,
                                                    root, scale, prod::bassNotes(pattern, root, 4));
            else if (part == Part::Kick || part == Part::Hats || part == Part::Percussion)
                track.slots[slot].clip = midiClip(xml, channel.name, channel.color, 0, 16, 16, true,
                                                    root, scale, phrase(part, style, catalog, K::Groove, root, scale), false);
        }
        trackIds.push_back(track.id);
        staged.tracks.push_back(std::move(track));
    }
    return insertTracks(std::move(staged.tracks), staged.nextPointeeId, label);
}

} // namespace

ProductionEdit buildProductionEdit(const model::Song& song, const model::production::Style& style, double startBeat,
                                   bool markersOnly, const juce::File& starterMedia,
                                   const ProductionCatalog& catalog)
{
    const double length = style.bars() * 4.0;
    if (! fourFour(song)) return failed("unsupported_meter", "Production presets require a 4/4 set");
    if (! arrangementSpan(startBeat, length)) return failed("invalid_request", "Start on a bar line within the Arrangement");

    ProductionEdit result;
    result.endBeat = startBeat + length;
    const std::string label = markersOnly ? "Add " + std::string(style.name) + " Markers" : "Add " + std::string(style.name) + " Template";
    Song staged;
    staged.locators = song.locators;
    std::vector<EditCommand> edits;
    auto mark = [&](double beat, std::string name, int color) {
        if (std::any_of(staged.locators.begin(), staged.locators.end(), [beat](const auto& l) { return std::abs(l.time - beat) < epsilon; }))
        {
            ++result.skippedLocators;
            return;
        }
        auto edit = addLocator(staged, beat, std::move(name), color);
        edit.apply(staged);
        const auto it = std::find_if(staged.locators.begin(), staged.locators.end(), [beat](const auto& l) { return std::abs(l.time - beat) < epsilon; });
        result.locatorIds.push_back(it->id);
        edits.push_back(std::move(edit));
    };
    double beat = startBeat;
    for (const auto& section : style.sections)
    {
        mark(beat, std::string(section.name), section.color);
        beat += section.bars * 4.0;
    }
    mark(beat, "End", 17);
    if (markersOnly && edits.empty()) return failed("region_occupied", "The preset's marker positions already have locators");

    if (! markersOnly)
    {
        if (song.sourcePath.empty() || starterMedia == juce::File())
            return failed("media_unavailable", "The project could not prepare the starter sounds");
        if (! catalog.bass(style.groove) || ! catalog.bass(style.peakGroove))
            return failed("invalid_request", "The template refers to an unavailable bass groove");
        switch (style.mode)
        {
            case prod::ModeId::Psytrance:
            {
                Samples samples;
                if (! prepareSounds(song, starterMedia, samples))
                    return failed("media_unavailable", "Could not write the starter sounds to " + starterMedia.getFullPathName().toStdString());
                edits.push_back(appendPsytranceTracks(song, style, startBeat, samples, catalog, label, result.trackIds));
                break;
            }
        }
    }
    result.command = compose(label, std::move(edits));
    result.message = label + " (" + std::to_string(style.bars()) + " bars)";
    if (result.skippedLocators > 0)
        result.message += ", " + std::to_string(result.skippedLocators) + " existing markers kept";
    return result;
}

ProductionEdit buildBassGrooveEdit(const model::Song& song, const model::production::BassPattern& pattern, int trackIndex,
                                  double startBeat)
{
    constexpr double length = 16;
    if (! fourFour(song)) return failed("unsupported_meter", "Bass grooves require a 4/4 set");
    if (! arrangementSpan(startBeat, length)) return failed("invalid_request", "Start on a bar line within the Arrangement");
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= song.tracks.size())
        return failed("incompatible_track", "Select a MIDI track to insert a bass groove");
    const auto& track = song.tracks[static_cast<size_t>(trackIndex)];
    if (track.kind != model::TrackKind::Midi) return failed("incompatible_track", "Select a MIDI track to insert a bass groove");
    if (track.frozen) return failed("frozen_track", "Unfreeze the MIDI track before inserting a groove");
    if (std::any_of(track.arrangementClips.begin(), track.arrangementClips.end(), [startBeat](const auto& clip) {
            return clip.currentStart < startBeat + length - epsilon && clip.currentEnd > startBeat + epsilon;
        }))
        return failed("region_occupied", "This groove needs four empty bars on the selected MIDI track");

    ProductionEdit result;
    const auto name = std::string(pattern.name);
    auto clip = midiClip(std::make_shared<const std::string>(io::midiClipTemplate()), name, track.colorIndex, startBeat, length,
                         length, true, song.scaleRoot, song.scaleName, prod::bassNotes(pattern, song.scaleRoot, 4));
    result.endBeat = startBeat + length;
    result.trackIds = {track.id};
    result.message = "Insert " + name + " Bass Groove (4 bars)";
    result.command = insertClip(trackIndex, std::move(clip), result.message);
    return result;
}

namespace
{

std::vector<MidiNote> writtenBassNotes(const Clip& clip, const ClipMarkers& marks, const prod::BassPattern& pattern)
{
    const double first = marks.looping ? marks.loopStart : marks.start;
    const double last = marks.looping ? marks.loopEnd : marks.end;
    const double songBeatAtFirst = clip.currentStart + first - marks.start;
    const double firstBar = first - (std::fmod(std::fmod(songBeatAtFirst, 4) + 4, 4));
    std::vector<const MidiNote*> input;
    for (const auto& note : clip.notes)
        if (note.enabled && note.pitch >= 0 && note.pitch <= 127 && note.start < last && note.start + note.duration > first)
            input.push_back(&note);
    std::stable_sort(input.begin(), input.end(), [](const auto* a, const auto* b) { return a->start < b->start; });

    std::array<double, 128> soundingUntil;
    soundingUntil.fill(-std::numeric_limits<double>::infinity());
    auto next = input.begin();
    std::vector<MidiNote> output;
    for (double bar = firstBar; bar < last - epsilon; bar += 4)
    {
        const double begin = std::max(bar, first), end = std::min(bar + 4, last);
        while (next != input.end() && (*next)->start < end - epsilon)
        {
            auto& until = soundingUntil[static_cast<size_t>((*next)->pitch)];
            until = std::max(until, (*next)->start + (*next)->duration);
            ++next;
        }
        const auto pitch = std::find_if(soundingUntil.begin(), soundingUntil.end(), [begin](double until) { return until > begin + epsilon; });
        if (pitch == soundingUntil.end()) continue; // keep empty measures inside clips as well as the gaps between them

        const size_t previous = output.size();
        prod::appendBassBar(output, pattern, bar, static_cast<int>(pitch - soundingUntil.begin()));
        auto newNotes = output.begin() + static_cast<ptrdiff_t>(previous);
        output.erase(std::remove_if(newNotes, output.end(), [begin, end](auto& note) {
            if (note.start < begin - epsilon || note.start >= end - epsilon) return true;
            note.duration = std::min(note.duration, end - note.start);
            return false;
        }), output.end());
    }
    return output;
}

} // namespace

ProductionEdit replaceTrackBassGroove(const model::Song& song, const model::production::BassPattern& pattern, int trackIndex,
                                      const ProductionCatalog& catalog)
{
    if (! fourFour(song)) return failed("unsupported_meter", "Bass grooves require a 4/4 set");
    if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= song.tracks.size())
        return failed("incompatible_track", "Select a MIDI bass track");
    const auto& track = song.tracks[static_cast<size_t>(trackIndex)];
    if (track.kind != TrackKind::Midi) return failed("incompatible_track", "Select a MIDI bass track");
    if (track.frozen) return failed("frozen_track", "Unfreeze the MIDI track before replacing its groove");

    ProductionEdit result;
    std::vector<EditCommand> edits;
    size_t totalNotes = 0;
    const std::string label = "Set Track Bass Groove to " + pattern.name;
    for (const auto& original : track.arrangementClips)
    {
        if (original.kind != Clip::Kind::Midi || original.notes.empty()) continue;
        if (original.linkGroup >= 0)
            return failed("linked_clip", "Unlink the bass track's Arrangement clips before replacing their grooves");
        const auto marks = clipMarkers(original, true, song.tempo);
        const double lo = marks.looping ? marks.loopStart : marks.start;
        const double hi = marks.looping ? marks.loopEnd : marks.end;
        if (! std::isfinite(lo) || ! std::isfinite(hi) || std::abs(lo) > 1000000 || std::abs(hi) > 1000000
            || ! std::isfinite(original.currentStart) || ! std::isfinite(marks.start)
            || hi - lo <= epsilon || hi - lo > 16384)
            return failed("invalid_clip", "A bass clip has invalid or oversized content markers");
        if (marks.looping && std::abs(hi - lo - std::round(hi - lo)) > epsilon)
            return failed("unsupported_loop", "Bass loops must repeat after a whole number of beats to stay with the kick");

        auto notes = writtenBassNotes(original, marks, pattern);
        if (notes.empty()) continue;
        totalNotes += notes.size();
        if (totalNotes > 262144) return failed("capacity", "The bass track exceeds the groove tool's note limit");
        auto clip = original;
        for (const auto& existing : catalog.bassPatterns)
        {
            const std::string suffix = " / " + existing.name;
            if (clip.name.ends_with(suffix))
            {
                clip.name.replace(clip.name.size() - suffix.size(), suffix.size(), " / " + pattern.name);
                break;
            }
        }
        std::set<int> keptExpressions;
        for (auto note : original.notes)
        {
            const double noteEnd = note.start + note.duration;
            if (note.start < lo - epsilon)
            {
                note.duration = std::min(note.duration, lo - note.start);
                if (note.noteId >= 0) keptExpressions.insert(note.noteId);
                notes.push_back(note);
            }
            if (noteEnd > hi + epsilon)
            {
                // A retained tail that crosses out of the edited region becomes a fresh note.
                if (note.start < hi)
                {
                    note.start = hi;
                    note.duration = noteEnd - hi;
                    note.noteId = -1;
                    note.key = 0;
                }
                if (note.noteId >= 0) keptExpressions.insert(note.noteId);
                notes.push_back(note);
            }
        }
        std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
        clip.notes = std::move(notes);
        const auto removed = std::erase_if(clip.noteExpressions, [&](const auto& lane) { return ! keptExpressions.contains(lane.noteId); });
        clip.noteExpressionsEdited |= removed > 0;
        edits.push_back(modifyClip(song, trackIndex, original.uid, std::move(clip), label));
        result.endBeat = std::max(result.endBeat, original.currentEnd);
    }
    if (edits.empty()) return failed("empty_track", "The selected track needs bass notes in its Arrangement clips");
    result.clipsChanged = static_cast<int>(edits.size());
    result.trackIds = {track.id};
    result.message = pattern.name + " applied to " + std::to_string(result.clipsChanged) + " Arrangement clips";
    result.command = compose(label, std::move(edits));
    return result;
}

} // namespace sonora::control
