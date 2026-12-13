#include "control/ProductionPresets.h"
#include "core/AppDataFolder.h"
#include "core/Scales.h"
#include "generated/ProductionFactory.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>

namespace sonora::control
{
namespace
{
namespace prod = model::production;
constexpr int maxFileBytes = 64 * 1024, maxUserPresets = 64, maxJsonDepth = 12;

void require(bool condition, const char* error)
{
    if (! condition) throw std::runtime_error(error);
}

void fields(const juce::var& item, std::initializer_list<const char*> names)
{
    const auto* object = item.getDynamicObject();
    require(object && static_cast<size_t>(object->getProperties().size()) == names.size(), "Unexpected or missing fields");
    for (const auto* key : names)
        require(item.hasProperty(key), "Unexpected or missing fields");
}

std::string string(const juce::var& item, size_t limit)
{
    require(item.isString(), "Expected text");
    const auto text = item.toString();
    const auto bytes = text.toStdString();
    require(! bytes.empty() && bytes.size() <= limit && text == text.trim(), "Invalid text length");
    for (auto it = text.getCharPointer(); ! it.isEmpty(); ++it)
    {
        const auto c = *it;
        require(c >= 32 && c != 127 && !(c >= 0x202a && c <= 0x202e) && !(c >= 0x2066 && c <= 0x2069),
                "Text contains unsupported control characters");
    }
    return bytes;
}

std::string identifier(const juce::var& item)
{
    auto id = string(item, 48);
    require(std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    }), "IDs accept a-z, 0-9 and underscores");
    return id;
}

int integer(const juce::var& value, int min, int max)
{
    require(value.isInt() || value.isInt64(), "Expected an integer");
    const auto n = static_cast<juce::int64>(value);
    require(n >= min && n <= max, "Integer out of range");
    return static_cast<int>(n);
}

const juce::Array<juce::var>& array(const juce::var& value, int min, int max)
{
    const auto* list = value.getArray();
    require(list && list->size() >= min && list->size() <= max, "Array length out of range");
    return *list;
}

void header(const juce::var& item, const char* expected)
{
    integer(item["version"], 1, 1);
    require(item["kind"].isString() && item["kind"].toString() == expected, "Unknown preset kind");
    require(item["mode"].isString() && item["mode"].toString() == "psytrance", "Unknown production mode");
}

prod::Family family(const juce::var& item)
{
    const auto id = identifier(item);
    if (id == "full_on") return prod::Family::FullOn;
    if (id == "progressive_psy") return prod::Family::ProgressivePsy;
    if (id == "progressive_trance") return prod::Family::ProgressiveTrance;
    throw std::runtime_error("Unknown arrangement family");
}

prod::SectionKind role(const juce::var& item)
{
    const auto id = identifier(item);
    using K = prod::SectionKind;
    constexpr std::pair<std::string_view, K> roles[] = {{"intro", K::Intro}, {"groove", K::Groove}, {"theme", K::Theme},
        {"break", K::Break}, {"build", K::Build}, {"drop", K::Drop}, {"climax", K::Climax}, {"outro", K::Outro}};
    for (const auto& [name, kind] : roles) if (id == name) return kind;
    throw std::runtime_error("Unknown section role");
}

void addBass(ProductionCatalog& catalog, const juce::var& item)
{
    fields(item, {"version", "kind", "mode", "id", "name", "beats", "steps"});
    header(item, "bass");
    prod::BassPattern bass;
    bass.id = identifier(item["id"]);
    require(! catalog.bass(bass.id), "Duplicate bass groove ID");
    bass.name = string(item["name"], 80);
    bass.cycleBeats = integer(item["beats"], 1, 4);
    require(bass.cycleBeats != 3, "A bass cycle uses one, two or four beats");
    const int lastTick = bass.cycleBeats * prod::ticksPerBeat;
    int previousEnd = 0;
    for (const auto& value : array(item["steps"], 1, 32))
    {
        fields(value, {"tick", "length", "velocity", "octave"});
        prod::BassStep hit{integer(value["tick"], 1, lastTick - 1), integer(value["length"], 1, prod::ticksPerBeat - 1),
                          integer(value["velocity"], 1, 127), integer(value["octave"], 0, 2)};
        const int withinBeat = hit.tick % prod::ticksPerBeat;
        require(withinBeat != 0 && withinBeat + hit.length < prod::ticksPerBeat, "Leave room for the next kick");
        require(hit.tick >= previousEnd, "Bass notes must be ordered and must not overlap");
        previousEnd = hit.tick + hit.length;
        bass.steps.push_back(hit);
    }
    catalog.bassPatterns.push_back(std::move(bass));
}

void addStyle(ProductionCatalog& catalog, const juce::var& item)
{
    fields(item, {"version", "kind", "mode", "id", "family", "name", "bpm", "root", "scale", "groove", "peakGroove", "harmony", "sections"});
    header(item, "arrangement");
    prod::Style style;
    style.family = family(item["family"]);
    style.id = identifier(item["id"]);
    require(! catalog.style(style.id), "Duplicate arrangement ID");
    style.name = string(item["name"], 80);
    const auto value = item["bpm"];
    require(value.isDouble() || value.isInt() || value.isInt64(), "Expected a numeric tempo");
    style.tempo = static_cast<double>(value);
    require(std::isfinite(style.tempo) && style.tempo >= 80 && style.tempo <= 220, "Tempo must be 80 to 220 BPM");
    style.root = integer(item["root"], 0, 11);
    style.scale = integer(item["scale"], 0, static_cast<int>(model::kScales.size()) - 1);
    style.groove = identifier(item["groove"]);
    style.peakGroove = identifier(item["peakGroove"]);
    require(catalog.bass(style.groove) && catalog.bass(style.peakGroove), "Unknown starting or peak bass groove ID");
    const auto& harmony = array(item["harmony"], 4, 4);
    for (size_t i = 0; i < style.harmony.size(); ++i)
        style.harmony[i] = integer(harmony[static_cast<int>(i)], 0, 6);
    for (const auto& section : array(item["sections"], 2, 32))
    {
        fields(section, {"name", "role", "bars", "color"});
        const int bars = integer(section["bars"], 4, 128);
        require(bars % 4 == 0, "Sections must use a multiple of four bars");
        style.sections.push_back({string(section["name"], 80), bars, integer(section["color"], 0, 69), role(section["role"])});
    }
    require(style.bars() <= 512, "Arrangement is longer than 512 bars");
    catalog.styles.push_back(std::move(style));
}

