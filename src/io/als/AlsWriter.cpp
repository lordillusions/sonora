#include "io/als/AlsWriter.h"
#include "io/als/LiveCompat.h"
#include "core/Scales.h"

#include "io/als/AlsReader.h"
#include "io/als/AlsTemplates.h"
#include "io/als/MediaSearch.h"
#include "core/Edit.h"
#include "core/TimeUtils.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <tuple>

namespace sonora::io
{

using juce::XmlElement;

namespace
{
// The XML a device without an element in the set is written from: its own template (sourceXml) when it is one of this
// type, else a fresh template for the type (a device whose template got lost, e.g. replaced by a loaded preset).
std::unique_ptr<XmlElement> newDeviceElement(const model::Device& device)
{
    if (device.sourceXml)
        if (auto source = juce::XmlDocument::parse(juce::String(*device.sourceXml)); source && source->getTagName().toStdString() == device.type)
            return source;
    if (auto fresh = juce::XmlDocument::parse(juce::String(deviceTemplate(device))); fresh && fresh->getTagName().toStdString() == device.type)
        return fresh;
    return nullptr;
}

// ---------------------------------------------------------------- small DOM helpers

XmlElement* child(XmlElement* e, const char* name)
{
    return e != nullptr ? e->getChildByName(name) : nullptr;
}

// One path step: "Tag", or "Tag#n" for the n-th child with that tag (repeated list items such as the modulation
// connections of InstrumentVector, DEV-28b). `create` appends missing elements.
XmlElement* pathChild(XmlElement* e, const juce::String& token, bool create)
{
    if (e == nullptr) return nullptr;
    const int hash = token.indexOfChar('#');
    const auto name = hash < 0 ? token : token.substring(0, hash);
    const int index = hash < 0 ? 0 : token.substring(hash + 1).getIntValue();
    int seen = 0;
    for (auto* c : e->getChildWithTagNameIterator(name))
        if (seen++ == index) return c;
    if (! create) return nullptr;
    XmlElement* made = nullptr;
    for (; seen <= index; ++seen) made = e->createNewChildElement(name);
    return made;
}

// "A/B/C" -> element, or nullptr.
XmlElement* at(XmlElement* e, const juce::String& path)
{
    juce::StringArray parts;
    parts.addTokens(path, "/", "");
    for (const auto& p : parts)
    {
        e = pathChild(e, p, false);
        if (e == nullptr)
            return nullptr;
    }
    return e;
}

// The shortest decimal text that parses back to exactly `v` (what a careful writer should emit).
juce::String num(double v)
{
    for (int precision : {15, 16, 17})
    {
        const auto text = juce::String::formatted("%.*g", precision, v);
        const double back = text.getDoubleValue();
        if (! (back < v) && ! (back > v)) // exactly equal
            return text;
    }
    return juce::String::formatted("%.17g", v);
}

// Sets <X Value="..."/> below `parent`/`path` (the element must exist). Returns whether it changed.
bool setValueAttr(XmlElement* e, const juce::String& value)
{
    if (e == nullptr || e->getStringAttribute("Value") == value)
        return false;
    e->setAttribute("Value", value);
    return true;
}

bool setNumber(XmlElement* e, double v)
{
    if (e == nullptr)
        return false;
    if (e->hasAttribute("Value") && std::fabs(e->getDoubleAttribute("Value") - v) < 1e-9)
        return false;
    e->setAttribute("Value", num(v));
    return true;
}

// <ScaleInformation><Root/><Name/></ScaleInformation> plus the Scale Mode flag (`inKeyTag`: InKey on the set, IsInKey on
// clips; UI-30b). Existing elements follow the model; missing ones are only created for non-default values.
void patchScale(XmlElement& owner, int root, int name, const char* inKeyTag, bool inKey)
{
    auto* scale = owner.getChildByName("ScaleInformation");
    if (scale == nullptr && (root != 0 || name != 0)) scale = owner.createNewChildElement("ScaleInformation");
    if (auto* oldRoot = scale ? scale->getChildByName("RootNote") : nullptr)
    {
        // Live 11 layout: <RootNote/> and the scale's name. Keep it; rewrite the name only when the scale changed.
        setNumber(oldRoot, root);
        auto* oldName = scale->getChildByName("Name");
        if (oldName == nullptr) oldName = scale->createNewChildElement("Name");
        if (std::max(0, model::scaleIndexByName(oldName->getStringAttribute("Value").toStdString())) != name)
            setValueAttr(oldName, juce::String(std::string(model::scaleAt(name).name)));
    }
    else if (scale != nullptr)
        for (const auto& [tag, value] : {std::pair{"Root", root}, std::pair{"Name", name}})
        {
            auto* element = scale->getChildByName(tag);
            if (element == nullptr) element = scale->createNewChildElement(tag);
            setNumber(element, value);
        }
    if (auto* flag = owner.getChildByName(inKeyTag))
        setValueAttr(flag, inKey ? "true" : "false");
    else if (inKey)
        owner.createNewChildElement(inKeyTag)->setAttribute("Value", "true");
}

// <Param><Manual Value="..."/></Param>: numbers or booleans (written the way the file already writes them).
void setManual(XmlElement* param, double v)
{
    auto* m = child(param, "Manual");
    if (m == nullptr)
        return;
    const auto current = m->getStringAttribute("Value");
    if (current.equalsIgnoreCase("true") || current.equalsIgnoreCase("false"))
    {
        const bool b = v >= 0.5;
        if (current.equalsIgnoreCase("true") != b)
            m->setAttribute("Value", b ? "true" : "false");
    }
    else
    {
        setNumber(m, v);
    }
}

// ---------------------------------------------------------------- devices

// UI-65: parameters Sonora put on a plugin's list (model::pluginParameterTarget) get their ParameterId, name and visual
// position in the slot holding their AutomationTarget, or a new <PluginFloatParameter> laid out like Live's. A new entry's
// ModulationTarget takes the id after its AutomationTarget (allocated together).
void patchPluginParameterList(XmlElement* x, const model::Device& d)
{
    auto* list = child(x, "ParameterList");
    for (const auto& stored : d.pluginParams)
    {
        if (! stored.slotEdited || stored.automationTargetId < 0)
            continue;
        if (list == nullptr) list = x->createNewChildElement("ParameterList");
        XmlElement* entry = nullptr;
        int configured = 0, count = 0;
        for (auto* parameter : list->getChildWithTagNameIterator("PluginFloatParameter"))
        {
            ++count;
            if (const auto* target = at(parameter, "ParameterValue/AutomationTarget");
                target && target->getIntAttribute("Id", -1) == stored.automationTargetId)
                entry = parameter;
            else if (const auto* id = child(parameter, "ParameterId"); id && id->getIntAttribute("Value", -1) != -1)
                ++configured;
        }
        auto leaf = [](XmlElement* parent, const char* tag, const juce::String& value) {
            auto* e = child(parent, tag);
            if (e == nullptr) e = parent->createNewChildElement(tag);
            e->setAttribute("Value", value);
            return e;
        };
        if (entry == nullptr)
        {
            entry = list->createNewChildElement("PluginFloatParameter");
            entry->setAttribute("Id", count);
            leaf(entry, "ParameterName", {});
            leaf(entry, "ParameterId", "-1");
            leaf(entry, "ParameterIdFlankBool", "false");
            leaf(entry, "VisualIndex", "0");
            auto* value = entry->createNewChildElement("ParameterValue");
            leaf(value, "LomId", "0");
            leaf(value, "Manual", num(stored.value));
            auto* range = value->createNewChildElement("MidiControllerRange");
            leaf(range, "Min", "0");
            leaf(range, "Max", "1");
            auto* automation = value->createNewChildElement("AutomationTarget");
            automation->setAttribute("Id", stored.automationTargetId);
            leaf(automation, "LockEnvelope", "0");
            auto* modulation = value->createNewChildElement("ModulationTarget");
            modulation->setAttribute("Id", stored.automationTargetId + 1);
            leaf(modulation, "LockEnvelope", "0");
            auto* user = entry->createNewChildElement("LastUserRange");
            leaf(user, "First", "Invalid");
            leaf(user, "Last", "Invalid");
            auto* internal = entry->createNewChildElement("LastInternalRange");
            leaf(internal, "First", "0");
            leaf(internal, "Last", "1");
        }
        leaf(entry, "ParameterName", juce::String::fromUTF8(stored.name.c_str()));
        leaf(entry, "ParameterId", juce::String(stored.parameterId));
        leaf(entry, "VisualIndex", juce::String(configured));
    }
}

// PLG-22: ids for elements the writer creates (a device's new <SideChain>), from the set's NextPointeeId; patchAlsDom sets it
// up and writes the counter back. 0 when unset (then nothing is created).
int* newPointeeIds = nullptr;
int takePointeeId() { return newPointeeIds != nullptr ? (*newPointeeIds)++ : 0; }

bool takesSidechainXml(const std::string& type)
{
    return type == "PluginDevice" || type == "AuPluginDevice" || type == "SonoraHush" || type == "SonoraPhaseAlign"
           || type == "SonoraCurveLfo" || type == "SonoraCorrelation" || type == "Compressor2"
           || type == "GlueCompressor" || type == "Gate";
}

// A device inserted in Sonora (its template) has no <SideChain>: built like the reference's, so the routing, Gain, Mix and
// on/off chosen in the Sidechain section are saved (they were silently dropped).
void ensureSidechainXml(XmlElement* x)
{
    if (x == nullptr || child(x, "SideChain") != nullptr || newPointeeIds == nullptr) return;
    auto leafValue = [](XmlElement* parent, const char* tag, const juce::String& v) { parent->createNewChildElement(tag)->setAttribute("Value", v); };
    auto target = [](XmlElement* parent, const char* tag) {
        auto* t = parent->createNewChildElement(tag);
        t->setAttribute("Id", takePointeeId());
        t->createNewChildElement("LockEnvelope")->setAttribute("Value", "0");
    };
    auto* side = x->createNewChildElement("SideChain");
    auto* onOff = side->createNewChildElement("OnOff");
    leafValue(onOff, "LomId", "0");
    leafValue(onOff, "Manual", "false");
    target(onOff, "AutomationTarget");
    auto* thresholds = onOff->createNewChildElement("MidiCCOnOffThresholds");
    leafValue(thresholds, "Min", "64");
    leafValue(thresholds, "Max", "127");
    auto* input = side->createNewChildElement("RoutedInput");
    auto* routable = input->createNewChildElement("Routable");
    leafValue(routable, "Target", "AudioIn/None");
    leafValue(routable, "UpperDisplayString", "No Input");
    leafValue(routable, "LowerDisplayString", "");
    auto* mpe = routable->createNewChildElement("MpeSettings");
    leafValue(mpe, "ZoneType", "0");
    leafValue(mpe, "FirstNoteChannel", "1");
    leafValue(mpe, "LastNoteChannel", "15");
    leafValue(routable, "MpePitchBendUsesTuning", "true");
    auto knob = [&](XmlElement* parent, const char* tag, const char* min, const char* max) {
        auto* p = parent->createNewChildElement(tag);
        leafValue(p, "LomId", "0");
        leafValue(p, "Manual", "1");
        auto* range = p->createNewChildElement("MidiControllerRange");
        leafValue(range, "Min", min);
        leafValue(range, "Max", max);
        target(p, "AutomationTarget");
        target(p, "ModulationTarget");
    };
    knob(input, "Volume", "0.0003162277571", "15.8489332");
    knob(side, "DryWet", "0", "1");
}

// LIB-6: a missing file found again (Locate Missing Media): the reference reads Path for absolute references (type 0/1 also
// keep RelativePath, which it resolves against the set's folder) and RelativePath for project references (type 3).
void patchRelinkedFileRef(XmlElement* ref, const model::FileRef& sample)
{
    if (ref == nullptr) return;
    auto node = [ref](const char* tag) { auto* e = child(ref, tag); return e ? e : ref->createNewChildElement(tag); };
    setValueAttr(node("Path"), juce::String::fromUTF8(sample.absolutePath.c_str()));
    setValueAttr(node("RelativePath"), juce::String::fromUTF8(sample.relativePath.c_str()));
    setNumber(node("RelativePathType"), sample.relativePathType);
}

void patchDevice(XmlElement* x, const model::Device& d)
{
    if (! d.samplePartsEdited) // relinked zones of an untouched sample map are patched in place
        if (auto* parts = at(x, "Player/MultiSampleMap/SampleParts"))
        {
            size_t index = 0;
            for (auto* part : parts->getChildWithTagNameIterator("MultiSamplePart"))
            {
                if (index >= d.sampleParts.size()) break;
                const auto& sample = d.sampleParts[index++].sample;
                if (sample.relinked) patchRelinkedFileRef(at(part, "SampleRef/FileRef"), sample);
            }
        }
    if (d.sidechain.edited && takesSidechainXml(d.type)) ensureSidechainXml(x);
    if (d.sidechain.edited)
    {
        setManual(at(x, "SideChain/OnOff"), d.sidechain.on ? 1.0 : 0.0);
        setManual(at(x, "SideChain/RoutedInput/Volume"), d.sidechain.gain);
        setManual(at(x, "SideChain/DryWet"), d.sidechain.mix);
        if (auto* target = at(x, "SideChain/RoutedInput/Routable/Target"))
            setValueAttr(target, d.sidechain.sourceTrackId < 0 ? "AudioIn/None"
                           : juce::String("AudioIn/Track.") + juce::String(d.sidechain.sourceTrackId)
                                 + (d.sidechain.tap == model::Sidechain::Tap::PreFx ? "/PreFxOut" : d.sidechain.tap == model::Sidechain::Tap::PostFx ? "/PostFxOut" : "/PostMixerOut"));
    }

    if (x == nullptr)
        return;
    if (d.nativeContentEdited && d.type == "InstrumentVector" && d.sourceXml) // DEV-28b: a chosen wavetable (SpriteName / UserSprite)
        if (const auto source = juce::XmlDocument::parse(juce::String(*d.sourceXml)))
            for (const char* tag : {"SpriteName1", "SpriteName2", "UserSprite1", "UserSprite2"})
                if (const auto* chosen = source->getChildByName(tag))
                {
                    if (auto* old = child(x, tag)) x->replaceChildElement(old, new XmlElement(*chosen));
                    else x->addChildElement(new XmlElement(*chosen));
                }
    setManual(child(x, "On"), d.enabled ? 1.0 : 0.0);
    if (d.type == "SonoraWavetable")
    {
        auto* user = child(x, "UserName");
        if (! user) user = x->createNewChildElement("UserName");
        user->setAttribute("Value", juce::String(d.displayName));
    }
    if (d.nativeContent)
    {
        const auto& content = *d.nativeContent;
        auto* native = child(x, "SonoraState");
        if (! native) native = x->createNewChildElement("SonoraState");
        native->setAttribute("Format", juce::String(content.format));
        native->setAttribute("SourceDirectory", juce::String(content.sourceDirectory));
        const auto patch = [&](const char* tag, const std::vector<uint8_t>& bytes)
        {
            auto* element = child(native, tag);
            if (element && decodeHexBlob(element->getAllSubText().toStdString()) == bytes) return;
            if (! element) element = native->createNewChildElement(tag);
            element->deleteAllChildElements();
            element->addTextElement(juce::String::toHexString(bytes.data(), (int) bytes.size(), 0).toUpperCase());
        };
        patch("ProcessorState", content.data);
        patch("ControllerState", content.controllerData);
    }
    else if (d.nativeContentEdited)
        if (auto* native = child(x, "SonoraState")) x->removeChildElement(native, true);
    if (d.kind == model::DeviceKind::PluginVst3 && d.plugin)
        if (auto* preset = at(x, "PluginDesc/Vst3PluginInfo/Preset/Vst3Preset"))
        {
            auto state = [&](const char* tag, const std::vector<uint8_t>& bytes) {
                auto* e = child(preset, tag);
                if (e && decodeHexBlob(e->getAllSubText().toStdString()) == bytes) return;
                if (! e) e = preset->createNewChildElement(tag);
                e->deleteAllChildElements();
                e->addTextElement(juce::String::toHexString(bytes.data(), (int) bytes.size(), 0).toUpperCase());
            };
            state("ProcessorState", d.plugin->state);
            state("ControllerState", d.plugin->controllerState);
        }
    // PLG-15: VST2 bank and AU ClassInfo captured from the hosted instance.
    const auto patchBuffer = [&](XmlElement* preset, const std::vector<uint8_t>& bytes) {
        auto* e = child(preset, "Buffer");
        if (e && decodeHexBlob(e->getAllSubText().toStdString()) == bytes) return;
        if (! e) e = preset->createNewChildElement("Buffer");
        e->deleteAllChildElements();
        e->addTextElement(juce::String::toHexString(bytes.data(), (int) bytes.size(), 0).toUpperCase());
    };
    if (d.kind == model::DeviceKind::PluginVst2 && d.plugin && ! d.plugin->state.empty())
        if (auto* preset = at(x, "PluginDesc/VstPluginInfo/Preset/VstPreset"))
        {
            const auto& plugin = *d.plugin;
            const auto number = [&](const char* tag, int64_t v) {
                auto* e = child(preset, tag);
                if (! e) e = preset->createNewChildElement(tag);
                if (e->getStringAttribute("Value") != juce::String(v)) e->setAttribute("Value", juce::String(v));
            };
            number("Type", plugin.vst2PresetType);
            number("ProgramCount", plugin.vst2ProgramCount);
            number("ParameterCount", plugin.vst2ParameterCount);
            number("ProgramNumber", plugin.vst2ProgramNumber);
            patchBuffer(preset, plugin.state);
        }
    if (d.kind == model::DeviceKind::PluginAu && d.plugin && ! d.plugin->state.empty())
        if (auto* preset = at(x, "PluginDesc/AuPluginInfo/Preset/AuPreset"))
            patchBuffer(preset, d.plugin->state);
    if (d.kind == model::DeviceKind::PluginVst3 || d.kind == model::DeviceKind::PluginVst2 || d.kind == model::DeviceKind::PluginAu)
        patchPluginParameterList(x, d);
    if (auto* list = child(x, "ParameterList"))
        for (auto* parameter : list->getChildWithTagNameIterator("PluginFloatParameter"))
            if (const auto* id = child(parameter, "ParameterId"))
                for (const auto& stored : d.pluginParams)
                    if (d.kind == model::DeviceKind::PluginVst3 && stored.valueEdited && stored.parameterId >= 0
                        && id->getIntAttribute("Value", -1) == stored.parameterId)
                        setManual(child(parameter, "ParameterValue"), stored.value);
    for (const auto& p : d.parameters)
    {
        if (p.path == "On")
            continue;
        auto* target = at(x, p.path);
        if (! target)
        {
            target = x;
            for (const auto& name : juce::StringArray::fromTokens(juce::String(p.path), "/", ""))
            {
                auto* next = target->getChildByName(name); target = next ? next : target->createNewChildElement(name);
            }
            auto* manual = target->createNewChildElement("Manual");
            manual->setAttribute("Value", p.booleanValue ? juce::String(p.value >= 0.5 ? "true" : "false") : num(p.value));
        }
        if (target)
        {
            setManual(target, p.value);
            if (p.macroMappingEdited && p.macroIndex >= 0)
            {
                auto* key = child(target, "KeyMidi"); if (! key) key = target->createNewChildElement("KeyMidi");
                auto leaf = [](XmlElement* parent, const char* name, double value) {
                    auto* e = child(parent, name); if (! e) e = parent->createNewChildElement(name); setNumber(e, value);
                };
                leaf(key, "Channel", 16); leaf(key, "NoteOrController", p.macroIndex);
                auto* note = child(key, "IsNote"); if (! note) note = key->createNewChildElement("IsNote"); note->setAttribute("Value", "false");
                auto* range = child(target, "MidiControllerRange"); if (! range) range = target->createNewChildElement("MidiControllerRange");
                leaf(range, "Min", p.rangeMin); leaf(range, "Max", p.rangeMax);
            }
            else if (p.macroMappingEdited) // UI-66: the mapping was removed in Map mode
                if (auto* key = child(target, "KeyMidi"); key && child(key, "Channel") && child(key, "Channel")->getIntAttribute("Value", -1) == 16)
                    target->removeChildElement(key, true);
        }
    }
    for (const auto& [key, value] : d.plain)
    {
        auto* target = at(x, key);
        if (! target)
        {
            target = x;
            for (const auto& name : juce::StringArray::fromTokens(juce::String(key), "/", ""))
                target = pathChild(target, name, true);
        }
        const auto current = target->getStringAttribute("Value");
        if (current.equalsIgnoreCase("true") || current.equalsIgnoreCase("false"))
        {
            if (current.equalsIgnoreCase("true") != (value >= 0.5)) target->setAttribute("Value", value >= 0.5 ? "true" : "false");
        }
        else setNumber(target, value);
    }
    if (d.samplePartsEdited || d.chainsEdited)
    {
        const auto authored = juce::XmlDocument::parse(juce::String(deviceTemplate(d)));
        if (authored)
        {
            auto replace = [&](XmlElement* parent, const char* tag, const XmlElement* source) {
                if (! parent || ! source) return;
                if (auto* old = child(parent, tag)) parent->replaceChildElement(old, new XmlElement(*source));
                else parent->addChildElement(new XmlElement(*source));
            };
            if (d.samplePartsEdited)
            {
                auto* player = child(x, "Player");
                if (! player) player = x->createNewChildElement("Player");
                auto* map = child(player, "MultiSampleMap");
                if (! map) map = player->createNewChildElement("MultiSampleMap");
                replace(map, "SampleParts", at(authored.get(), "Player/MultiSampleMap/SampleParts"));
            }
            if (d.chainsEdited) replace(x, "Branches", child(authored.get(), "Branches"));
        }
    }
    if (d.kind == model::DeviceKind::Rack) // UI-66: the + / - macro buttons
        if (auto* visible = child(x, "NumVisibleMacroControls")) setNumber(visible, d.numVisibleMacros);
    // Racks: recurse into the chains in order.
    if (auto* branches = child(x, "Branches"))
    {
        int ci = 0;
        for (auto* br : branches->getChildIterator())
        {
            if (ci >= (int) d.chains.size())
                break;
            const auto& chain = d.chains[(size_t) ci++];
            // chain mixer
            setManual(at(br, "MixerDevice/Volume"), chain.volume);
            setManual(at(br, "MixerDevice/Panorama"), chain.pan);
            setManual(at(br, "MixerDevice/Speaker"), chain.speakerOn ? 1.0 : 0.0);
            if (auto* soloed = child(br, "IsSoloed")) soloed->setAttribute("Value", chain.solo ? "true" : "false"); // UI-66
            // devices of the chain: first <Devices> below the branch
            std::function<XmlElement*(XmlElement*, int)> findDevices = [&](XmlElement* e, int depth) -> XmlElement* {
                if (e == nullptr || depth > 4)
                    return nullptr;
                for (auto* c : e->getChildIterator())
                {
                    if (c->hasTagName("Devices"))
                        return c;
                    if (auto* f = findDevices(c, depth + 1))
                        return f;
                }
                return nullptr;
            };
            if (auto* devices = findDevices(br, 0))
            {
                int di = 0;
                for (auto* dx : devices->getChildIterator())
                {
                    if (di >= (int) chain.devices.size())
                        break;
                    patchDevice(dx, chain.devices[(size_t) di++]);
                }
            }
        }
    }
}

// DEV-15c: a device on the track's own chain belongs to no rack, so a macro mapping (<KeyMidi> on channel 16) left on it
// (an ungrouped rack's child, including parameters Sonora does not model such as On) made the reference crash while opening
// the set. Its own rack chains keep theirs.
void dropTrackLevelMacroMappings(XmlElement& device)
{
    std::function<void(XmlElement&)> visit = [&](XmlElement& e) {
        for (auto* c = e.getFirstChildElement(); c != nullptr;)
        {
            auto* next = c->getNextElement();
            if (c->hasTagName("Branches") || c->hasTagName("ReturnBranches")) { c = next; continue; }
            if (c->hasTagName("KeyMidi"))
            {
                if (const auto* channel = c->getChildByName("Channel"); channel && channel->getIntAttribute("Value", -1) == 16)
                    e.removeChildElement(c, true);
            }
            else visit(*c);
            c = next;
        }
    };
    visit(device);
}

// ---------------------------------------------------------------- clips

// True when the notes already in the XML are exactly `notes` (so an untouched clip is left byte-for-byte alone).
bool notesUnchanged(XmlElement* notesX, const std::vector<model::MidiNote>& notes)
{
    struct Key
    {
        int pitch;
        double start, duration, velocity, probability, releaseVelocity, velocityDeviation;
        bool enabled;
        bool operator<(const Key& o) const
        {
            return std::tie(pitch, start, duration, velocity, probability, releaseVelocity, velocityDeviation, enabled)
                   < std::tie(o.pitch, o.start, o.duration, o.velocity, o.probability, o.releaseVelocity, o.velocityDeviation, o.enabled);
        }
    };
    std::vector<Key> inFile, inModel;
    if (auto* keyTracks = child(notesX, "KeyTracks"))
        for (auto* kt : keyTracks->getChildWithTagNameIterator("KeyTrack"))
        {
            const int pitch = at(kt, "MidiKey") ? at(kt, "MidiKey")->getIntAttribute("Value", 60) : 60;
            if (auto* inner = child(kt, "Notes"))
                for (auto* n : inner->getChildWithTagNameIterator("MidiNoteEvent"))
                    inFile.push_back({pitch, n->getDoubleAttribute("Time"), n->getDoubleAttribute("Duration", 0.25),
                                      (float) n->getDoubleAttribute("Velocity", 100.0),
                                      (float) n->getDoubleAttribute("Probability", 1.0),
                                      (float) n->getDoubleAttribute("OffVelocity", 64.0),
                                      (float) n->getDoubleAttribute("VelocityDeviation", 0.0),
                                      ! n->getStringAttribute("IsEnabled", "true").equalsIgnoreCase("false")});
        }
    for (const auto& n : notes)
        inModel.push_back({n.pitch, n.start, n.duration, n.velocity, n.probability, n.releaseVelocity, n.velocityDeviation, n.enabled});
    if (inFile.size() != inModel.size())
        return false;
    std::sort(inFile.begin(), inFile.end());
    std::sort(inModel.begin(), inModel.end());
    for (size_t i = 0; i < inFile.size(); ++i)
        if (inFile[i].pitch != inModel[i].pitch || inFile[i].enabled != inModel[i].enabled
            || std::fabs(inFile[i].start - inModel[i].start) > 1e-9 || std::fabs(inFile[i].duration - inModel[i].duration) > 1e-9
            || std::fabs(inFile[i].velocity - inModel[i].velocity) > 1e-6
            || std::fabs(inFile[i].probability - inModel[i].probability) > 1e-6
            || std::fabs(inFile[i].releaseVelocity - inModel[i].releaseVelocity) > 1e-6
            || std::fabs(inFile[i].velocityDeviation - inModel[i].velocityDeviation) > 1e-6)
            return false;
    return true;
}

void setNotesXml(XmlElement* clipX, const std::vector<model::MidiNote>& notes, bool force = false)
{
    auto* notesX = child(clipX, "Notes");
    if (notesX == nullptr || (! force && notesUnchanged(notesX, notes)))
        return;

    // Note ids: keep the ones the file gave us, number new notes from the generator.
    int nextId = 1;
    if (auto* gen = at(notesX, "NoteIdGenerator/NextId"))
        nextId = gen->getIntAttribute("Value", 1);
    int maxId = 0;
    for (const auto& n : notes)
        maxId = std::max(maxId, n.noteId);
    nextId = std::max(nextId, maxId + 1);

    std::map<int, std::vector<const model::MidiNote*>> byPitch;
    for (const auto& n : notes)
        byPitch[n.pitch].push_back(&n);

    auto* keyTracks = child(notesX, "KeyTracks");
    if (keyTracks == nullptr)
    {
        keyTracks = new XmlElement("KeyTracks");
        notesX->insertChildElement(keyTracks, 0);
    }
    keyTracks->deleteAllChildElements();
    int kt = 0;
    for (const auto& [pitch, list] : byPitch)
    {
        auto* track = new XmlElement("KeyTrack");
        track->setAttribute("Id", kt++);
        auto* inner = new XmlElement("Notes");
        for (const auto* n : list)
        {
            auto* e = new XmlElement("MidiNoteEvent");
            e->setAttribute("Time", num(n->start));
            e->setAttribute("Duration", num(n->duration));
            e->setAttribute("Velocity", num(n->velocity));
            e->setAttribute("VelocityDeviation", num(n->velocityDeviation));
            e->setAttribute("OffVelocity", num(n->releaseVelocity));
            e->setAttribute("Probability", num(n->probability));
            e->setAttribute("IsEnabled", n->enabled ? "true" : "false");
            e->setAttribute("NoteId", n->noteId >= 0 ? n->noteId : nextId++);
            inner->addChildElement(e);
        }
        track->addChildElement(inner);
        auto* key = new XmlElement("MidiKey");
        key->setAttribute("Value", pitch);
        track->addChildElement(key);
        keyTracks->addChildElement(track);
    }
    if (auto* gen = at(notesX, "NoteIdGenerator/NextId"))
        gen->setAttribute("Value", nextId);
}

void patchEnvelopes(XmlElement*, const std::vector<model::AutomationEnvelope>&, const char*, const char*);

void patchClip(XmlElement* x, const model::Clip& c)
{
    if (auto* alias = child(x, "SonoraAlias")) x->removeChildElement(alias, true);
    if (c.linkGroup >= 0) x->createNewChildElement("SonoraAlias")->setAttribute("Group", c.linkGroup);
    if (c.takeId >= 0)
    {
        auto* id = child(x, "TakeId");
        if (! id) id = x->createNewChildElement("TakeId");
        setNumber(id, c.takeId);
    }
    if (c.stripSourceEnvelopes)
        if (auto* envelopes = at(x, "Envelopes/Envelopes")) envelopes->deleteAllChildElements();
    patchEnvelopes(x, c.envelopes, "Envelopes", "ClipEnvelope");
    if (std::fabs(x->getDoubleAttribute("Time") - c.currentStart) > 1e-9)
        x->setAttribute("Time", num(c.currentStart)); // untouched clips keep the file's own text
    setNumber(child(x, "CurrentStart"), c.currentStart);
    setNumber(child(x, "CurrentEnd"), c.currentEnd);
    if (auto* loop = child(x, "Loop"))
    {
        setNumber(child(loop, "LoopStart"), c.loop.loopStart);
        setNumber(child(loop, "LoopEnd"), c.loop.loopEnd);
        setNumber(child(loop, "StartRelative"), c.loop.startRelative);
        setValueAttr(child(loop, "LoopOn"), c.loop.enabled ? "true" : "false");
        if (c.resetSourceMarkers)
            for (const auto& [tag, number] : std::initializer_list<std::pair<const char*, double>>{
                     {"OutMarker", c.loop.loopEnd}, {"HiddenLoopStart", c.loop.loopStart}, {"HiddenLoopEnd", c.loop.loopEnd}})
            {
                auto* marker = child(loop, tag);
                if (! marker) marker = loop->createNewChildElement(tag);
                setNumber(marker, number);
            }
    }
    setValueAttr(child(x, "Name"), juce::String::fromUTF8(c.name.c_str()));
    setNumber(child(x, "Color"), c.colorIndex);
    setValueAttr(child(x, "Disabled"), c.disabled ? "true" : "false");
    if (auto* analyzed = child(x, "SonoraTempoAnalyzed")) setValueAttr(analyzed, c.tempoAnalyzed ? "true" : "false");
    else if (c.tempoAnalyzed && c.resetSourceMarkers) setValueAttr(x->createNewChildElement("SonoraTempoAnalyzed"), "true");
    {
        // Launch settings: existing elements follow the model; missing ones are created only for non-default values.
        auto patchOrCreateValue = [&](const char* tag, double value, double defaultValue) {
            if (auto* element = child(x, tag)) { if (std::fabs(element->getDoubleAttribute("Value") - value) > 1e-9) setNumber(element, value); }
            else if (std::fabs(value - defaultValue) > 1e-9) setNumber(x->createNewChildElement(tag), value);
        };
        patchOrCreateValue("LaunchMode", c.launchMode, 0.0);
        patchOrCreateValue("LaunchQuantisation", c.launchQuantisation, 0.0);
        patchOrCreateValue("VelocityAmount", c.velocityAmount, 0.0);
        if (auto* legato = child(x, "Legato"))
        {
            if (legato->getStringAttribute("Value").equalsIgnoreCase("true") != c.legato) setValueAttr(legato, c.legato ? "true" : "false");
        }
        else if (c.legato)
            setValueAttr(x->createNewChildElement("Legato"), "true");
        patchScale(*x, c.scaleRoot, c.scaleName, "IsInKey", c.inKey);
        if (auto* signature = at(x, "TimeSignature/TimeSignatures/RemoteableTimeSignature"))
        {
            if (auto* numerator = child(signature, "Numerator")) { if (numerator->getIntAttribute("Value") != c.timeSigNumerator) setNumber(numerator, c.timeSigNumerator); }
            if (auto* denominator = child(signature, "Denominator")) { if (denominator->getIntAttribute("Value") != c.timeSigDenominator) setNumber(denominator, c.timeSigDenominator); }
        }
    }
    if (c.kind == model::Clip::Kind::Midi)
    {
        // Rebase expression XML on the immutable clip source before applying authored lanes. This also
        // removes a newly added lane after Save -> Undo -> Save, while retaining unknown original metadata.
        const auto* currentLists = at(x, "Notes/PerNoteEventStore/EventLists");
        if (c.noteExpressionsEdited || (currentLists && currentLists->getNumChildElements() > 0))
        {
            auto original = c.sourceXml ? juce::XmlDocument::parse(juce::String::fromUTF8(c.sourceXml->c_str())) : nullptr;
            if (auto* notes = child(x, "Notes"))
            {
                const auto* sourceStore = original ? at(original.get(), "Notes/PerNoteEventStore") : nullptr;
                auto* existing = child(notes, "PerNoteEventStore");
                if (sourceStore)
                {
                    if (! existing || existing->toString() != sourceStore->toString())
                    { if (existing) notes->removeChildElement(existing, true); notes->addChildElement(new XmlElement(*sourceStore)); }
                }
                else if (existing) notes->removeChildElement(existing, true);
            }
        }
        setNotesXml(x, c.notes, c.noteExpressionsEdited);
        if (c.stripSourceEnvelopes && c.noteExpressions.empty())
            if (auto* notes = child(x, "Notes"))
                if (auto* lists = at(notes, "PerNoteEventStore/EventLists")) lists->deleteAllChildElements();
        if (c.noteExpressionsEdited)
        {
            auto* notes = child(x, "Notes");
            if (notes)
            {
                auto* store = child(notes, "PerNoteEventStore"); if (! store) store = notes->createNewChildElement("PerNoteEventStore");
                auto* lists = child(store, "EventLists"); if (! lists) lists = store->createNewChildElement("EventLists");
                int index = 0;
                for (const auto* list : lists->getChildIterator()) index = std::max(index, list->getIntAttribute("Id", -1) + 1);
                for (const auto& expression : c.noteExpressions)
                {
                    if (std::none_of(c.notes.begin(), c.notes.end(), [&](const auto& note) { return note.noteId == expression.noteId; })) continue;
                    XmlElement* list = nullptr;
                    for (auto* candidate : lists->getChildWithTagNameIterator("PerNoteEventList"))
                        if (candidate->getIntAttribute("NoteId", -1) == expression.noteId && candidate->getIntAttribute("CC", -999) == expression.cc) { list = candidate; break; }
                    if (list && ! expression.edited) continue;
                    if (! list) { list = lists->createNewChildElement("PerNoteEventList"); list->setAttribute("Id", index++); }
                    list->setAttribute("NoteId", expression.noteId); list->setAttribute("CC", expression.cc);
                    auto* events = child(list, "Events"); if (! events) events = list->createNewChildElement("Events");
                    events->deleteAllChildElements();
                    for (const auto& point : expression.points)
                    {
                        auto* event = events->createNewChildElement("PerNoteEvent");
                        event->setAttribute("TimeOffset", num(point.time)); event->setAttribute("Value", num(point.value));
                        event->setAttribute("CurveControl1X", num(point.x1)); event->setAttribute("CurveControl1Y", num(point.y1));
                        event->setAttribute("CurveControl2X", num(point.x2)); event->setAttribute("CurveControl2Y", num(point.y2));
                    }
                }
            }
        }
    }
    else
    {
        setValueAttr(child(x, "IsWarped"), c.warped ? "true" : "false");
        // Existing elements are always rewritten; a missing one is created only for a non-default value.
        auto patchOrCreate = [&](const char* tag, double value, double defaultValue) {
            if (auto* element = child(x, tag)) setNumber(element, value);
            else if (std::fabs(value - defaultValue) > 1e-9) setNumber(x->createNewChildElement(tag), value);
        };
        patchOrCreate("WarpMode", (double) (int) c.warpMode, 0.0);
        patchOrCreate("PitchCoarse", (double) c.pitchCoarse, 0.0);
        patchOrCreate("PitchFine", c.pitchFine, 0.0);
        patchOrCreate("SampleVolume", c.gain, 1.0);
        // Warp-mode settings: patch existing elements when they differ; create missing ones only for non-default values.
        const struct { const char* tag; double value, defaultValue; } settings[] = {
            {"TransientResolution", (double) c.transientResolution, 6.0}, {"TransientLoopMode", (double) c.transientLoopMode, 2.0},
            {"TransientEnvelope", c.transientEnvelope, 100.0}, {"GranularityTones", c.granularityTones, 30.0},
            {"GranularityTexture", c.granularityTexture, 65.0}, {"FluctuationTexture", c.fluctuationTexture, 25.0},
            {"ComplexProFormants", c.complexProFormants, 100.0}, {"ComplexProEnvelope", c.complexProEnvelope, 128.0}};
        for (const auto& setting : settings)
        {
            auto* element = child(x, setting.tag);
            if (element != nullptr)
            {
                if (std::fabs(element->getDoubleAttribute("Value") - setting.value) > 1e-9)
                    setNumber(element, setting.value);
            }
            else if (std::fabs(setting.value - setting.defaultValue) > 1e-9)
                setNumber(x->createNewChildElement(setting.tag), setting.value);
        }
        // Sample box switches: patch existing elements; create missing ones only for non-default values.
        for (const auto& [tag, value, defaultValue] : std::initializer_list<std::tuple<const char*, bool, bool>>{
                 {"Fade", c.clipFade, true}, {"Ram", c.ram, false}, {"HiQ", c.hiQ, true}})
        {
            if (auto* element = child(x, tag))
            { if (element->getStringAttribute("Value").equalsIgnoreCase("true") != value) setValueAttr(element, value ? "true" : "false"); }
            else if (value != defaultValue)
                setValueAttr(x->createNewChildElement(tag), value ? "true" : "false");
        }
        // Fades: patch the existing <Fades>; author it (in Live's field order) only when a fade was set and the clip has none.
        if (auto* fades = child(x, "Fades"))
        {
            auto patchLength = [&](const char* tag, double value) {
                auto* element = child(fades, tag);
                if (! element && std::abs(value) > 1e-9) element = fades->createNewChildElement(tag);
                if (element && std::fabs(element->getDoubleAttribute("Value") - value) > 1e-9) setNumber(element, value);
            };
            auto patchFlag = [&](const char* tag, bool value) {
                if (auto* element = child(fades, tag))
                    if (element->getStringAttribute("Value").equalsIgnoreCase("true") != value) setValueAttr(element, value ? "true" : "false");
            };
            patchLength("FadeInLength", c.fadeIn);
            patchLength("FadeOutLength", c.fadeOut);
            patchLength("FadeInCurveSkew", c.fadeInCurve);
            patchLength("FadeOutCurveSkew", c.fadeOutCurve);
            patchFlag("IsDefaultFadeIn", c.fadeInDefault);
            patchFlag("IsDefaultFadeOut", c.fadeOutDefault);
        }
        else if (c.fadeIn > 0.0 || c.fadeOut > 0.0 || ! c.fadeInDefault || ! c.fadeOutDefault)
        {
            auto* newFades = new XmlElement("Fades");
            auto add = [&](const char* tag, const juce::String& value) { newFades->createNewChildElement(tag)->setAttribute("Value", value); };
            add("FadeInLength", num(c.fadeIn));
            add("FadeOutLength", num(c.fadeOut));
            add("ClipFadesAreInitialized", "true");
            add("CrossfadeInState", "0");
            add("FadeInCurveSkew", num(c.fadeInCurve));
            add("FadeInCurveSlope", "0");
            add("FadeOutCurveSkew", num(c.fadeOutCurve));
            add("FadeOutCurveSlope", "0");
            add("IsDefaultFadeIn", c.fadeInDefault ? "true" : "false");
            add("IsDefaultFadeOut", c.fadeOutDefault ? "true" : "false");
            const auto index = [&] {
                int i = 0;
                for (auto* e : x->getChildIterator()) { if (e->hasTagName("PitchCoarse")) return i; ++i; }
                return -1;
            }();
            x->insertChildElement(newFades, index); // before PitchCoarse like Live; appended when the clip has no such element
        }
        auto* ref = at(x, "SampleRef/FileRef");
        const bool pathChanged = ref && child(ref, "Path") && child(ref, "Path")->getStringAttribute("Value").toStdString() != c.sample.absolutePath;
        if (pathChanged && c.sample.relinked) // LIB-6: the same media at a new place: only where it lives changes
            patchRelinkedFileRef(ref, c.sample);
        const bool sampleReplaced = pathChanged && ! c.sample.relinked;
        if (sampleReplaced)
        {
            setValueAttr(child(ref, "Path"), juce::String::fromUTF8(c.sample.absolutePath.c_str()));
            setValueAttr(child(ref, "RelativePath"), juce::String::fromUTF8(c.sample.relativePath.c_str()));
            setNumber(child(ref, "RelativePathType"), c.sample.relativePathType);
            setValueAttr(child(ref, "LivePackName"), "");
            setValueAttr(child(ref, "LivePackId"), "");
            const auto identity = fileIdentity(juce::File(juce::String::fromUTF8(c.sample.absolutePath.c_str()))); // LIB-6
            setNumber(child(ref, "OriginalFileSize"), (double) identity.size);
            setNumber(child(ref, "OriginalCrc"), identity.crc);
            setNumber(at(x, "SampleRef/DefaultDuration"), (double) c.lengthSamples);
            setNumber(at(x, "SampleRef/DefaultSampleRate"), c.sampleRate);
            setNumber(at(x, "SampleRef/LastModDate"), (double) identity.modDate);
            if (auto* context = at(x, "SampleRef/SourceContext")) context->deleteAllChildElements();
            if (! c.warped)
            {
                auto* markers = child(x, "WarpMarkers");
                if (! markers) markers = x->createNewChildElement("WarpMarkers");
                markers->deleteAllChildElements();
                // Live requires warp anchors even with Warp off. Discard the old sample's
                // transient map and provide a neutral map for the replacement source.
                const double seconds = c.sampleRate > 0 ? (double) c.lengthSamples / c.sampleRate : c.loop.loopEnd;
                for (int i = 0; i < 2; ++i)
                {
                    auto* marker = markers->createNewChildElement("WarpMarker");
                    marker->setAttribute("Id", i);
                    marker->setAttribute("SecTime", i == 0 ? 0 : seconds);
                    marker->setAttribute("BeatTime", i == 0 ? 0 : seconds * 2);
                }
                if (auto* onsets = child(x, "Onsets")) onsets->deleteAllChildElements();
            }
        }
        if (! c.warpMarkers.empty() && (! sampleReplaced || c.warped))
        {
            auto* markers = child(x, "WarpMarkers");
            bool changed = markers == nullptr;
            size_t index = 0;
            if (markers)
                for (const auto* marker : markers->getChildWithTagNameIterator("WarpMarker"))
                {
                    changed |= index >= c.warpMarkers.size();
                    if (index < c.warpMarkers.size())
                        changed |= std::fabs(marker->getDoubleAttribute("SecTime") - c.warpMarkers[index].seconds) > 1e-9
                                   || std::fabs(marker->getDoubleAttribute("BeatTime") - c.warpMarkers[index].beats) > 1e-9;
                    ++index;
                }
            changed |= index != c.warpMarkers.size();
            if (changed)
            {
                if (! markers) markers = x->createNewChildElement("WarpMarkers");
                markers->deleteAllChildElements();
                for (size_t i = 0; i < c.warpMarkers.size(); ++i)
                {
                    auto* marker = markers->createNewChildElement("WarpMarker");
                    marker->setAttribute("Id", (int) i);
                    marker->setAttribute("SecTime", num(c.warpMarkers[i].seconds));
                    marker->setAttribute("BeatTime", num(c.warpMarkers[i].beats));
                }
                setValueAttr(child(x, "MarkersGenerated"), "false");
            }
        }
    }
}

XmlElement* arrangementEvents(XmlElement* track)
{
    auto* chain = child(track, "DeviceChain");
    if (auto* e = at(chain, "MainSequencer/ClipTimeable/ArrangerAutomation/Events"))
        return e;
    return at(chain, "MainSequencer/Sample/ArrangerAutomation/Events");
}

// ---------------------------------------------------------------- tracks

void patchMixer(XmlElement* mixer, const model::Mixer& m)
{
    if (mixer == nullptr)
        return;
    auto target = [&](const char* name, int id) {
        if (auto* element = at(mixer, juce::String(name) + "/AutomationTarget"); element && id >= 0)
            if (element->getIntAttribute("Id", -1) != id) element->setAttribute("Id", id);
    };
    target("Volume", m.volumeTargetId); target("Pan", m.panTargetId); target("Speaker", m.speakerTargetId);
    setManual(child(mixer, "Volume"), m.volume);
    setManual(child(mixer, "Pan"), m.pan);
    setManual(child(mixer, "Speaker"), m.speakerOn ? 1.0 : 0.0);
    setValueAttr(child(mixer, "SoloSink"), m.solo ? "true" : "false");
    if (m.sendsEdited)
    {
        auto* sends = child(mixer, "Sends");
        if (! sends) sends = mixer->createNewChildElement("Sends");
        sends->deleteAllChildElementsWithTagName("TrackSendHolder");
        for (size_t i = 0; i < m.sends.size(); ++i)
        {
            auto holder = i < m.sendSourceXml.size() && m.sendSourceXml[i] ? juce::XmlDocument::parse(juce::String(*m.sendSourceXml[i])) : nullptr;
            if (! holder) holder = std::make_unique<XmlElement>("TrackSendHolder");
            holder->setAttribute("Id", (int) i);
            if (! child(holder.get(), "Send"))
            {
                auto* send = holder->createNewChildElement("Send");
                send->createNewChildElement("Manual")->setAttribute("Value", m.sends[i]);
                if (i < m.sendTargetIds.size() && m.sendTargetIds[i] >= 0)
                    send->createNewChildElement("AutomationTarget")->setAttribute("Id", m.sendTargetIds[i]);
            }
            sends->addChildElement(holder.release());
        }
    }
    if (auto* sends = child(mixer, "Sends"))
    {
        size_t i = 0;
        for (auto* holder : sends->getChildWithTagNameIterator("TrackSendHolder"))
        {
            if (i >= m.sends.size())
                break;
            if (auto* automation = at(holder, "Send/AutomationTarget"); automation && i < m.sendTargetIds.size() && m.sendTargetIds[i] >= 0)
                if (automation->getIntAttribute("Id", -1) != m.sendTargetIds[i]) automation->setAttribute("Id", m.sendTargetIds[i]);
            setManual(at(holder, "Send"), m.sends[i++]);
        }
    }
}

struct ClipPlan
{
    XmlElement* events = nullptr;
    std::vector<std::pair<XmlElement*, const model::Clip*>> patch;
    std::vector<std::unique_ptr<XmlElement>> add;
    std::vector<XmlElement*> remove;
    std::vector<XmlElement*> replaced;
};

// Clip elements of every arrangement, by track id and position, as they are in the file.
using ClipIndex = std::map<int, std::vector<XmlElement*>>;
using SessionIndex = std::map<std::pair<int, int>, XmlElement*>;

SessionIndex indexSessionClips(XmlElement& liveSet)
{
    SessionIndex out;
    if (auto* tracks = child(&liveSet, "Tracks"))
        for (auto* track : tracks->getChildIterator())
            if (auto* slots = at(track, "DeviceChain/MainSequencer/ClipSlotList"))
            {
                int i = 0;
                for (auto* slot : slots->getChildWithTagNameIterator("ClipSlot"))
                {
                    if (auto* value = at(slot, "ClipSlot/Value"))
                        for (auto* clip : value->getChildIterator())
                            if (clip->hasTagName("MidiClip") || clip->hasTagName("AudioClip"))
                                out[{track->getIntAttribute("Id"), i}] = clip;
                    ++i;
                }
            }
    return out;
}

XmlElement* clipTemplate(const model::Clip& clip, int ownTrack, const ClipIndex& index, const SessionIndex& sessions)
{
    const int track = clip.cloneOfTrackId >= 0 ? clip.cloneOfTrackId : ownTrack;
    if (clip.cloneOfSessionSlot >= 0)
    {
        const auto it = sessions.find({track, clip.cloneOfSessionSlot});
        return it == sessions.end() ? nullptr : it->second;
    }
    const auto it = index.find(track);
    return it != index.end() && clip.cloneOfXmlId >= 0 && (size_t) clip.cloneOfXmlId < it->second.size()
               ? it->second[(size_t) clip.cloneOfXmlId] : nullptr;
}

std::unique_ptr<XmlElement> retainedClip(const model::Clip& clip, int track, const ClipIndex& index,
                                        const SessionIndex& sessions)
{
    if (clip.sourceXml)
        return juce::XmlDocument::parse(juce::String::fromUTF8(clip.sourceXml->c_str()));
    if (auto* source = clipTemplate(clip, track, index, sessions))
        return std::make_unique<XmlElement>(*source);
    return nullptr;
}

XmlElement* savedClip(const model::Song& song, const model::Clip& clip, int track, int slot,
                      const ClipIndex& index, const SessionIndex& sessions)
{
    const auto found = song.savedClips.find(clip.uid);
    if (found == song.savedClips.end() || found->second.trackId != track || found->second.sessionSlot != slot)
        return nullptr;
    if (slot >= 0)
    {
        const auto existing = sessions.find({track, slot});
        return existing == sessions.end() ? nullptr : existing->second;
    }
    const auto existing = index.find(track);
    const int ordinal = found->second.ordinal;
    return existing != index.end() && ordinal >= 0 && (size_t) ordinal < existing->second.size()
               ? existing->second[(size_t) ordinal] : nullptr;
}

ClipIndex indexClips(XmlElement& liveSet)
{
    ClipIndex out;
    if (auto* tracksX = liveSet.getChildByName("Tracks"))
        for (auto* tx : tracksX->getChildIterator())
            if (auto* events = arrangementEvents(tx))
                for (auto* e : events->getChildIterator())
                    if (e->hasTagName("MidiClip") || e->hasTagName("AudioClip"))
                        out[tx->getIntAttribute("Id", -1)].push_back(e);
    return out;
}

// Patch only changed lanes: untouched event attributes (including curves) survive verbatim.
void patchEnvelopes(XmlElement* track, const std::vector<model::AutomationEnvelope>& envelopes, const char* holderTag, const char* envelopeTag)
{
    if (track == nullptr) return;
    auto* parent = at(track, juce::String(holderTag) + "/Envelopes");
    if (parent == nullptr)
    {
        if (envelopes.empty()) return;
        auto* holder = child(track, holderTag);
        if (holder == nullptr) holder = track->createNewChildElement(holderTag);
        parent = holder->createNewChildElement("Envelopes");
    }
    std::vector<XmlElement*> removed;
    for (auto* e : parent->getChildWithTagNameIterator(envelopeTag))
        if (auto* target = at(e, "EnvelopeTarget/PointeeId"))
        {
            const int id = target->getIntAttribute("Value", -1);
            if (std::none_of(envelopes.begin(), envelopes.end(), [id](const auto& env) { return env.targetId == id; }))
                removed.push_back(e);
        }
    for (auto* e : removed) parent->removeChildElement(e, true);
    int nextId = 0;
    for (auto* e : parent->getChildIterator()) nextId = std::max(nextId, e->getIntAttribute("Id") + 1);
    for (const auto& env : envelopes)
    {
        XmlElement* target = nullptr;
        for (auto* e : parent->getChildIterator())
            if (auto* id = at(e, "EnvelopeTarget/PointeeId"))
                if (id->getIntAttribute("Value", -1) == env.targetId) { target = e; break; }
        if (target == nullptr)
        {
            target = parent->createNewChildElement(envelopeTag);
            target->setAttribute("Id", nextId++);
            target->createNewChildElement("EnvelopeTarget")->createNewChildElement("PointeeId")->setAttribute("Value", env.targetId);
            auto* automation = target->createNewChildElement("Automation");
            automation->createNewChildElement("Events");
            if (juce::String(envelopeTag) == "ClipEnvelope")
            {
                auto* transform = automation->createNewChildElement("AutomationTransformViewState");
                transform->createNewChildElement("IsTransformPending")->setAttribute("Value", "false");
                transform->createNewChildElement("TimeAndValueTransforms");
                target->createNewChildElement("LoopSlot")->createNewChildElement("Value");
                auto* scroller = target->createNewChildElement("ScrollerTimePreserver");
                scroller->createNewChildElement("LeftTime")->setAttribute("Value", "0");
                scroller->createNewChildElement("RightTime")->setAttribute("Value", "0");
            }
        }
        auto* automation = child(target, "Automation");
        if (automation == nullptr) automation = target->createNewChildElement("Automation");
        auto* events = child(automation, "Events");
        if (events == nullptr) events = automation->createNewChildElement("Events");
        std::vector<XmlElement*> old;
        for (auto* e : events->getChildIterator()) old.push_back(e);
        auto valueOf = [](const XmlElement* e) {
            return e->hasTagName("BoolEvent") ? (e->getBoolAttribute("Value") ? 1.0 : 0.0) : e->getDoubleAttribute("Value");
        };
        std::stable_sort(old.begin(), old.end(), [](const auto* a, const auto* b) { return a->getDoubleAttribute("Time") < b->getDoubleAttribute("Time"); });
        // UI-76: a curve edited on a breakpoint that kept its time and value is a change too.
        auto curveMatches = [](const XmlElement* e, const model::AutomationPoint& p) {
            return std::abs(e->getDoubleAttribute("CurveControl1X", 0.5) - p.x1) < 1e-9 && std::abs(e->getDoubleAttribute("CurveControl1Y", 0.5) - p.y1) < 1e-9
                && std::abs(e->getDoubleAttribute("CurveControl2X", 0.5) - p.x2) < 1e-9 && std::abs(e->getDoubleAttribute("CurveControl2Y", 0.5) - p.y2) < 1e-9;
        };
        bool equal = old.size() == env.points.size();
        for (size_t i = 0; equal && i < old.size(); ++i)
            equal = std::abs(old[i]->getDoubleAttribute("Time") - env.points[i].time) < 1e-12 && std::abs(valueOf(old[i]) - env.points[i].value) < 1e-12
                 && (env.eventType != "FloatEvent" || curveMatches(old[i], env.points[i]));
        if (equal) continue;
        std::vector<std::unique_ptr<XmlElement>> replacements;
        for (size_t i = 0; i < env.points.size(); ++i)
        {
            const auto& p = env.points[i];
            const auto found = std::find_if(old.begin(), old.end(), [&](const XmlElement* e) {
                return std::abs(e->getDoubleAttribute("Time") - p.time) < 1e-12 && std::abs(valueOf(e) - p.value) < 1e-12;
            });
            auto e = found != old.end() ? std::make_unique<XmlElement>(**found)
                                       : std::make_unique<XmlElement>(juce::String(env.eventType));
            e->setAttribute("Id", (int) i);
            e->setAttribute("Time", num(p.time));
            e->setAttribute("Value", env.eventType == "BoolEvent" ? juce::String(p.value >= 0.5 ? "true" : "false") : num(p.value));
            if (env.eventType == "FloatEvent" && (found == old.end() || p.curved() || e->hasAttribute("CurveControl1X")))
            {
                e->setAttribute("CurveControl1X", num(p.x1));
                e->setAttribute("CurveControl1Y", num(p.y1));
                e->setAttribute("CurveControl2X", num(p.x2));
                e->setAttribute("CurveControl2Y", num(p.y2));
            }
            replacements.push_back(std::move(e));
        }
        events->deleteAllChildElements();
        for (auto& e : replacements) events->addChildElement(e.release());
    }
}

// Brings the <Tracks> list in line with the model: new tracks (groups) come from their authored XML, removed groups
// disappear and the order follows the model. When nothing changed the elements are left exactly as they are.
void reconcileTracks(XmlElement& tracksX, const model::Song& song, AlsSaveResult& result)
{
    std::map<int, XmlElement*> byId;
    std::vector<int> current, desired;
    for (auto* tx : tracksX.getChildIterator())
    {
        const int id = tx->getIntAttribute("Id", -1);
        byId[id] = tx;
        current.push_back(id);
    }
    std::vector<const model::Track*> wanted;
    for (const auto& t : song.tracks) wanted.push_back(&t);
    for (const auto& t : song.returns) wanted.push_back(&t);
    for (const auto* t : wanted) desired.push_back(t->id);
    auto tagFor = [](model::TrackKind kind) {
        switch (kind)
        {
            case model::TrackKind::Midi: return "MidiTrack";
            case model::TrackKind::Audio: return "AudioTrack";
            case model::TrackKind::Group: return "GroupTrack";
            case model::TrackKind::Return: return "ReturnTrack";
            case model::TrackKind::Main: return "MainTrack";
        }
        return "AudioTrack";
    };
    const bool typesMatch = std::all_of(wanted.begin(), wanted.end(), [&](const auto* track) {
        const auto found = byId.find(track->id); return found != byId.end() && found->second->hasTagName(tagFor(track->kind));
    });
    if (current == desired && typesMatch) return;

    std::vector<std::unique_ptr<XmlElement>> ordered;
    std::set<int> kept;
    for (const auto* t : wanted)
    {
        const auto found = byId.find(t->id);
        if (found != byId.end() && found->second->hasTagName(tagFor(t->kind)))
        {
            tracksX.removeChildElement(found->second, false);
            ordered.emplace_back(found->second);
            kept.insert(t->id);
            continue;
        }
        auto fresh = t->sourceXml ? juce::XmlDocument::parse(juce::String(*t->sourceXml)) : nullptr;
        if (! fresh)
        {
            result.error = "No XML template for the new track " + t->name;
            return;
        }
        fresh->setAttribute("Id", t->id);
        ordered.push_back(std::move(fresh));
    }
    // Elements the model no longer has: removed group tracks go away, anything unknown to us stays at the end.
    std::vector<std::unique_ptr<XmlElement>> leftovers;
    for (auto& [id, element] : byId)
        if (! kept.count(id) && element->getTagName() != "GroupTrack" && element->getTagName() != "AudioTrack"
            && element->getTagName() != "MidiTrack" && element->getTagName() != "ReturnTrack" && tracksX.containsChildElement(element))
        {
            tracksX.removeChildElement(element, false);
            leftovers.emplace_back(element);
        }
    tracksX.deleteAllChildElements();
    for (auto& e : ordered) tracksX.addChildElement(e.release());
    for (auto& e : leftovers) tracksX.addChildElement(e.release());
}

void patchRoutingTarget(XmlElement* routing, const std::string& target)
{
    if (routing == nullptr) return;
    setValueAttr(child(routing, "Target"), juce::String::fromUTF8(target.c_str()));
    const bool group = target == "AudioOut/GroupTrack";
    if (auto* upper = child(routing, "UpperDisplayString"))
    {
        const auto old = upper->getStringAttribute("Value");
        if (group) upper->setAttribute("Value", "Group");
        else if (target == "AudioOut/Main") upper->setAttribute("Value", "Main");
        else if (target == "MidiOut/None") upper->setAttribute("Value", "No Output");
        else if (old == "Group") upper->setAttribute("Value", "Master");
    }
    if (auto* lower = child(routing, "LowerDisplayString"))
        if (group || target == "AudioOut/Main" || target == "MidiOut/None") lower->setAttribute("Value", "");
}

// The FreezeSequencer's ClipSlotList with one slot per scene (empty slots added like the reference writes them).
std::vector<XmlElement*> matchFreezeSlots(XmlElement& sequencer, size_t scenes)
{
    auto* list = child(&sequencer, "ClipSlotList");
    if (! list) list = sequencer.createNewChildElement("ClipSlotList");
    std::vector<XmlElement*> slots;
    for (auto* slot : list->getChildWithTagNameIterator("ClipSlot")) slots.push_back(slot);
    while (slots.size() > scenes)
    {
        list->removeChildElement(slots.back(), true);
        slots.pop_back();
    }
    while (slots.size() < scenes)
    {
        auto* slot = list->createNewChildElement("ClipSlot");
        slot->setAttribute("Id", (int) slots.size());
        slot->createNewChildElement("LomId")->setAttribute("Value", 0);
        slot->createNewChildElement("ClipSlot")->createNewChildElement("Value");
        slot->createNewChildElement("HasStop")->setAttribute("Value", "true");
        slots.push_back(slot);
    }
    return slots;
}

// ALS-16b: a Sonora freeze into the reference's FreezeSequencer: Session renders in the scene's slot, Arrangement renders
// under Sample/ArrangerAutomation/Events. False when a render has no clip XML (the track then stays unfrozen there).
bool writeFreezeSequencer(XmlElement& sequencer, const model::Track& t)
{
    std::vector<std::unique_ptr<XmlElement>> arrangement;
    for (const auto& clip : t.frozenArrangement)
    {
        auto audio = juce::XmlDocument::parse(juce::String(audioClipTemplate(clip)));
        if (! audio) return false;
        patchClip(audio.get(), clip);
        audio->setAttribute("Id", (int) arrangement.size());
        arrangement.push_back(std::move(audio));
    }
    const auto slots = matchFreezeSlots(sequencer, t.slots.size());
    for (size_t i = 0; i < slots.size(); ++i)
    {
        auto* value = at(slots[i], "ClipSlot/Value");
        if (! value) continue;
        value->deleteAllChildElements();
        if (i < t.frozenSlots.size() && t.frozenSlots[i].clip)
            if (auto audio = juce::XmlDocument::parse(juce::String(audioClipTemplate(*t.frozenSlots[i].clip))))
            {
                patchClip(audio.get(), *t.frozenSlots[i].clip);
                audio->setAttribute("Id", (int) i);
                value->addChildElement(audio.release());
            }
    }
    auto* sample = child(&sequencer, "Sample");
    if (! sample) sample = sequencer.createNewChildElement("Sample");
    auto* automation = child(sample, "ArrangerAutomation");
    if (! automation) automation = sample->createNewChildElement("ArrangerAutomation");
    auto* events = child(automation, "Events");
    if (! events)
    {
        events = new XmlElement("Events");
        automation->insertChildElement(events, 0); // before AutomationTransformViewState, as the reference orders them
    }
    events->deleteAllChildElements();
    for (auto& audio : arrangement) events->addChildElement(audio.release());
    return true;
}

void patchTrackMixerAndDevices(XmlElement* x, const model::Track& t)
{
    if (auto* color = child(x, "Color"); color && color->getIntAttribute("Value") != t.colorIndex)
        setNumber(color, t.colorIndex);
    if (auto* unfolded = child(x, "TrackUnfolded")) // a group opened or closed in Sonora
        if (unfolded->getStringAttribute("Value").equalsIgnoreCase("true") == t.folded)
            setValueAttr(unfolded, t.folded ? "false" : "true");
    if (t.laneHeight > 0) // UI-57 view state
        if (auto* lanes = at(x, "DeviceChain/AutomationLanes/AutomationLanes"))
            if (auto* first = lanes->getFirstChildElement())
                if (auto* height = child(first, "LaneHeight"); height && height->getIntAttribute("Value") != t.laneHeight)
                    setNumber(height, t.laneHeight);
    if (auto* width = at(x, "DeviceChain/Mixer/ViewStateSessionTrackWidth"); width && t.sessionWidth > 0 && width->getIntAttribute("Value") != t.sessionWidth)
        setNumber(width, t.sessionWidth);
    if (t.kind != model::TrackKind::Main)
        if (auto* parent = child(x, "TrackGroupId"))
            if (parent->getIntAttribute("Value", -1) != t.groupId)
                setNumber(parent, t.groupId);
    if (auto* name = child(x, "Name"))
    {
        const auto user = child(name, "UserName") ? child(name, "UserName")->getStringAttribute("Value") : juce::String();
        const auto effective = child(name, "EffectiveName") ? child(name, "EffectiveName")->getStringAttribute("Value") : juce::String();
        const auto userName = t.nameIsAutomatic ? std::string{} : t.name;
        if ((user.toStdString() != userName || (t.nameIsAutomatic && effective.toStdString() != t.name)) && t.kind != model::TrackKind::Main)
        {
            setValueAttr(child(name, "UserName"), juce::String::fromUTF8(userName.c_str()));
            setValueAttr(child(name, "EffectiveName"), juce::String::fromUTF8(t.name.c_str()));
        }
    }
    if (auto* oldSonora = child(x, "SonoraTrack")) x->removeChildElement(oldSonora, true);
    if (t.hidden || t.deactivated)
    {
        auto* sonora = x->createNewChildElement("SonoraTrack");
        sonora->setAttribute("Version", 1);
        if (t.hidden) sonora->setAttribute("Hidden", "true");
        if (t.deactivated) sonora->setAttribute("Deactivated", "true");
    }
    if (auto* oldFreeze = child(x, "SonoraFreeze")) x->removeChildElement(oldFreeze, true);
    // ALS-16b: a freeze made in Sonora is written the reference's way too (Freeze = true, the renders in FreezeSequencer),
    // so the reference opens the track frozen; the reference's own freeze stays as the file has it. The FreezeSequencer's
    // slot list always matches the scenes (the reference refuses a "Slot count mismatch").
    bool frozenForReference = t.frozen && t.frozenInFile;
    // Only MIDI and audio tracks: Main keeps FreezeSequencer/AudioSequencer, returns an empty sequencer (ALS_FORMAT).
    if (auto* sequencer = x->hasTagName("MidiTrack") || x->hasTagName("AudioTrack") ? at(x, "DeviceChain/FreezeSequencer") : nullptr;
        sequencer != nullptr && child(sequencer, "ClipSlotList") != nullptr)
    {
        if (t.frozen && ! t.frozenInFile) frozenForReference = writeFreezeSequencer(*sequencer, t);
        else matchFreezeSlots(*sequencer, t.slots.size());
    }
    if (auto* liveFreeze = child(x, "Freeze"))
        if (liveFreeze->getStringAttribute("Value") != (frozenForReference ? "true" : "false"))
            liveFreeze->setAttribute("Value", frozenForReference ? "true" : "false");
    // Every track the reference froze in ~400 real-world sets has PostProcessFreezeClips 2 (0 on the others); with 0 the
    // reference ignores Freeze = true and plays the original track.
    if (t.frozen && ! t.frozenInFile && frozenForReference)
        if (auto* post = child(x, "PostProcessFreezeClips")) post->setAttribute("Value", 2);
    if (t.frozen && ! t.frozenInFile)
    {
        auto* freeze = x->createNewChildElement("SonoraFreeze");
        freeze->setAttribute("Version", 1);
        auto writeRender = [&](const model::Clip& clip, int scene) {
            auto* render = freeze->createNewChildElement("Render");
            render->setAttribute("Scene", scene);
            auto audio = juce::XmlDocument::parse(juce::String(audioClipTemplate(clip)));
            if (audio) { patchClip(audio.get(), clip); render->addChildElement(audio.release()); }
        };
        for (const auto& clip : t.frozenArrangement) writeRender(clip, -1);
        for (size_t i = 0; i < t.frozenSlots.size(); ++i) if (t.frozenSlots[i].clip) writeRender(*t.frozenSlots[i].clip, (int) i);
    }
    patchEnvelopes(x, t.automation, "AutomationEnvelopes", "AutomationEnvelope");
    auto* chain = child(x, "DeviceChain");
    if (! chain) return;
    if (t.outputRoutingEdited)
        patchRoutingTarget(child(chain, "AudioOutputRouting"), t.outputRouting);
    patchMixer(child(chain, "Mixer"), t.mixer);
    if (t.midiControllersEdited)
        if (auto* seq = child(chain, "MainSequencer"))
        {
            auto* controllers = child(seq, "MidiControllers");
            const bool any = std::any_of(t.midiControllerTargets.begin(), t.midiControllerTargets.end(), [](int id) { return id >= 0; });
            if (! any && ! t.midiControllersPresent)
            { if (controllers) seq->removeChildElement(controllers, true); }
            else
            {
                if (! controllers) controllers = seq->createNewChildElement("MidiControllers");
                for (int index = 0; index < model::midiControllerTargetCount; ++index)
                {
                    const auto tag = "ControllerTargets." + juce::String(index);
                    auto* target = child(controllers, tag.toRawUTF8());
                    const int id = t.midiControllerTargets[(size_t) index];
                    if (id < 0) { if (target) controllers->removeChildElement(target, true); continue; }
                    if (! target)
                    {
                        target = controllers->createNewChildElement(tag);
                        target->createNewChildElement("LockEnvelope")->setAttribute("Value", "0");
                    }
                    target->setAttribute("Id", id);
                }
            }
        }
    if (t.kind == model::TrackKind::Audio || t.kind == model::TrackKind::Midi)
    {
        if (t.takeCounterAdvanced)
            if (auto* seq = child(chain, "MainSequencer"))
            {
                auto* recorder = child(seq, "Recorder");
                if (! recorder)
                {
                    recorder = seq->createNewChildElement("Recorder");
                    recorder->createNewChildElement("IsArmed")->setAttribute("Value", "false");
                }
                auto* counter = child(recorder, "TakeCounter");
                if (! counter) counter = recorder->createNewChildElement("TakeCounter");
                setNumber(counter, t.recorderTakeCounter);
            }
        const char* tag = t.kind == model::TrackKind::Midi ? "MidiInputRouting" : "AudioInputRouting";
        auto* input = child(chain, tag);
        if (! t.inputRoutingPresent && ! t.inputRoutingEdited) { if (input) chain->removeChildElement(input, true); }
        else if (input || t.inputRoutingEdited)
        {
            if (! input) input = chain->createNewChildElement(tag);
            for (const auto& [key, value] : std::initializer_list<std::pair<const char*, const std::string&>>{
                     {"Target", t.inputRouting}, {"UpperDisplayString", t.inputUpperDisplay}, {"LowerDisplayString", t.inputLowerDisplay}})
            {
                auto* field = child(input, key);
                if (! field && t.inputRoutingEdited) field = input->createNewChildElement(key);
                setValueAttr(field, juce::String::fromUTF8(value.c_str()));
            }
        }
        if (auto* sequencer = child(chain, "MainSequencer"))
        {
            auto* monitor = child(sequencer, "MonitoringEnum");
            if (! t.monitoringPresent && ! t.monitoringEdited) { if (monitor) sequencer->removeChildElement(monitor, true); }
            else if (monitor || t.monitoringEdited)
            {
                if (! monitor) monitor = sequencer->createNewChildElement("MonitoringEnum");
                setNumber(monitor, t.monitoring);
            }
        }
    }
    if (auto* devices = at(chain, "DeviceChain/Devices"))
    {
        std::vector<XmlElement*> old;
        for (auto* dx : devices->getChildIterator()) old.push_back(dx);
        std::vector<std::unique_ptr<XmlElement>> ordered;
        for (const auto& device : t.devices)
        {
            const auto found = std::find_if(old.begin(), old.end(), [&](const auto* dx) {
                return dx->getIntAttribute("Id", -1) == device.id && dx->getTagName().toStdString() == device.type;
            });
            auto dx = found != old.end() ? std::make_unique<XmlElement>(**found) : newDeviceElement(device);
            if (! dx) continue; // validated before patching
            dx->setAttribute("Id", device.id);
            patchDevice(dx.get(), device);
            dropTrackLevelMacroMappings(*dx);
            ordered.push_back(std::move(dx));
        }
        devices->deleteAllChildElements();
        for (auto& dx : ordered) devices->addChildElement(dx.release());
    }
}

// Decides what happens to the clip elements of one track. Clones are made here, from the untouched
// original elements, before anything is removed (a clip may move to another track).
ClipPlan planClips(XmlElement* x, const model::Track& t, const model::Song& song, const ClipIndex& index,
                   const SessionIndex& sessions, AlsSaveResult& stats)
{
    ClipPlan plan;
    plan.events = arrangementEvents(x);
    if (plan.events == nullptr)
    {
        if (! t.arrangementClips.empty()) stats.error = "No arrangement container for track " + t.name;
        return plan;
    }

    std::vector<XmlElement*> own;
    int maxId = 0;
    for (auto* e : plan.events->getChildIterator())
        if (e->hasTagName("MidiClip") || e->hasTagName("AudioClip"))
        {
            own.push_back(e);
            maxId = std::max(maxId, e->getIntAttribute("Id", 0));
        }

    for (const auto& c : t.arrangementClips)
    {
        auto retained = retainedClip(c, t.id, index, sessions);
        if (! retained)
        {
            stats.error = "No XML template for clip " + c.name + " on track " + t.name;
            return plan;
        }
        auto* existing = savedClip(song, c, t.id, -1, index, sessions);
        auto* target = retained.get();
        if (existing)
        {
            target->setAttribute("Id", existing->getStringAttribute("Id"));
            plan.replaced.push_back(existing);
            ++stats.clipsUpdated;
        }
        else
        {
            target->setAttribute("Id", ++maxId);
            ++stats.clipsAdded;
            // A fresh clip does not inherit the template's clip envelopes.
            if (c.envelopes.empty())
                if (auto* envs = at(target, "Envelopes/Envelopes")) envs->deleteAllChildElements();
        }
        plan.add.push_back(std::move(retained));
        plan.patch.push_back({target, &c});
    }
    for (auto* e : own)
        plan.remove.push_back(e);
    return plan;
}

// Build session plans before arrangement elements are removed: recording may clone either kind.
std::vector<ClipPlan> planSessionClips(XmlElement* x, const model::Track& track, const model::Song& song, const ClipIndex& index,
                                      const SessionIndex& sessions, AlsSaveResult& stats)
{
    std::vector<ClipPlan> plans;
    auto* seq = at(x, "DeviceChain/MainSequencer");
    if (seq == nullptr) return plans;
    auto* list = child(seq, "ClipSlotList");
    if (! list && track.slots.empty()) return plans;
    if (! list) list = seq->createNewChildElement("ClipSlotList");
    std::vector<XmlElement*> slots;
    for (auto* slot : list->getChildWithTagNameIterator("ClipSlot")) slots.push_back(slot);
    for (size_t i = 0; i < track.slots.size(); ++i)
    {
        XmlElement* slot = nullptr;
        if (i < slots.size()) slot = slots[i];
        else
        {
            slot = list->createNewChildElement("ClipSlot");
            slot->setAttribute("Id", (int) i);
            slot->createNewChildElement("LomId")->setAttribute("Value", 0);
            slot->createNewChildElement("ClipSlot")->createNewChildElement("Value");
            slot->createNewChildElement("HasStop")->setAttribute("Value", "true");
            slot->createNewChildElement("NeedRefreeze")->setAttribute("Value", "true");
            slots.push_back(slot);
        }
        auto* value = at(slot, "ClipSlot/Value");
        if (! value) continue;
        ClipPlan plan;
        plan.events = value;
        XmlElement* existing = nullptr;
        for (auto* c : value->getChildIterator())
            if (c->hasTagName("MidiClip") || c->hasTagName("AudioClip")) { existing = c; break; }
        const auto& clip = track.slots[i].clip;
        if (clip)
        {
            auto retained = retainedClip(*clip, track.id, index, sessions);
            if (! retained)
            {
                stats.error = "No XML template for session clip " + clip->name + " on track " + track.name;
                return plans;
            }
            auto* target = retained.get();
            if (auto* saved = savedClip(song, *clip, track.id, (int) i, index, sessions))
            {
                target->setAttribute("Id", saved->getStringAttribute("Id"));
                plan.replaced.push_back(saved);
                ++stats.clipsUpdated;
            }
            else
            {
                target->setAttribute("Id", (int) i);
                if (clip->envelopes.empty())
                    if (auto* envs = at(target, "Envelopes/Envelopes")) envs->deleteAllChildElements();
                ++stats.clipsAdded;
            }
            plan.patch.push_back({target, &*clip});
            plan.add.push_back(std::move(retained));
            if (existing) plan.remove.push_back(existing);
        }
        else if (existing) plan.remove.push_back(existing);
        plans.push_back(std::move(plan));
    }
    ClipPlan trim;
    trim.events = list;
    for (size_t i = track.slots.size(); i < slots.size(); ++i) trim.remove.push_back(slots[i]);
    if (! trim.remove.empty()) plans.push_back(std::move(trim));
    return plans;
}

// For each scene of the model, the row it has in the file (-1: inserted since). Scenes are matched by their XML Id; the
// ones without (appended by recording) take the remaining rows in order.
std::vector<int> sceneRows(const XmlElement& liveSet, const model::Song& song)
{
    std::vector<int> ids, rows(song.scenes.size(), -1);
    if (const auto* scenes = liveSet.getChildByName("Scenes"))
        for (const auto* e : scenes->getChildWithTagNameIterator("Scene")) ids.push_back(e->getIntAttribute("Id", -1));
    std::vector<char> taken(ids.size(), 0);
    for (size_t i = 0; i < rows.size(); ++i)
        for (size_t j = 0; j < ids.size() && song.scenes[i].xmlId >= 0; ++j)
            if (! taken[j] && ids[j] == song.scenes[i].xmlId) { rows[i] = (int) j; taken[j] = 1; break; }
    size_t next = 0;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        if (song.scenes[i].xmlId >= 0) continue;
        while (next < ids.size() && taken[next]) ++next;
        if (next < ids.size()) { rows[i] = (int) next; taken[next] = 1; }
    }
    return rows;
}

// Moves every track's slot elements (Session, freeze and group slots) to the row their scene has now, so clips, stop
// buttons and unknown slot data stay with their scene.
void alignSlotRows(XmlElement& element, const std::vector<int>& rows)
{
    if (! element.hasTagName("ClipSlotList") && ! element.hasTagName("Slots"))
    {
        for (auto* e : element.getChildIterator()) alignSlotRows(*e, rows);
        return;
    }
    std::vector<XmlElement*> old;
    for (auto* e : element.getChildIterator())
        if (e->hasTagName("ClipSlot") || e->hasTagName("GroupTrackSlot")) old.push_back(e);
    if (old.empty()) return; // return tracks have no slots
    const XmlElement pattern(*old.front());
    for (auto* e : old) element.removeChildElement(e, false);
    std::vector<char> used(old.size(), 0);
    for (size_t i = 0; i < rows.size(); ++i)
    {
        XmlElement* slot = nullptr;
        if (rows[i] >= 0 && (size_t) rows[i] < old.size()) { slot = old[(size_t) rows[i]]; used[(size_t) rows[i]] = 1; }
        else
        {
            slot = new XmlElement(pattern);
            if (auto* value = at(slot, "ClipSlot/Value")) value->deleteAllChildElements();
            if (auto* stop = child(slot, "HasStop")) setValueAttr(stop, "true");
        }
        slot->setAttribute("Id", (int) i);
        element.addChildElement(slot);
    }
    for (size_t i = 0; i < old.size(); ++i) if (! used[i]) delete old[i];
}

// True when no scene of the file changed its row (appending rows does not count).
bool sameSceneRows(const std::vector<int>& rows)
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i] >= 0 && rows[i] != (int) i) return false;
        else if (rows[i] < 0)
            for (size_t j = i + 1; j < rows.size(); ++j)
                if (rows[j] >= 0) return false;
    return true;
}

