#include "ui/MasterPresetMenu.h"

#include <map>

namespace sonora::ui
{
namespace
{
struct Folder
{
    std::vector<std::pair<std::string, int>> items;       // name, id
    std::vector<std::pair<std::string, Folder>> children; // in first-seen order
    Folder& child(const std::string& name)
    {
        for (auto& c : children)
            if (c.first == name) return c.second;
        children.emplace_back(name, Folder{});
        return children.back().second;
    }
    juce::PopupMenu menu() const
    {
        juce::PopupMenu m;
        for (const auto& c : children) m.addSubMenu(juce::String::fromUTF8(c.first.c_str()), c.second.menu());
        if (! children.empty() && ! items.empty()) m.addSeparator();
        for (const auto& item : items) m.addItem(item.second, juce::String::fromUTF8(item.first.c_str()));
        return m;
    }
};
} // namespace

juce::PopupMenu buildMasterPresetMenu(const std::vector<devices::MasterPresetEntry>& entries)
{
    if (entries.empty())
    {
        juce::PopupMenu m;
        m.addItem(-1, "No Ozone presets found on this computer", false);
        m.addItem(-1, "Sonora reads them from an installed Ozone 9 to 12 and from Documents/iZotope", false);
        return m;
    }
    Folder root;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        Folder* at = &root;
        const auto path = juce::StringArray::fromTokens(juce::String::fromUTF8(entries[i].folder.c_str()), "/", "");
        for (const auto& part : path) at = &at->child(part.trim().toStdString());
        at->items.emplace_back(entries[i].name, (int) i + 1);
    }
    auto menu = root.menu();
    juce::PopupMenu titled;
    titled.addSectionHeader("Ozone presets on this computer");
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) titled.addItem(it.getItem());
    return titled;
}

std::string masterPresetSummary(const devices::MasterPresetResult& r)
{
    if (! r.ok) return r.name + ": " + r.error;
    auto text = r.name + ": " + std::to_string(r.modules) + (r.modules == 1 ? " module" : " modules");
    if (! r.notes.empty()) text += ", partial (" + std::to_string(r.notes.size()) + (r.notes.size() == 1 ? " note)" : " notes)");
    return text;
}

void showMasterPresetMenu(devices::SonoraMaster& device, std::function<double()> bpm, std::weak_ptr<int> alive,
                          std::function<void(const devices::MasterPresetResult&)> done)
{
    auto entries = std::make_shared<std::vector<devices::MasterPresetEntry>>(devices::scanMasterPresets());
    buildMasterPresetMenu(*entries).showMenuAsync(juce::PopupMenu::Options(),
        [entries, &device, tempoOf = std::move(bpm), guard = std::move(alive), report = std::move(done)](int id) {
            if (id < 1 || (size_t) id > entries->size() || guard.expired()) return;
            const double tempo = tempoOf ? tempoOf() : 0.0;
            const auto result = devices::applyMasterPreset(device, (*entries)[(size_t) id - 1].path, tempo > 20.0 ? tempo : 120.0);
            if (report) report(result);
        });
}
} // namespace sonora::ui