// Limit parser recursion before handing off to JUCE. Brackets inside quoted strings do not count.
bool acceptableDepth(std::string_view bytes)
{
    int depth = 0;
    bool quoted = false, escaped = false;
    for (const char c : bytes)
    {
        if (quoted)
        {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        }
        else if (c == '"') quoted = true;
        else if (c == '{' || c == '[')
        {
            if (++depth > maxJsonDepth) return false;
        }
        else if (c == '}' || c == ']')
        {
            if (--depth < 0) return false;
        }
    }
    return depth == 0 && ! quoted;
}

juce::var readPreset(const juce::File& file)
{
    std::error_code error;
    const auto utf8 = file.getFullPathName().toStdString();
    const std::filesystem::path path(std::u8string(utf8.begin(), utf8.end()));
    require(std::filesystem::is_regular_file(std::filesystem::symlink_status(path, error)) && ! error,
            "Production presets must be regular files");
    juce::FileInputStream stream(file);
    require(stream.openedOk() && stream.getTotalLength() > 0 && stream.getTotalLength() <= maxFileBytes, "Preset must be a readable file up to 64 KiB");
    juce::MemoryBlock data;
    stream.readIntoMemoryBlock(data, maxFileBytes + 1);
    require(data.getSize() > 0 && data.getSize() <= maxFileBytes, "Preset must be a readable file up to 64 KiB");
    const std::string_view bytes(static_cast<const char*>(data.getData()), data.getSize());
    require(bytes.find('\0') == std::string_view::npos && acceptableDepth(bytes), "Preset exceeds the JSON nesting limit or contains invalid text");
    require(juce::CharPointer_UTF8::isValidString(bytes.data(), static_cast<int>(bytes.size())), "Preset must use UTF-8");
    juce::var item;
    require(juce::JSON::parse(juce::String::fromUTF8(bytes.data(), static_cast<int>(bytes.size())), item).wasOk(), "Invalid JSON");
    return item;
}

} // namespace

const prod::Style* ProductionCatalog::style(std::string_view id) const
{
    const auto it = std::ranges::find(styles, id, &prod::Style::id);
    return it == styles.end() ? nullptr : &*it;
}

const prod::BassPattern* ProductionCatalog::bass(std::string_view id) const
{
    const auto it = std::ranges::find(bassPatterns, id, &prod::BassPattern::id);
    return it == bassPatterns.end() ? nullptr : &*it;
}

const ProductionCatalog& factoryProductionPresets()
{
    static const auto catalog = [] {
        ProductionCatalog result;
        try
        {
            const auto data = juce::JSON::parse(juce::String::fromUTF8(productionFactoryJson));
            for (const auto& item : array(data["bassGrooves"], 1, 64)) addBass(result, item);
            for (const auto& item : array(data["arrangements"], 1, 64)) addStyle(result, item);
        }
        catch (const std::exception& e) { result.rejected.push_back("Factory production catalog: " + std::string(e.what())); }
        return result;
    }();
    return catalog;
}

juce::File productionPresetDirectory()
{
    return core::appDataDirectory().getChildFile("Production Presets");
}

ProductionCatalog loadProductionPresets(const juce::File& directory)
{
    auto catalog = factoryProductionPresets();
    if (! directory.isDirectory()) return catalog;
    if (directory.isSymbolicLink())
    {
        catalog.rejected.emplace_back("Production Presets is a symbolic link");
        return catalog;
    }

    constexpr auto suffix = ".sonora-production.json";
    std::vector<juce::File> candidates;
    for (const auto& entry : juce::RangedDirectoryIterator(directory, false, "*.sonora-production.json",
             juce::File::findFiles, juce::File::FollowSymlinks::no))
    {
        if (! entry.getFile().getFileName().endsWith(suffix)) continue;
        if (candidates.size() == maxUserPresets)
        {
            catalog.rejected.emplace_back("Only 64 production preset files can be loaded");
            break;
        }
        candidates.push_back(entry.getFile());
    }
    std::sort(candidates.begin(), candidates.end());
    std::vector<std::pair<juce::File, juce::var>> arrangements;
    for (const auto& file : candidates)
    {
        try
        {
            auto item = readPreset(file);
            if (item["kind"].toString() == "arrangement") arrangements.emplace_back(file, std::move(item));
            else
            {
                addBass(catalog, item);
                ++catalog.customCount;
            }
        }
        catch (const std::exception& e) { catalog.rejected.push_back(file.getFileName().toStdString() + ": " + e.what()); }
    }
    for (const auto& [file, item] : arrangements)
    {
        try
        {
            addStyle(catalog, item);
            ++catalog.customCount;
        }
        catch (const std::exception& e) { catalog.rejected.push_back(file.getFileName().toStdString() + ": " + e.what()); }
    }
    return catalog;
}

} // namespace sonora::control