// A track the reference froze keeps its renders in the file, so a row inserted here needs its render written.
void writeInsertedFreezeRenders(XmlElement& x, const model::Track& t, const std::vector<int>& rows)
{
    if (! t.frozen || ! t.frozenInFile) return;
    auto* list = at(&x, "DeviceChain/FreezeSequencer/ClipSlotList");
    if (! list) return;
    size_t i = 0;
    for (auto* slot : list->getChildWithTagNameIterator("ClipSlot"))
    {
        if (i < rows.size() && rows[i] < 0 && i < t.frozenSlots.size() && t.frozenSlots[i].clip)
            if (auto* value = at(slot, "ClipSlot/Value"))
                if (auto audio = juce::XmlDocument::parse(juce::String(audioClipTemplate(*t.frozenSlots[i].clip))))
                {
                    patchClip(audio.get(), *t.frozenSlots[i].clip);
                    audio->setAttribute("Id", (int) i);
                    value->addChildElement(audio.release());
                }
        ++i;
    }
}

std::vector<std::pair<int, int>> patchScenesAndLocators(XmlElement& liveSet, const model::Song& song,
                                                        const std::vector<int>& rows)
{
    auto ensure = [](XmlElement* parent, const char* name) {
        auto* e = child(parent, name);
        return e ? e : parent->createNewChildElement(name);
    };
    auto* scenes = child(&liveSet, "Scenes");
    if (! scenes && ! song.scenes.empty()) scenes = liveSet.createNewChildElement("Scenes");
    if (scenes)
    {
        std::vector<XmlElement*> old;
        for (auto* e : scenes->getChildWithTagNameIterator("Scene")) old.push_back(e);
        std::set<int> ids;
        int nextId = 0;
        for (const auto* e : old)
        {
            ids.insert(e->getIntAttribute("Id", -1));
            nextId = std::max(nextId, e->getIntAttribute("Id", -1) + 1);
        }
        for (const auto& scene : song.scenes) nextId = std::max(nextId, scene.xmlId + 1);
        std::unique_ptr<XmlElement> pattern(old.empty() ? nullptr : new XmlElement(*old.front()));
        for (auto* e : old) scenes->removeChildElement(e, false);
        std::vector<char> used(old.size(), 0);
        for (size_t i = 0; i < song.scenes.size(); ++i)
        {
            const auto& scene = song.scenes[i];
            XmlElement* e = nullptr;
            if (i < rows.size() && rows[i] >= 0) { e = old[(size_t) rows[i]]; used[(size_t) rows[i]] = 1; scenes->addChildElement(e); }
            else
            {
                e = pattern ? new XmlElement(*pattern) : new XmlElement("Scene");
                e->setAttribute("Id", scene.xmlId >= 0 && ! ids.count(scene.xmlId) ? scene.xmlId : nextId++);
                ids.insert(e->getIntAttribute("Id"));
                scenes->addChildElement(e);
                setValueAttr(at(e, "FollowAction/FollowActionEnabled"), "false");
                setValueAttr(child(e, "IsTempoEnabled"), "false");
                // Nothing else of the scene it was copied from: no mapping, info text or time signature.
                if (auto* mapping = child(e, "KeyMidi")) e->removeChildElement(mapping, true);
                if (auto* note = child(e, "Annotation")) setValueAttr(note, "");
                if (auto* signature = child(e, "IsTimeSignatureEnabled")) setValueAttr(signature, "false");
            }
            setValueAttr(ensure(e, "Name"), juce::String::fromUTF8(scene.name.c_str()));
            if (child(e, "Color") || scene.colorIndex >= 0) setNumber(ensure(e, "Color"), scene.colorIndex);
            if (child(e, "IsTempoEnabled") || scene.tempo)
                setValueAttr(ensure(e, "IsTempoEnabled"), scene.tempo ? "true" : "false");
            if (scene.tempo) setNumber(ensure(e, "Tempo"), *scene.tempo);
        }
        for (size_t i = 0; i < old.size(); ++i) if (! used[i]) delete old[i];
    }
    // Locators are matched to their file elements by Id (UI-3b), so deleting or moving one never hands its XML
    // (mapping, unknown children) to another. Elements are re-ordered by time, as the reference writes them.
    std::vector<std::pair<int, int>> colours;
    auto* holder = child(&liveSet, "Locators");
    if (! holder && ! song.locators.empty()) holder = liveSet.createNewChildElement("Locators");
    auto* locators = holder ? child(holder, "Locators") : nullptr;
    if (! locators && holder && ! song.locators.empty()) locators = holder->createNewChildElement("Locators");
    if (locators)
    {
        std::map<int, XmlElement*> old;
        std::vector<XmlElement*> unmatched;
        int nextLocatorId = 0;
        for (auto* e : locators->getChildWithTagNameIterator("Locator"))
        {
            const int id = e->getIntAttribute("Id", -1);
            if (id < 0 || ! old.emplace(id, e).second) unmatched.push_back(e);
            nextLocatorId = std::max(nextLocatorId, id + 1);
        }
        for (const auto& locator : song.locators) nextLocatorId = std::max(nextLocatorId, locator.id + 1);
        std::vector<XmlElement*> ordered;
        for (const auto& locator : song.locators)
        {
            XmlElement* e = nullptr;
            if (const auto found = old.find(locator.id); locator.id >= 0 && found != old.end())
            {
                e = found->second;
                old.erase(found);
                locators->removeChildElement(e, false);
            }
            else
            {
                e = new XmlElement("Locator");
                e->setAttribute("Id", locator.id >= 0 && ! old.count(locator.id) ? locator.id : nextLocatorId++);
                e->createNewChildElement("LomId")->setAttribute("Value", 0);
                e->createNewChildElement("Time");
                e->createNewChildElement("Name");
                e->createNewChildElement("Annotation");
                e->createNewChildElement("IsSongStart");
            }
            setNumber(ensure(e, "Time"), locator.time);
            setValueAttr(ensure(e, "Name"), juce::String::fromUTF8(locator.name.c_str()));
            if (child(e, "Annotation") || ! locator.annotation.empty())
                setValueAttr(ensure(e, "Annotation"), juce::String::fromUTF8(locator.annotation.c_str()));
            setValueAttr(ensure(e, "IsSongStart"), locator.isSongStart ? "true" : "false");
            if (locator.colorIndex >= 0) colours.emplace_back(e->getIntAttribute("Id"), locator.colorIndex);
            ordered.push_back(e);
        }
        for (auto& [id, e] : old) locators->removeChildElement(e, true);
        for (auto* e : unmatched) locators->removeChildElement(e, true);
        for (auto* e : ordered) locators->addChildElement(e);
    }
    return colours;
}

