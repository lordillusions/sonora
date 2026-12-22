#include "devices/native/SonoraMasterPresets.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>

namespace sonora::devices
{
namespace
{
using M = SonoraMaster;
using Params = std::map<std::string, double>; // one element's parameters as the file gives them

struct Module
{
    const char* element; // the name in the file
    int module;
    const char* prefix;
    const char* folder;  // its preset folder, without " Presets"
};
constexpr Module kModules[]{
    {"Equalizer", M::Eq, "Eq", "EQ"},           {"Dynamics", M::Dyn, "Dyn", "Dynamics"},
    {"Stabilizer", M::Stab, "Stab", "Stabilizer"}, {"Clarity", M::Clar, "Clar", "Clarity"},
    {"Impact", M::Imp, "Imp", "Impact"},        {"Low End Focus", M::Lef, "Lef", "Low End Focus"},
    {"Exciter", M::Exc, "Exc", "Exciter"},      {"Stereo Imager", M::Img, "Img", "Imager"},
    {"Maximizer", M::Max, "Max", "Maximizer"}};

const Module* moduleFor(const std::string& element)
{
    for (const auto& m : kModules)
        if (element == m.element) return &m;
    return nullptr;
}

struct Writer
{
    SonoraMaster& d;
    const Params& p;
    std::string prefix;
    std::vector<std::string>& notes;
    std::string label;