// Locator colours are a Sonora extension: one <SonoraLocators> as the last child of LiveSet, which the reference
// ignores (docs/ALS_FORMAT.md). Written only when a locator has a colour.
void writeLocatorColours(XmlElement& liveSet, const std::vector<std::pair<int, int>>& colours)
{
    liveSet.deleteAllChildElementsWithTagName("SonoraLocators");
    if (colours.empty()) return;
    auto* sonora = liveSet.createNewChildElement("SonoraLocators");
    sonora->setAttribute("Version", 1);
    for (const auto& [id, colour] : colours)
    {
        auto* e = sonora->createNewChildElement("Locator");
        e->setAttribute("Id", id);
        e->setAttribute("Color", colour);
    }
}

void applyClipPlan(ClipPlan& plan, AlsSaveResult& stats)
{
    if (plan.events == nullptr)
        return;
    for (auto* e : plan.remove)
    {
        plan.events->removeChildElement(e, true);
        if (std::find(plan.replaced.begin(), plan.replaced.end(), e) == plan.replaced.end()) ++stats.clipsRemoved;
    }
    for (auto& e : plan.add)
        plan.events->addChildElement(e.release());
    for (auto& [e, c] : plan.patch)
        patchClip(e, *c);

    // Keep the elements in timeline order like Live writes them.
    juce::Array<XmlElement*> ordered;
    for (auto* e : plan.events->getChildIterator())
        ordered.add(e);
    std::stable_sort(ordered.begin(), ordered.end(), [](XmlElement* a, XmlElement* b) {
        return a->getDoubleAttribute("Time") < b->getDoubleAttribute("Time");
    });
    std::vector<XmlElement*> detached;
    for (auto* e : ordered)
    {
        plan.events->removeChildElement(e, false);
        detached.push_back(e);
    }
    for (auto* e : detached)
        plan.events->addChildElement(e);
}
// ENG-9b: take lanes have independent clip containers and retain unknown lane/clip metadata.
void patchTakeLanes(XmlElement& trackXml, const model::Track& track, AlsSaveResult& result)
{
    if (! track.takeLanesNeedPatch) return;
    auto replacement = track.takeLanesSourceXml ? juce::XmlDocument::parse(juce::String(*track.takeLanesSourceXml)) : nullptr;
    if (track.takeLanesSourceXml && (! replacement || ! replacement->hasTagName("TakeLanes")))
    { result.error = "Invalid retained take-lane container"; return; }
    if (! replacement && ! track.takeLanes.empty())
    {
        replacement = std::make_unique<XmlElement>("TakeLanes");
        replacement->createNewChildElement("TakeLanes");
        replacement->createNewChildElement("AreTakeLanesFolded")->setAttribute("Value", "true");
    }
    if (replacement)
    {
        auto* list = child(replacement.get(), "TakeLanes");
        if (! list) list = replacement->createNewChildElement("TakeLanes");
        for (auto* element = list->getFirstChildElement(); element;)
        {
            auto* next = element->getNextElement();
            if (element->hasTagName("TakeLane")) list->removeChildElement(element, true);
            element = next;
        }
        for (const auto& lane : track.takeLanes)
        {
            auto xml = lane.sourceXml ? juce::XmlDocument::parse(juce::String(*lane.sourceXml)) : std::make_unique<XmlElement>("TakeLane");
            if (! xml || ! xml->hasTagName("TakeLane")) { result.error = "Invalid take-lane template"; return; }
            xml->setAttribute("Id", lane.id);
            auto scalar = [&](const char* key, const juce::String& value) {
                auto* element = child(xml.get(), key);
                if (! element) element = xml->createNewChildElement(key);
                setValueAttr(element, value);
            };
            if (! lane.sourceXml)
            {
                scalar("LomId", "0"); scalar("IsContentSelectedInDocument", "false");
                xml->createNewChildElement("ArrangementClipsListWrapper")->setAttribute("LomId", 0);
            }
            scalar("Height", juce::String(lane.height)); scalar("Name", juce::String::fromUTF8(lane.name.c_str()));
            scalar("Annotation", juce::String::fromUTF8(lane.annotation.c_str())); scalar("Audition", lane.audition ? "true" : "false");
            auto* automation = child(xml.get(), "ClipAutomation");
            if (! automation)
            {
                automation = xml->createNewChildElement("ClipAutomation");
                auto* transform = automation->createNewChildElement("AutomationTransformViewState");
                transform->createNewChildElement("IsTransformPending")->setAttribute("Value", "false");
                transform->createNewChildElement("TimeAndValueTransforms");
            }
            auto* events = child(automation, "Events");
            if (! events) events = automation->createNewChildElement("Events");
            for (auto* element = events->getFirstChildElement(); element;)
            {
                auto* next = element->getNextElement();
                if (element->hasTagName("AudioClip") || element->hasTagName("MidiClip")) events->removeChildElement(element, true);
                element = next;
            }
            int id = 0;
            for (const auto& clip : lane.clips)
            {
                auto clipXml = clip.sourceXml ? juce::XmlDocument::parse(juce::String(*clip.sourceXml)) : nullptr;
                if (! clipXml || ! clipXml->hasTagName(clip.kind == model::Clip::Kind::Audio ? "AudioClip" : "MidiClip"))
                { result.error = "No retained XML for take clip " + clip.name; return; }
                if (! lane.sourceXml) clipXml->setAttribute("Id", id++);
                patchClip(clipXml.get(), clip);
                events->addChildElement(clipXml.release());
            }
            list->addChildElement(xml.release());
        }
    }
    if (auto* old = child(&trackXml, "TakeLanes")) trackXml.removeChildElement(old, true);
    if (replacement) trackXml.addChildElement(replacement.release());
}
} // namespace

namespace
{
// UI-57: the view state goes back into the elements it was read from; a set without them keeps none.
void patchView(XmlElement& liveSet, const model::Song::View& view)
{
    const auto point = [](XmlElement* e, int x, int y) {
        if (e == nullptr) return;
        if (e->getIntAttribute("X") != -x) e->setAttribute("X", -x);
        if (e->getIntAttribute("Y") != -y) e->setAttribute("Y", -y);
    };
    if (auto* navigator = child(&liveSet, "SequencerNavigator"))
    {
        if (auto* zoom = at(navigator, "BeatTimeHelper/CurrentZoom"); zoom && view.beatsPerPixel > 0.0
            && std::fabs(zoom->getDoubleAttribute("Value") - view.beatsPerPixel) > 1e-12 * std::max(1.0, view.beatsPerPixel))
            zoom->setAttribute("Value", num(view.beatsPerPixel));
        point(child(navigator, "ScrollerPos"), view.arrangementScrollX, view.arrangementScrollY);
    }
    point(child(&liveSet, "SessionScrollPos"), view.sessionScrollX, view.sessionScrollY);
    if (auto* selected = child(&liveSet, "SelectedDocumentViewInMainWindow"); selected && (selected->getIntAttribute("Value") == 1) != view.sessionVisible)
        setNumber(selected, view.sessionVisible ? 1 : 0);
    setValueAttr(child(&liveSet, "ViewStateMainWindowClipDetailOpen"), view.clipDetailOpen ? "true" : "false");
    setValueAttr(child(&liveSet, "ViewStateMainWindowDeviceDetailOpen"), view.deviceDetailOpen ? "true" : "false");
}

bool holdsTag(const XmlElement& e, const char* tag)
{
    if (e.hasTagName(tag)) return true;
    for (auto* c : e.getChildIterator())
        if (holdsTag(*c, tag)) return true;
    return false;
}

// The reference parses device XML with the schema the header declares and rejects a 12.4 class (the Auto Filter,
// AutoFilter2) under an older header, so a Live 12 set that holds one is written with the 12.4 header parity_probe's sets
// open with (docs/PARITY.md). Live 11 headers are left alone: the browser inserts the legacy device there
// (model::insertedDeviceTag).
void raiseSchemaForNewDevices(XmlElement& root)
{
    const auto minor = root.getStringAttribute("MinorVersion");
    if (! minor.startsWith("12.0_") || minor.fromFirstOccurrenceOf("_", false, false).getIntValue() >= 12402) return;
    if (! holdsTag(root, "AutoFilter2")) return;
    root.setAttribute("MinorVersion", "12.0_12402");
    root.setAttribute("SchemaChangeCount", "1");
}
} // namespace