    std::optional<double> get(const std::string& key) const
    {
        const auto it = p.find(key);
        return it == p.end() ? std::nullopt : std::optional<double>(it->second);
    }
    double get(const std::string& key, double fallback) const { return get(key).value_or(fallback); }
    bool on(const std::string& key, bool fallback = false) const { return get(key, fallback ? 1.0 : 0.0) >= 0.5; }
    void set(const std::string& id, double value)
    {
        const int index = d.find(prefix + id);
        if (index < 0) return;
        const auto& info = d.parameters()[(size_t) index];
        d.setParameter(index, std::clamp((float) value, info.minValue, info.maxValue));
    }
    void note(const std::string& text)
    {
        const auto line = label + ": " + text;
        if (std::find(notes.begin(), notes.end(), line) == notes.end()) notes.push_back(line);
    }
    // Controls every module of the reference has and Sonora Master does not.
    void common(const char* processing, const char* autoGain = "Auto Gain Enable")
    {
        if (get(processing, 0) >= 0.5) note("mid/side or transient/sustain processing is not available, applied to the whole signal");
        if (autoGain && on(autoGain)) note("auto gain is not available");
    }
};

// Every parameter of a module back to its default, the switch excluded.
void resetModule(SonoraMaster& d, int module)
{
    const int first = d.firstParameter(module), count = d.parameterCount(module);
    for (int i = first + 1; i < first + count; ++i) d.setParameter(i, d.parameters()[(size_t) i].defaultValue);
}

// Multiband modules: crossover k (1..3) exists when "Band k Active" is set; the region above crossover k is band k+1.
// A band's values count from 1 ("Band 1 Amount" is the lowest band) but its switches count from 0 ("Band 0 Bypass"):
// measured on the reference, where "Band 1 Bypass" leaves the lowest band working.
struct Bands
{
    int count = 1;
    double cutoff[3]{};
    int source[4]{1, 1, 1, 1}; // the file's band number of each region
};
Bands bandsOf(const Writer& w, const double defaults[3])
{
    Bands b;
    for (int k = 1; k <= 3; ++k)
    {
        if (! w.on("Band " + std::to_string(k) + " Active")) continue;
        b.cutoff[b.count - 1] = w.get("Crossover Cutoff " + std::to_string(k), defaults[k - 1]);
        b.source[b.count] = k + 1;
        ++b.count;
    }
    return b;
}
bool bandBypassed(const Writer& w, int sourceBand) { return w.on("Band " + std::to_string(sourceBand - 1) + " Bypass"); }
void writeSplits(Writer& w, const Bands& b, const double defaults[3])
{
    w.set("Bands", b.count);
    for (int i = 0; i < 3; ++i) w.set("X" + std::to_string(i + 1), i < b.count - 1 ? b.cutoff[i] : defaults[i]);
}

void equalizer(Writer& w)
{
    constexpr double hz[]{100, 240, 540, 1200, 2700, 5500, 10000, 16000}, q[]{12, .707, .707, .707, .707, .707, 12, .707};
    constexpr int shape[]{1, 0, 0, 0, 0, 0, 2, 14};
    const int processing = (int) std::lround(w.get("Processing Mode", 0)); // 0 stereo, 1 mid/side, 2 left/right
    w.set("Mode", processing == 1 ? 1 : processing == 2 ? 2 : 0);
    if (processing > 2) w.note("this channel mode is not available, applied in stereo");
    w.set("Scale", w.get("Gain Scaling Amount", 100) * 0.01);
    if (w.get("EQ Mode", 0) >= 0.5) w.note("linear-phase mode is not available, the analog mode is used (MAS-10f)");
    if (w.on("Auto Gain Enable")) w.note("auto gain is not available");
    int slot = 0, dropped = 0;
    const auto band = [&](const std::string& stem, int n, int channel) {
        const auto key = [&](const char* tail) { return stem + "Band " + std::to_string(n) + " " + tail; };
        // A band processes when it is enabled and visible; the first set is visible unless the file says otherwise.
        if (! w.on(key("Enable")) || ! w.on(key("Visible"), true)) return;
        if (slot >= 8) { ++dropped; return; }
        const auto id = [&](const char* tail) { return std::to_string(slot + 1) + tail; };
        int s = (int) std::lround(w.get(key("Shape"), shape[n - 1]));
        if (s > 16)
        {
            constexpr int nearest[]{0, 1, 2, 5, 6}; // the surgical shapes
            s = nearest[std::clamp(s - 17, 0, 4)];
            w.note("surgical band shapes use the nearest shape (MAS-10f)");
        }
        w.set(id("On"), 1);
        w.set(id("Shape"), s);
        w.set(id("Hz"), w.get(key("Frequency"), hz[n - 1]));
        w.set(id("Gain"), w.get(key("Gain"), 0));
        w.set(id("Q"), w.get(key("Q"), q[n - 1]));
        w.set(id("Ch"), channel);
        ++slot;
    };
    // With mid/side or left/right the first set of bands is mid (left), the "Aux" set side (right).
    for (int n = 1; n <= 8; ++n) band("", n, processing == 0 ? 0 : 1);
    if (processing != 0)
        for (int n = 1; n <= 8; ++n) band("Aux: ", n, 2);
    if (dropped > 0) w.note(std::to_string(dropped) + " of its bands do not fit the eight bands");
}

void dynamics(Writer& w)
{
    constexpr double splits[]{140, 2000, 10000};
    const auto bands = bandsOf(w, splits);
    writeSplits(w, bands, splits);
    w.set("Detector", w.get("Detection Method", 0));
    w.set("Look", w.get("Lookahead", 1));
    w.set("Filter", w.get("Sidechain Filter Mode", 0));
    w.set("FilterHz", w.get("Sidechain HPF", 200));
    w.set("Slope", w.get("Sidechain Slope", 1));
    w.set("Thrust", w.get("Sidechain Thrust", 0) * 0.01);
    w.set("Gain", w.get("Global Gain", 0));
    w.set("Mix", w.get("Global Mix", 100) * 0.01);
    w.set("Auto", w.on("Auto Gain Compensation") || w.on("Auto Gain Enable"));
    w.common("Processing Mode", nullptr);
    if (w.get("Crossover Type", 2) < 1.5 && bands.count > 1 && w.get("Crossover Type", 2) >= 0.5)
        w.note("the linear-phase crossover is not available (MAS-10g)");
    for (int i = 0; i < bands.count; ++i)
    {
        const auto key = [&](const char* tail) { return "Band " + std::to_string(bands.source[i]) + " " + tail; };
        const auto id = [&](const char* tail) { return std::to_string(i + 1) + tail; };
        w.set(id("Thresh"), w.get(key("Comp Threshold"), -12));
        w.set(id("Ratio"), w.get(key("Comp Ratio"), 2));
        w.set(id("LimThresh"), w.get(key("Lim Threshold"), 0));
        w.set(id("LimRatio"), w.get(key("Lim Ratio"), 10));
        w.set(id("Knee"), w.get(key("Comp Soft Knee"), 10));
        w.set(id("Attack"), w.get(key("Comp Attack"), 20));
        w.set(id("Release"), w.get(key("Comp Release"), 60));
        w.set(id("Gain"), w.get(key("Gain"), 0));
        w.set(id("Mix"), w.get(key("Mix"), 100) * 0.01);
        w.set(id("Bypass"), bandBypassed(w, bands.source[i]));
    }
}

void stabilizer(Writer& w)
{
    w.set("Mode", w.get("Mode", 0));
    // The reference's target curves are its own; Sonora has five of its own. The nearest by intent, and said so.
    const int target = (int) std::lround(w.get("Target", 0));
    w.set("Target", 0);
    if (target != 0) w.note("its target curve (number " + std::to_string(target) + ") is replaced by Balanced (MAS-11c)");
    w.set("Amount", w.get("Amount", 0) * 0.01);
    w.set("Speed", w.get("Speed", 50) * 0.01);
    w.set("Smoothing", w.get("FreqSmoothing", 50) * 0.01);
    w.set("Flattening", w.get("FlatteningAmountForShapeMode", 70) * 0.01);
    w.set("Sensitivity", w.get("CutModeSensitivity", 30) * 0.01);
    w.set("CutSpeed", w.get("CutModeSpeed", 100) * 0.01);
    w.set("Low", w.get("LFStrength", 100) * 0.01);
    w.set("Mid", w.get("MFStrength", 100) * 0.01);
    w.set("High", w.get("HFStrength", 100) * 0.01);
    if (w.on("TameTransients")) w.note("Tame Transients is not available (MAS-10c)");
    w.common("ProcessingMode");
}

void clarity(Writer& w)
{
    w.set("Amount", w.get("Amount", 0) * 0.01);
    w.set("Tilt", w.get("Tilt", 0));
    w.set("Attack", w.get("Attack", 100));
    w.set("Release", w.get("Release", 100));
    w.set("LowHz", w.get("ActionRegionLowCutoff", 300));
    w.set("HighHz", w.get("ActionRegionHighCutoff", 20000));
    w.common("ProcessingMode");
}

void impact(Writer& w, double bpm)
{
    // The device has four fixed bands. With fewer in the file its crossovers come first and the spare ones go above
    // them, inside the file's top band, whose amount those bands share.
    constexpr double splits[]{160, 1000, 6000};
    Params withDefaults = w.p;
    for (int k = 1; k <= 3; ++k) withDefaults.try_emplace("Band " + std::to_string(k) + " Active", 1.0); // all four by default
    const Writer all{w.d, withDefaults, w.prefix, w.notes, w.label};
    const auto bands = bandsOf(all, splits);
    double cutoff[3];
    for (int i = 0; i < 3; ++i)
    {
        const double last = i > 0 ? cutoff[i - 1] : 0.0;
        cutoff[i] = i < bands.count - 1 ? bands.cutoff[i] : std::min(18000.0, std::max(splits[i], last * 1.6));
        w.set("X" + std::to_string(i + 1), cutoff[i]);
    }
    for (int k = 0; k < 4; ++k)
    {
        const int source = bands.source[std::min(k, bands.count - 1)];
        w.set("Amount" + std::to_string(k + 1), bandBypassed(w, source) ? 0.0 : w.get("Band " + std::to_string(source) + " Amount", 0) * 0.01);
    }
    double envelope = w.get("Envelope", 80);
    if (w.on("HostSyncEnvelopeEnabled", true))
    {
        // Tempo-synced envelope, in quarter notes: 1/32 triplet ... one dotted bar, 1/16 by default.
        constexpr double beats[]{1 / 12., 1 / 8., 1 / 6., 3 / 16., 1 / 4., 1 / 3., 3 / 8., 1 / 2., 2 / 3., 3 / 4., 1., 4 / 3., 3 / 2., 2., 8 / 3., 3., 4., 6.};
        const int index = std::clamp((int) std::lround(w.get("HostSyncEnvelope", 4)), 0, 17);
        envelope = beats[index] * 60000.0 / std::max(20.0, bpm);
    }
    w.set("Envelope", envelope);
    w.set("Attack", w.get("Attack", 1));
    w.set("Sens", w.get("Sensitivity", -30));
    w.set("Global", w.get("GlobalAmount", 100) * 0.01);
    w.set("Link", w.on("StereoLink"));
    w.common("ProcessingMode");
    if (w.on("MainAutoGainEnabled")) w.note("auto gain is not available");
}

void lowEnd(Writer& w)
{
    w.set("Mode", w.get("CharacterMode", 0));
    w.set("Contrast", w.get("Strength", 0) * 0.01);
    w.set("Gain", w.get("Gain", 0));
    w.set("LowHz", w.get("ActionRegionLowCutoff", 20));
    w.set("HighHz", w.get("ActionRegionHighCutoff", 250));
    w.set("Mix", w.get("Mix", 100) * 0.01);
    w.common("ProcessingMode");
}

void exciter(Writer& w)
{
    constexpr double splits[]{140, 2000, 10000};
    const auto bands = bandsOf(w, splits);
    writeSplits(w, bands, splits);
    w.set("Oversample", w.on("Oversample"));
    w.set("PostHz", w.get("Post-Filter Frequency", 5000));
    w.set("PostGain", w.get("Post-Filter Gain", 0));
    const double global = w.get("Mode", 5);
    for (int i = 0; i < bands.count; ++i)
    {
        const auto key = [&](const char* tail) { return "Band " + std::to_string(bands.source[i]) + " " + tail; };
        const bool bypass = bandBypassed(w, bands.source[i]);
        w.set("Amount" + std::to_string(i + 1), bypass ? 0.0 : w.get(key("Amount"), 0));
        w.set("Mix" + std::to_string(i + 1), w.get(key("Mix"), 100) * 0.01);
        w.set("Mode" + std::to_string(i + 1), std::clamp(w.get(key("Exciter Mode"), global), 0.0, 6.0));
    }
    w.common("Processing Mode");
}

void imager(Writer& w)
{
    constexpr double splits[]{140, 2000, 10000};
    const auto bands = bandsOf(w, splits);
    writeSplits(w, bands, splits);
    for (int i = 0; i < bands.count; ++i)
    {
        const auto band = std::to_string(bands.source[i]);
        w.set("Width" + std::to_string(i + 1), bandBypassed(w, bands.source[i]) ? 0.0 : w.get("Band " + band + " Width Percent", 0) * 0.01);
    }
    w.set("Amount", w.get("Module Amount", 100) * 0.01);
    w.set("Stereoizer", w.on("Enable Stereoizer"));
    w.set("StereoMode", w.get("Stereoizer Mode", 0));
    w.set("Delay", w.get("Stereoizer Delay", 6));
    w.set("Antiphase", w.on("Prevent Antiphase"));
    if (w.on("Recover Sides Enabled")) w.note("Recover Sides is not available (MAS-10d)");
    w.common("Processing Mode");
}

void maximizer(Writer& w, int pluginVersion)
{
    // Modes: IRC I, II, III, IV, then the low-latency mode in files older than version 12 and IRC 5 from 12 on.
    int mode = (int) std::lround(w.get("Mode", 0));
    if (mode >= 5 || (mode == 4 && pluginVersion < 120000)) mode = 5;
    w.set("Mode", mode);
    // Older files give a threshold (how far the limiter is pushed down), newer ones the input gain.
    w.set("Gain", w.get("Gain").value_or(-w.get("Threshold", 0)));
    w.set("Ceiling", w.get("Margin", 0));
    w.set("Character", w.get("Character", 2));
    w.set("TruePeak", w.on("Prevent Intersample Clipping"));
    w.set("SoftClip", w.on("EnableSoftClipping"));
    w.set("SoftClipMix", w.get("SoftClipMix", 0) * 0.01);
    w.set("SoftClipMode", w.get("SoftClipMode", 1));
    // The file's two amounts unlink the channels (0 = one linked detector); Sonora has one link amount.
    const double unlink = w.on("Enable Stereo Link", true) ? std::max(w.get("Stereo Link", 0), w.get("Stereo Transient Link Amount", 0)) : 0.0;
    w.set("Link", 1.0 - std::clamp(unlink, 0.0, 100.0) * 0.01);
    w.set("Upward", w.on("EnableLowLevelBoost") ? w.get("LowLevelBoostWetAmount", 0) : 0.0);
    w.set("Style", mode == 3 ? std::min(2.0, w.get("Spectral Shaping Style", 1)) : w.get("Max Character", 1));
    if (w.on("Enable Transient Shaping") && w.get("Transient Shaping", 0) > 0.5) w.note("Transient Shaping is not available (MAS-10j)");
}

void writeModule(Writer& w, int module, double bpm, int pluginVersion)
{
    resetModule(w.d, module);
    switch (module)
    {
        case M::Eq: equalizer(w); break;
        case M::Dyn: dynamics(w); break;
        case M::Stab: stabilizer(w); break;
        case M::Clar: clarity(w); break;
        case M::Imp: impact(w, bpm); break;
        case M::Lef: lowEnd(w); break;
        case M::Exc: exciter(w); break;
        case M::Img: imager(w); break;
        default: maximizer(w, pluginVersion); break;
    }
}

// The chain in the file: one byte, then length-prefixed names separated by a zero byte.
std::vector<std::string> decodeChain(const juce::String& base64)
{
    juce::MemoryOutputStream bytes;
    std::vector<std::string> names;
    if (base64.isEmpty() || ! juce::Base64::convertFromBase64(bytes, base64)) return names;
    const auto* data = static_cast<const unsigned char*>(bytes.getData());
    const size_t size = bytes.getDataSize();
    size_t at = 1;
    while (at + 4 <= size)
    {
        const size_t length = (size_t) data[at] | ((size_t) data[at + 1] << 8) | ((size_t) data[at + 2] << 16) | ((size_t) data[at + 3] << 24);
        at += 4;
        if (length == 0 || at + length > size) break;
        names.emplace_back(reinterpret_cast<const char*>(data + at), length);
        at += length + 1;
    }
    return names;
}

// "Ozone9", "Ozone10", "OzoneMS", "Ozone9App": the whole suite. "Ozone9Maximizer": one module.
bool isGlobalRoot(const juce::String& tag)
{
    auto rest = tag.fromFirstOccurrenceOf("Ozone", false, false).trimCharactersAtStart("0123456789");
    return rest.isEmpty() || rest == "MS" || rest == "App" || rest == "Pro" || rest == "Advanced";
}

void collect(const juce::File& folder, const std::string& label, bool global, std::vector<MasterPresetEntry>& out)
{
    if (! folder.isDirectory()) return;
    for (const auto& file : folder.findChildFiles(juce::File::findFiles, false, "*.xml"))
        out.push_back({label, file.getFileNameWithoutExtension().toStdString(), file.getFullPathName().toStdString(), global});
    for (const auto& child : folder.findChildFiles(juce::File::findDirectories, false))
        collect(child, label + " / " + child.getFileName().toStdString(), global, out);
}
} // namespace

std::vector<std::string> masterPresetRoots()
{
    std::vector<std::string> roots;
    const auto shared = juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory);
    for (const char* version : {"Ozone 12", "Ozone 11", "Ozone 10", "Ozone 9"})
        roots.push_back(shared.getChildFile("Application Support/iZotope").getChildFile(version).getChildFile("Presets").getFullPathName().toStdString());
    roots.push_back(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("iZotope/Ozone/User Presets").getFullPathName().toStdString());
    return roots;
}