AlsSaveResult patchAlsDom(const model::Song& song, XmlElement& root)
{
    AlsSaveResult r;
    auto* liveSet = root.getChildByName("LiveSet");
    if (liveSet == nullptr)
    {
        r.error = "Not a Live Set (no <LiveSet>)";
        return r;
    }
    // Ids for elements created while patching (PLG-22 sidechain sections), after every id the set or the model uses.
    int pointeeCounter = std::max(1, song.nextPointeeId);
    if (auto* next = child(liveSet, "NextPointeeId")) pointeeCounter = std::max(pointeeCounter, next->getIntAttribute("Value"));
    const int firstCreatedPointee = pointeeCounter;
    newPointeeIds = &pointeeCounter;
    struct Reset { ~Reset() { newPointeeIds = nullptr; } } resetPointees;

    const auto rows = sceneRows(*liveSet, song);
    if (auto* tracksX = liveSet->getChildByName("Tracks"))
    {
        reconcileTracks(*tracksX, song, r);
        if (! r.error.empty()) return r;
        std::map<int, XmlElement*> byId;
        for (auto* tx : tracksX->getChildIterator())
            byId[tx->getIntAttribute("Id", -1)] = tx;
        auto validateDevices = [&](XmlElement* tx, const model::Track& track) {
            auto* list = at(tx, "DeviceChain/DeviceChain/Devices");
            for (const auto& device : track.devices)
            {
                bool found = false;
                if (list)
                    for (auto* dx : list->getChildIterator())
                        found |= dx->getIntAttribute("Id", -1) == device.id && dx->getTagName().toStdString() == device.type;
                if ((! found && newDeviceElement(device) == nullptr) || (! list && ! track.devices.empty()))
                    r.error = "No XML template/container for device " + device.displayName;
            }
        };
        for (const auto& track : song.tracks) validateDevices(byId[track.id], track);
        for (const auto& track : song.returns) validateDevices(byId[track.id], track);
        auto* main = child(liveSet, "MainTrack");
        if (! main) main = child(liveSet, "MasterTrack");
        validateDevices(main, song.main);
        if (! r.error.empty()) return r;
        const auto index = indexClips(*liveSet);
        const auto sessions = indexSessionClips(*liveSet);
        if (! sameSceneRows(rows)) alignSlotRows(*liveSet, rows); // after the clip indices, which address the file as it was

        // Phase 1: everything that needs the untouched elements (clones). Phase 2: change the file.
        std::vector<ClipPlan> plans;
        for (const auto& t : song.tracks)
            if (byId.count(t.id))
            {
                patchTrackMixerAndDevices(byId[t.id], t);
                writeInsertedFreezeRenders(*byId[t.id], t, rows);
                patchTakeLanes(*byId[t.id], t, r);
                plans.push_back(planClips(byId[t.id], t, song, index, sessions, r));
                auto sessionPlans = planSessionClips(byId[t.id], t, song, index, sessions, r);
                for (auto& plan : sessionPlans) plans.push_back(std::move(plan));
            }
        if (! r.error.empty()) return r;
        for (const auto& t : song.returns)
            if (byId.count(t.id))
                patchTrackMixerAndDevices(byId[t.id], t);
        for (auto& plan : plans)
            applyClipPlan(plan, r);
    }

    const auto locatorColours = patchScenesAndLocators(*liveSet, song, rows);
    if (song.pointeeIdsAllocated)
    {
        if (auto* next = child(liveSet, "NextPointeeId"))
        {
            if (song.nextPointeeId > next->getIntAttribute("Value")) setNumber(next, song.nextPointeeId);
        }
        else liveSet->createNewChildElement("NextPointeeId")->setAttribute("Value", song.nextPointeeId);
    }

    if (pointeeCounter > firstCreatedPointee) // created elements took ids: the set's counter moves past them
    {
        if (auto* next = child(liveSet, "NextPointeeId")) { if (pointeeCounter > next->getIntAttribute("Value")) setNumber(next, pointeeCounter); }
        else liveSet->createNewChildElement("NextPointeeId")->setAttribute("Value", pointeeCounter);
    }

    patchScale(*liveSet, song.scaleRoot, song.scaleName, "InKey", song.inKey);

    if (child(liveSet, "GlobalQuantisation") || song.globalQuantisation != 4)
    {
        auto* quantisation = child(liveSet, "GlobalQuantisation");
        if (! quantisation) quantisation = liveSet->createNewChildElement("GlobalQuantisation");
        setNumber(quantisation, song.globalQuantisation);
    }

    auto* mainX = liveSet->getChildByName("MainTrack");
    if (mainX == nullptr)
        mainX = liveSet->getChildByName("MasterTrack");
    if (mainX != nullptr)
    {
        patchTrackMixerAndDevices(mainX, song.main);
        setManual(at(mainX, "DeviceChain/Mixer/Tempo"), song.tempo);
        setManual(at(mainX, "DeviceChain/Mixer/TimeSignature"), model::encodeTimeSignature(song.timeSigNumerator, song.timeSigDenominator));
    }

    if (song.sendsPreEdited)
    {
        auto* pre = child(liveSet, "SendsPre");
        if (! pre) pre = liveSet->createNewChildElement("SendsPre");
        pre->deleteAllChildElementsWithTagName("SendPreBool");
        for (size_t i = 0; i < song.sendPreXml.size(); ++i)
            if (song.sendPreXml[i])
                if (auto value = juce::XmlDocument::parse(juce::String(*song.sendPreXml[i])))
                {
                    value->setAttribute("Id", (int) i); pre->addChildElement(value.release());
                }
    }
    if (auto* tr = liveSet->getChildByName("Transport"))
    {
        setValueAttr(child(tr, "LoopOn"), song.loopOn ? "true" : "false");
        setNumber(child(tr, "LoopStart"), song.loopStart);
        setNumber(child(tr, "LoopLength"), song.loopLength);
        for (const auto& [tag, enabled, present] : {std::tuple{"PunchIn", song.punchIn, song.punchInPresent},
                                                  std::tuple{"PunchOut", song.punchOut, song.punchOutPresent}})
        {
            auto* field = child(tr, tag);
            if (! present && ! song.punchEdited) { if (field) tr->removeChildElement(field, true); }
            else
            {
                if (! field) field = tr->createNewChildElement(tag);
                setValueAttr(field, enabled ? "true" : "false");
            }
        }
    }
    patchView(*liveSet, song.view);
    writeLocatorColours(*liveSet, locatorColours); // last, after every other LiveSet child
    raiseSchemaForNewDevices(root);
    r.ok = true;
    return r;
}

TrackDuplication prepareTrackDuplication(const model::Song& song, const std::vector<int>& selection)
{
    TrackDuplication result;
    std::vector<int> members;
    if (! model::groupableSelection(song, selection, members))
    { result.error = "Select audio, MIDI or group tracks with the same parent to duplicate"; return result; }
    auto root = readAlsDom(juce::File(song.patchSource()), result.error);
    if (! root) return result;
    auto patched = patchAlsDom(song, *root);
    if (! patched.ok) { result.error = patched.error; return result; }
    auto* list = at(root.get(), "LiveSet/Tracks");
    if (! list) { result.error = "No track container"; return result; }
    int nextTrack = song.main.id + 1;
    for (auto* element : list->getChildIterator()) nextTrack = std::max(nextTrack, element->getIntAttribute("Id", -1) + 1);
    std::map<int, int> tracks, targets;
    for (int index : members) tracks[song.tracks[(size_t) index].id] = nextTrack++;
    int nextTarget = std::max(1, song.nextPointeeId);
    auto isTarget = [](const XmlElement& e) {
        return isPointeeElement(e); // incl. a FreezeSequencer's VolumeModulationTarget... (they were copied unchanged)
    };
    std::function<void(const XmlElement&)> reserve = [&](const auto& e) {
        if (isTarget(e)) nextTarget = std::max(nextTarget, e.getIntAttribute("Id", -1) + 1);
        for (const auto* childElement : e.getChildIterator()) reserve(*childElement);
    };
    reserve(*root);
    std::vector<std::unique_ptr<XmlElement>> copies;
    for (int index : members)
    {
        const int id = song.tracks[(size_t) index].id;
        const auto* source = list->getChildByAttribute("Id", juce::String(id));
        if (! source) { result.error = "Missing source track for duplication"; return result; }
        copies.push_back(std::make_unique<XmlElement>(*source));
    }
    std::function<void(const XmlElement&)> allocate = [&](const auto& e) {
        if (isTarget(e) && e.getIntAttribute("Id", -1) >= 0)
            targets.try_emplace(e.getIntAttribute("Id"), nextTarget++);
        for (const auto* childElement : e.getChildIterator()) allocate(*childElement);
    };
    for (const auto& copy : copies) allocate(*copy);
    std::function<void(XmlElement&)> rebind = [&](auto& e) {
        if (isTarget(e))
            if (const auto found = targets.find(e.getIntAttribute("Id", -1)); found != targets.end()) e.setAttribute("Id", found->second);
        if (e.hasTagName("PointeeId"))
            if (const auto found = targets.find(e.getIntAttribute("Value", -1)); found != targets.end()) e.setAttribute("Value", found->second);
        if (e.hasTagName("TrackGroupId"))
            if (const auto found = tracks.find(e.getIntAttribute("Value", -1)); found != tracks.end()) e.setAttribute("Value", found->second);
        if (e.hasTagName("Target"))
        {
            const auto value = e.getStringAttribute("Value");
            const auto marker = value.indexOf("/Track.");
            if (marker >= 0)
            {
                const auto suffix = value.substring(marker + 7);
                const auto digits = suffix.initialSectionContainingOnly("0123456789");
                if (digits.isNotEmpty())
                    if (const auto found = tracks.find(digits.getIntValue()); found != tracks.end())
                        e.setAttribute("Value", value.substring(0, marker + 7) + juce::String(found->second) + suffix.substring(digits.length()));
            }
        }
        for (auto* childElement : e.getChildIterator()) rebind(*childElement);
    };
    std::map<int, std::shared_ptr<const std::string>> sources;
    for (size_t i = 0; i < copies.size(); ++i)
    {
        auto& copy = *copies[i];
        const int id = tracks.at(song.tracks[(size_t) members[i]].id);
        copy.setAttribute("Id", id);
        rebind(copy);
        sources[id] = std::make_shared<const std::string>(copy.toString().toStdString());
        list->addChildElement(copies[i].release());
    }
    auto loaded = parseAls(*root, song.sourcePath);
    if (! loaded) { result.error = loaded.error; return result; }
    for (auto& track : loaded.song->tracks)
        if (const auto found = sources.find(track.id); found != sources.end())
        { track.sourceXml = found->second; result.tracks.push_back(std::move(track)); }
    result.before = members.back() + 1;
    result.pointeeEnd = nextTarget;
    return result;
}