std::vector<MasterPresetEntry> scanMasterPresets()
{
    std::vector<MasterPresetEntry> out;
    const auto roots = masterPresetRoots();
    bool factory = false;
    for (size_t i = 0; i < roots.size(); ++i)
    {
        const juce::File root(roots[i]);
        const bool user = i + 1 == roots.size();
        if (! root.isDirectory() || (! user && factory)) continue; // the newest installed version only
        factory = factory || ! user;
        const std::string lead = user ? "User / " : "";
        collect(root.getChildFile("Global Presets"), lead + "Global", true, out);
        for (const auto& m : kModules) collect(root.getChildFile(juce::String(m.folder) + " Presets"), lead + m.folder, false, out);
    }
    std::sort(out.begin(), out.end(), [](const MasterPresetEntry& a, const MasterPresetEntry& b) {
        if (a.global != b.global) return a.global;
        return a.folder != b.folder ? a.folder < b.folder : a.name < b.name;
    });
    return out;
}

MasterPresetResult applyMasterPresetXml(SonoraMaster& device, const std::string& xml, double bpm)
{
    MasterPresetResult result;
    const auto root = juce::parseXML(juce::String::fromUTF8(xml.c_str()));
    if (root == nullptr || ! root->getTagName().startsWith("Ozone"))
    {
        result.error = "not a preset of the reference suite";
        return result;
    }
    result.comment = root->getStringAttribute("Comments").toStdString();
    const int pluginVersion = root->getIntAttribute("PluginVer", 0);
    // A section that is switched off is not part of the preset: a module preset of the newer versions is a whole
    // file with only its own module's section on (and the chain's section off).
    std::map<std::string, Params> elements;
    std::vector<std::string> enabled; // elements of the sections that are on, in file order
    bool chainEnabled = true;
    for (const auto* section : root->getChildIterator())
    {
        const bool sectionOn = section->getBoolAttribute("Enabled", true);
        for (const auto* item : section->getChildIterator())
        {
            const auto element = item->getStringAttribute("ElementID").toStdString();
            if (item->hasTagName("ExtraBytes") && element == "ElementChain")
            {
                result.chain = decodeChain(item->getStringAttribute("Data"));
                chainEnabled = sectionOn;
                continue;
            }
            if (! sectionOn) continue;
            if (std::find(enabled.begin(), enabled.end(), element) == enabled.end()) enabled.push_back(element);
            if (item->hasTagName("Param"))
                elements[element][item->getStringAttribute("ParamID").toStdString()] = item->getDoubleAttribute("Value");
        }
    }
    const bool global = isGlobalRoot(root->getTagName()) && chainEnabled;
    if (! chainEnabled || result.chain.empty())
    {
        result.chain.clear();
        for (const auto& element : enabled)
            if (element != "Global" && element != "Snapshot") result.chain.push_back(element);
    }
    if (result.chain.empty())
    {
        result.error = "the preset has no module chain";
        return result;
    }
    int order[M::moduleCount], used = 0;
    bool taken[M::moduleCount]{};
    for (const auto& name : result.chain)
    {
        const auto* module = moduleFor(name);
        if (module == nullptr)
        {
            result.notes.push_back(name + ": Sonora Master has no such module, it is left out");
            continue;
        }
        if (taken[module->module])
        {
            result.notes.push_back(name + ": used twice in the chain, applied once");
            continue;
        }
        taken[module->module] = true;
        order[used++] = module->module;
        Writer writer{device, elements[name], module->prefix, result.notes, name};
        writeModule(writer, module->module, bpm, pluginVersion);
        device.setParameter(device.enableIndex(module->module), 1.0f);
        ++result.modules;
    }
    if (global)
    {
        // The preset's modules first, in its order; the others off, behind them in their usual order.
        for (int i = 0; i < M::moduleCount; ++i)
            if (! taken[i])
            {
                device.setParameter(device.enableIndex(i), 0.0f);
                order[used++] = i;
            }
        device.setOrder(order);
    }
    result.ok = result.modules > 0;
    if (! result.ok) result.error = "none of its modules exists in Sonora Master";
    return result;
}

MasterPresetResult applyMasterPreset(SonoraMaster& device, const std::string& path, double bpm)
{
    const juce::File file(path);
    auto result = file.existsAsFile() ? applyMasterPresetXml(device, file.loadFileAsString().toStdString(), bpm) : MasterPresetResult{};
    if (! file.existsAsFile()) result.error = "the preset file is missing";
    result.name = file.getFileNameWithoutExtension().toStdString();
    return result;
}
} // namespace sonora::devices