DeviceCopy prepareDeviceCopy(const model::Song& song, int trackIndex, int deviceId)
{
    DeviceCopy result;
    auto copies = prepareDeviceCopies(song, trackIndex, {deviceId}, result.error);
    return copies.empty() ? std::move(result) : std::move(copies.front());
}

std::vector<DeviceCopy> prepareDeviceCopies(const model::Song& song, int trackIndex, const std::vector<int>& deviceIds,
                                            std::string& error)
{
    error.clear();
    const auto* track = model::trackAt(song, trackIndex);
    if (! track || deviceIds.empty()) { error = "Missing source selection"; return {}; }
    auto root = readAlsDom(juce::File(song.patchSource()), error);
    if (! root) return {};
    if (auto patched = patchAlsDom(song, *root); ! patched.ok) { error = patched.error; return {}; }
    XmlElement* trackX = nullptr;
    if (track == &song.main)
    {
        trackX = at(root.get(), "LiveSet/MainTrack");
        if (! trackX) trackX = at(root.get(), "LiveSet/MasterTrack");
    }
    else if (auto* list = at(root.get(), "LiveSet/Tracks"))
        trackX = list->getChildByAttribute("Id", juce::String(track->id));
    int nextTarget = std::max(1, song.nextPointeeId);
    std::function<void(const XmlElement&)> reserve = [&](const auto& e) {
        if (isPointeeElement(e)) nextTarget = std::max(nextTarget, e.getIntAttribute("Id", -1) + 1);
        for (const auto* childElement : e.getChildIterator()) reserve(*childElement);
    };
    reserve(*root);
    std::vector<DeviceCopy> copies;
    int nextId = song.nextDeviceId;
    for (const auto& device : track->devices)
    {
        if (std::find(deviceIds.begin(), deviceIds.end(), device.id) == deviceIds.end()) continue;
        auto& result = copies.emplace_back();
        const XmlElement* sourceX = nullptr;
        if (auto* devices = trackX ? at(trackX, "DeviceChain/DeviceChain/Devices") : nullptr)
            for (auto* dx : devices->getChildIterator())
                if (dx->getIntAttribute("Id", -1) == device.id && dx->getTagName().toStdString() == device.type) sourceX = dx;
        if (! sourceX) { error = "Missing source device for the copy"; return {}; }

        XmlElement copy(*sourceX);
        std::map<int, int> targets;
        std::function<void(const XmlElement&)> allocate = [&](const auto& e) {
            if (isPointeeElement(e) && e.getIntAttribute("Id", -1) >= 0) targets.try_emplace(e.getIntAttribute("Id"), nextTarget++);
            for (const auto* childElement : e.getChildIterator()) allocate(*childElement);
        };
        allocate(copy);
        std::function<void(XmlElement&)> rebind = [&](auto& e) {
            if (isPointeeElement(e))
                if (const auto t = targets.find(e.getIntAttribute("Id", -1)); t != targets.end()) e.setAttribute("Id", t->second);
            if (e.hasTagName("PointeeId"))
                if (const auto t = targets.find(e.getIntAttribute("Value", -1)); t != targets.end()) e.setAttribute("Value", t->second);
            e.deleteAllChildElementsWithTagName("KeyMidi");
            for (auto* childElement : e.getChildIterator()) rebind(*childElement);
        };
        rebind(copy);
        copy.setAttribute("Id", nextId++);
        std::vector<std::string> warnings;
        result.device = readDeviceXml(copy, warnings);
        // The loader bases unparsed sample refs on the set's folder; the copy keeps the original's.
        std::function<void(model::Device&, const model::Device&)> base = [&](model::Device& d, const model::Device& original) {
            d.sourceDirectory = original.sourceDirectory;
            if (d.maxPatchPath.empty()) d.maxPatchPath = original.maxPatchPath;
            for (size_t i = 0; i < d.sampleParts.size() && i < original.sampleParts.size(); ++i)
                d.sampleParts[i].sample.sourceDirectory = original.sampleParts[i].sample.sourceDirectory;
            for (size_t c = 0; c < d.chains.size() && c < original.chains.size(); ++c)
                for (size_t i = 0; i < d.chains[c].devices.size() && i < original.chains[c].devices.size(); ++i)
                    base(d.chains[c].devices[i], original.chains[c].devices[i]);
        };
        base(result.device, device);
        result.pointeeEnd = nextTarget;
    }
    if (copies.size() != deviceIds.size()) { error = "The device selection changed"; return {}; }
    return copies;
}

void refreshClipIdentities(model::Song& song)
{
    std::string error;
    bool needsTemplates = false;
    for (const auto& track : song.tracks)
    {
        for (const auto& clip : track.arrangementClips) needsTemplates |= ! clip.sourceXml;
        for (const auto& slot : track.slots) if (slot.clip) needsTemplates |= ! slot.clip->sourceXml;
    }
    auto root = needsTemplates ? readAlsDom(juce::File(song.patchSource()), error) : nullptr;
    auto* liveSet = root ? root->getChildByName("LiveSet") : nullptr;
    const auto index = liveSet ? indexClips(*liveSet) : ClipIndex{};
    const auto sessions = liveSet ? indexSessionClips(*liveSet) : SessionIndex{};
    song.savedClips.clear();
    for (auto& t : song.tracks)
    {
        for (size_t slot = 0; slot < t.slots.size(); ++slot)
            if (auto& clip = t.slots[slot].clip)
            {
                clip->xmlId = (int) slot;
                clip->cloneOfXmlId = clip->cloneOfSessionSlot = clip->cloneOfTrackId = -1;
                song.savedClips[clip->uid] = {t.id, -1, (int) slot};
                if (! clip->sourceXml)
                    if (auto* saved = savedClip(song, *clip, t.id, (int) slot, index, sessions))
                        clip->sourceXml = std::make_shared<const std::string>(saved->toString().toStdString());
            }
        int ordinal = 0;
        for (auto& c : t.arrangementClips)
        {
            c.xmlId = ordinal++;
            c.cloneOfXmlId = c.cloneOfSessionSlot = -1;
            c.cloneOfTrackId = -1;
            song.savedClips[c.uid] = {t.id, c.xmlId, -1};
            if (! c.sourceXml)
                if (auto* saved = savedClip(song, c, t.id, -1, index, sessions))
                    c.sourceXml = std::make_shared<const std::string>(saved->toString().toStdString());
        }
    }
}

namespace
{
// keepCopied: references whose file was copied along with the project (same name and size already in the destination)
// stay project-relative instead of being anchored to the original absolute location.
void relocateFileRefs(XmlElement& root, const juce::File& base, const juce::File& destinationDirectory, bool keepCopied)
{
    if (base == destinationDirectory) return;
    if (root.hasTagName("FileRef"))
    {
        auto* relative = child(&root, "RelativePath");
        auto* type = child(&root, "RelativePathType");
        if (relative && type && (type->getIntAttribute("Value") == 3 || type->getIntAttribute("Value") == 1)) // ALS-18: 1 = relative to the set
        {
            const auto name = relative->getStringAttribute("Value");
            if (keepCopied && ! name.isEmpty())
            {
                const auto copied = destinationDirectory.getChildFile(name);
                const auto original = base.getChildFile(name);
                if (copied.existsAsFile() && original.existsAsFile() && copied.getSize() == original.getSize())
                    return; // the file travelled with the project: stay project-relative
            }
            auto file = base.getChildFile(name);
            if (! name.isEmpty() && ! file.existsAsFile())
            {
                const auto absolute = child(&root, "Path") ? child(&root, "Path")->getStringAttribute("Value") : juce::String{};
                if (juce::File::isAbsolutePath(absolute)) file = juce::File(absolute);
            }
            if (! name.isEmpty() && file.existsAsFile())
            {
                auto* path = child(&root, "Path");
                if (! path) path = root.createNewChildElement("Path");
                path->setAttribute("Value", file.getFullPathName());
                relative->setAttribute("Value", "");
                type->setAttribute("Value", 0);
            }
        }
    }
    for (auto* descendant : root.getChildIterator()) relocateFileRefs(*descendant, base, destinationDirectory, keepCopied);
}

// Copies `from/Samples/**` to `to/Samples/**`, skipping files that already exist with the same size.
void copyProjectSamples(const juce::File& from, const juce::File& to, AlsSaveResult& result)
{
    const auto source = from.getChildFile("Samples");
    if (! source.isDirectory() || from == to) return;
    for (const auto& file : source.findChildFiles(juce::File::findFiles, true))
    {
        if (file.getFileName().startsWith(".")) continue;
        const auto target = to.getChildFile(file.getRelativePathFrom(from));
        if (target.existsAsFile() && target.getSize() == file.getSize()) continue;
        if (! target.getParentDirectory().createDirectory() || ! file.copyFileTo(target))
        {
            ++result.samplesMissing;
            continue;
        }
        ++result.samplesCopied;
        result.bytesCopied += (std::uint64_t) file.getSize();
    }
}

// Collect All and Save: every sample reference that points outside `project` is copied into
// Samples/Imported and rewritten as a project-relative reference.
void collectSamples(XmlElement& root, const juce::File& project, const AlsSaveOptions& options, AlsSaveResult& result)
{
    if (root.hasTagName("SampleRef"))
        if (auto* ref = child(&root, "FileRef"))
        {
            auto* path = child(ref, "Path");
            auto* relative = child(ref, "RelativePath");
            auto* type = child(ref, "RelativePathType");
            const auto pack = child(ref, "LivePackName") ? child(ref, "LivePackName")->getStringAttribute("Value") : juce::String{};
            juce::File file;
            if (relative && type && type->getIntAttribute("Value") == 3 && relative->getStringAttribute("Value").isNotEmpty())
                file = project.getChildFile(relative->getStringAttribute("Value"));
            if (! file.existsAsFile() && path && juce::File::isAbsolutePath(path->getStringAttribute("Value")))
                file = juce::File(path->getStringAttribute("Value"));
            if (! file.existsAsFile())
                ++result.samplesMissing;
            else if (pack.isNotEmpty() && ! options.collectLivePackFiles)
            {
                // left in place: reproducible from the pack
            }
            else
            {
                juce::File target = file;
                if (! file.isAChildOf(project))
                {
                    const auto key = file.getFullPathName().toStdString();
                    if (const auto moved = result.movedSamples.find(key); moved != result.movedSamples.end())
                        target = juce::File(juce::String(moved->second));
                    else
                    {
                        const auto folder = project.getChildFile("Samples/Imported");
                        target = folder.getChildFile(file.getFileName());
                        if (target.existsAsFile() && target.getSize() != file.getSize())
                            target = folder.getNonexistentChildFile(file.getFileNameWithoutExtension(), file.getFileExtension(), false);
                        if (! target.existsAsFile())
                        {
                            if (! folder.createDirectory() || ! file.copyFileTo(target))
                            {
                                ++result.samplesMissing;
                                target = file;
                            }
                            else
                            {
                                ++result.samplesCopied;
                                result.bytesCopied += (std::uint64_t) file.getSize();
                            }
                        }
                        if (target != file)
                            result.movedSamples[key] = target.getFullPathName().toStdString();
                    }
                }
                if (target.isAChildOf(project))
                {
                    if (! path) path = ref->createNewChildElement("Path");
                    if (! relative) relative = ref->createNewChildElement("RelativePath");
                    if (! type) type = ref->createNewChildElement("RelativePathType");
                    path->setAttribute("Value", target.getFullPathName());
                    relative->setAttribute("Value", target.getRelativePathFrom(project).replaceCharacter('\\', '/'));
                    type->setAttribute("Value", 3);
                }
            }
        }
    for (auto* descendant : root.getChildIterator()) collectSamples(*descendant, project, options, result);
}

// ALS-18: the reference app (12.4.6, its Log.txt) resolves a RelativePathType 3 reference only from a project folder (one
// holding "Ableton Project Info") and does not fall back to Path, so every sample of a set saved anywhere else is "could not be
// opened". Type 1 is relative to the set's own folder wherever that is, and falls back to Path when the relative one fails.
// Sonora keeps a project-relative reference as type 3 in memory; on writing, a reference whose file is found from the set's
// folder becomes type 1 (same RelativePath, so the folder stays movable in both apps) unless the folder is a Live project.
// Path follows the file: a recording saved into a new project still named the Untitled scratch project it was made in.
void anchorSetRelativeRefs(XmlElement& root, const juce::File& folder, bool liveProject)
{
    if (root.hasTagName("FileRef"))
    {
        auto* relative = child(&root, "RelativePath");
        auto* type = child(&root, "RelativePathType");
        const int kind = type ? type->getIntAttribute("Value") : 0;
        if (relative && (kind == 1 || kind == 3) && relative->getStringAttribute("Value").isNotEmpty())
        {
            const auto file = folder.getChildFile(relative->getStringAttribute("Value"));
            if (file.existsAsFile())
            {
                if (kind == 3 && ! liveProject) type->setAttribute("Value", 1);
                auto* path = child(&root, "Path");
                if (! path) path = root.createNewChildElement("Path");
                if (path->getStringAttribute("Value") != file.getFullPathName()) path->setAttribute("Value", file.getFullPathName()); // a String: Path may hold a relative text
            }
        }
    }
    for (auto* descendant : root.getChildIterator()) anchorSetRelativeRefs(*descendant, folder, liveProject);
}

void relocateSamples(const model::Song& song, XmlElement& root, const juce::File& destination, bool keepCopied)
{
    auto* liveSet = child(&root, "LiveSet");
    if (! liveSet) return;
    const auto fallback = juce::File(song.sourcePath).getParentDirectory();
    const auto directory = destination.getParentDirectory();
    const auto clips = indexClips(*liveSet);
    const auto sessions = indexSessionClips(*liveSet);
    for (const auto& track : song.tracks)
    {
        if (const auto found = clips.find(track.id); found != clips.end())
            for (size_t i = 0; i < track.arrangementClips.size() && i < found->second.size(); ++i)
            {
                const auto& origin = track.arrangementClips[i].sample.sourceDirectory;
                relocateFileRefs(*found->second[i], origin.empty() ? fallback : juce::File(origin), directory, keepCopied);
            }
        for (size_t slot = 0; slot < track.slots.size(); ++slot)
            if (track.slots[slot].clip)
                if (const auto found = sessions.find({track.id, (int) slot}); found != sessions.end())
                {
                    const auto& origin = track.slots[slot].clip->sample.sourceDirectory;
                    relocateFileRefs(*found->second, origin.empty() ? fallback : juce::File(origin), directory, keepCopied);
                }
    }
    auto devices = [&](XmlElement* xml, const model::Track& track) {
        if (auto* list = at(xml, "DeviceChain/DeviceChain/Devices"))
        {
            size_t i = 0;
            for (auto* device : list->getChildIterator())
            {
                if (i >= track.devices.size()) break;
                const auto& origin = track.devices[i++].sourceDirectory;
                relocateFileRefs(*device, origin.empty() ? fallback : juce::File(origin), directory, keepCopied);
            }
        }
    };
    if (auto* tracks = child(liveSet, "Tracks"))
        for (auto* xml : tracks->getChildIterator())
        {
            for (const auto& track : song.tracks) if (track.id == xml->getIntAttribute("Id"))
            {
                devices(xml, track);
                if (auto* freeze = child(xml, "SonoraFreeze"))
                    relocateFileRefs(*freeze, fallback, directory, keepCopied);
                if (auto* lanes = at(xml, "TakeLanes/TakeLanes"))
                    for (auto* laneXml : lanes->getChildWithTagNameIterator("TakeLane"))
                        for (const auto& lane : track.takeLanes)
                            if (lane.id == laneXml->getIntAttribute("Id"))
                                if (auto* events = at(laneXml, "ClipAutomation/Events"))
                                {
                                    size_t ordinal = 0;
                                    for (auto* clip : events->getChildIterator())
                                        if (clip->hasTagName("AudioClip") || clip->hasTagName("MidiClip"))
                                        {
                                            if (ordinal >= lane.clips.size()) break;
                                            const auto& origin = lane.clips[ordinal++].sample.sourceDirectory;
                                            relocateFileRefs(*clip, origin.empty() ? fallback : juce::File(origin), directory, keepCopied);
                                        }
                                }
            }
            for (const auto& track : song.returns) if (track.id == xml->getIntAttribute("Id")) devices(xml, track);
        }
    auto* main = child(liveSet, "MainTrack");
    devices(main ? main : child(liveSet, "MasterTrack"), song.main);
}
} // namespace

bool writeAlsDom(const juce::XmlElement& root, const juce::File& destination, std::string& error)
{
    juce::XmlElement::TextFormat format;
    format.newLineChars = "\n";
    format.lineWrapLength = 100000; // never wrap attribute lists: Live writes one element per line
    auto compatible = liveCompatibleCopy(root); // ALS-15: what the reference app can open (LiveCompat.h)
    if (rackBranchesNeedRepair(compatible ? *compatible : root)) // ALS-15d: rack chains saved by 0.1.28 and earlier
    {
        if (! compatible) compatible = std::make_unique<juce::XmlElement>(root);
        repairRackBranches(*compatible);
    }
    const auto text = (compatible ? *compatible : root).toString(format);
    juce::TemporaryFile temp(destination);
    {
        std::unique_ptr<juce::FileOutputStream> file(temp.getFile().createOutputStream());
        if (file == nullptr)
        {
            error = "Cannot write " + destination.getFullPathName().toStdString();
            return false;
        }
        bool written = false;
        if (destination.hasFileExtension("xml"))
        {
            written = file->write(text.toRawUTF8(), text.getNumBytesAsUTF8());
        }
        else
        {
            // Level 3: a 43 MB set takes 0.26 s instead of 1.5 s at level 9 for a file ~8% larger (level 6: 0.65 s, +1%).
            juce::GZIPCompressorOutputStream gz(*file, 3, 15 + 16); // +16 = gzip header (what .als files are)
            written = gz.write(text.toRawUTF8(), text.getNumBytesAsUTF8());
            gz.flush();
        }
        file->flush();
        if (! written || file->getStatus().failed())
        {
            error = "Could not finish writing " + destination.getFullPathName().toStdString();
            return false;
        }
    }
    if (! temp.overwriteTargetFileWithTemporary())
    {
        error = "Could not replace " + destination.getFullPathName().toStdString();
        return false;
    }
    return true;
}

AlsSaveResult saveAls(const model::Song& song, const juce::File& destination, bool portableReferences)
{
    AlsSaveOptions options;
    options.portableReferences = portableReferences;
    return saveAls(song, destination, options);
}

AlsSaveResult saveAls(const model::Song& song, const juce::File& destination, const AlsSaveOptions& options)
{
    AlsSaveResult r;
    // The XML the model was read from (a recovered set's recovery copy, PRJ-4) and the set's own file.
    const juce::File source(juce::String::fromUTF8(song.patchSource().c_str()));
    const juce::File document(juce::String::fromUTF8(song.sourcePath.c_str()));
    std::string error;
    auto root = readAlsDom(source, error);
    if (root == nullptr)
    {
        r.error = "Cannot read the original set to patch: " + error;
        return r;
    }
    r = patchAlsDom(song, *root);
    if (! r.ok)
        return r;
    const auto project = destination.getParentDirectory();
    if (options.copyProjectSamples) copyProjectSamples(document.getParentDirectory(), project, r);
    if (options.portableReferences || options.copyProjectSamples || options.collectAll) relocateSamples(song, *root, destination, options.copyProjectSamples);
    if (options.collectAll) collectSamples(*root, project, options, r);
    anchorSetRelativeRefs(*root, project, project.getChildFile("Ableton Project Info").isDirectory()); // ALS-18

    if (destination == document && (destination == source || document.existsAsFile()))
    {
        // Never overwrite the only copy: keep a timestamped backup next to it (like Live's Backup folder).
        const auto backupDir = document.getParentDirectory().getChildFile("Backup");
        const auto stamp = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
        const auto backup = backupDir.getNonexistentChildFile(document.getFileNameWithoutExtension() + " [" + stamp + "]",
                                                             document.getFileExtension());
        if (! backupDir.createDirectory() || ! document.copyFileTo(backup))
        {
            r.ok = false;
            r.error = "Could not create a backup of " + document.getFullPathName().toStdString();
            return r;
        }
    }

    if (! writeAlsDom(*root, destination, r.error))
        r.ok = false;
    return r;
}

} // namespace sonora::io
