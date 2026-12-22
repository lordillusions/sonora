#pragma once
#include <atomic>
#include "core/Edit.h"
#include "devices/DeviceFactory.h"
#include "devices/native/Mastering.h"
#include "engine/MasterChainMap.h"
#include "engine/MasteringAssistant.h"
#include "io/als/AlsTemplates.h"

namespace sonora::engine
{
// The separate-device chain (EQ, bus, clipper, limiter) for new chains too. Off: new chains use Sonora Master.
inline std::atomic<bool>& classicMasterChain()
{
    static std::atomic<bool> on{false};
    return on;
}

// A Main that already holds the separate bus, clipper or limiter devices (sets saved before Sonora Master) keeps them.
inline bool legacyMasterChain(const model::Track& track)
{
    bool old = classicMasterChain().load();
    for (const auto& d : track.devices)
    {
        if (d.type == "SonoraMaster") return false;
        old = old || d.type == "SonoraMasterBus" || d.type == "SonoraClipper" || d.type == "SonoraMasterLimiter";
    }
    return old;
}

// MAS-1. Walk backwards so all insertion positions refer to the original chain.
// Keep existing positions and IDs. Only an explicit plan changes existing settings.
inline model::EditCommand masteringEdit(model::Song& song, int track, int range = -1, float db = 0,
                                        const MasterPlan* plan = nullptr)
{
    const auto* target = model::trackAt(song, track);
    if (! target || target->frozen || target->deactivated || range >= model::toneBands || range < -3 || (plan && range != -1)) return {};
    std::vector<model::EditCommand> edits;
    const auto configure = [plan](model::Device& d) {
        if (! plan) return;
        const auto set = [&](const std::string& path, float value, bool toggle = false) {
            for (auto& p : d.parameters)
                if (p.path == path) { p.value = value; return; }
            model::Parameter p;
            p.path = path;
            p.value = value;
            p.booleanValue = toggle;
            d.parameters.push_back(std::move(p));
        };
        d.enabled = true;
        if (d.type == "SonoraMaster") writeSonoraMaster(*plan, [&](const std::string& id, float value) { set(id, value); });
        else if (d.type == "SonoraMasterEq")
        {
            constexpr float hz[]{120, 1000, 6000};
            constexpr float shape[]{1, 0, 2};
            for (size_t i = 0; i < (plan->match ? MasterPlan::centres.size() : 3); ++i)
            {
                const auto k = "Band" + std::to_string(i + 1);
                set(k + "Active", 1, true);
                set(k + "Hz", plan->match ? MasterPlan::centres[i] : hz[i]);
                set(k + "Type", plan->match ? (i == 0 ? 1.f : i == 7 ? 2.f : 0.f) : shape[i]);
                set(k + "Gain", plan->match ? plan->matchGains[i] : plan->eq[i]);
                set(k + "Channel", 0);
                set(k + "Range", 0);
                set(k + "Q", plan->match && i > 0 && i < 7 ? 1.1f : .707f);
            }
        }
        else
        {
            const auto& values = d.type == "SonoraMasterBus" ? plan->bus : d.type == "SonoraClipper" ? plan->clip : plan->limiter;
            const auto defaults = devices::nativeDeviceModel(d.type);
            for (size_t i = 0; i < values.size() && i < defaults.parameters.size(); ++i)
                set(defaults.parameters[i].path, values[i], defaults.parameters[i].booleanValue);
            if (d.type == "SonoraMasterBus")
                for (size_t i = 0; i < plan->tone.size(); ++i)
                    set(defaults.parameters[devices::MasterBus::Presence + i].path, plan->tone[i]);
        }
    };
    // Replace before inserting so the old indices stay valid through undo/redo.
    std::vector<model::EditCommand> inserts;
    int position = (int) target->devices.size();
    const auto ensure = [&](const std::string& tag) {
        for (size_t i = 0; i < target->devices.size(); ++i)
            if (target->devices[i].type == tag)
            {
                position = std::min(position, (int) i);
                if (plan)
                {
                    auto d = target->devices[i];
                    configure(d);
                    edits.push_back(model::replaceDevice(song, track, (int) i, std::move(d), "Master preset"));
                }
                return;
            }
        auto device = devices::nativeDeviceModel(tag);
        configure(device);
        if (range >= 0)
        {
            if (device.parameters.size() != 2 * model::toneBands) return;
            device.parameters[(size_t) range * 2].value = 1;
            device.parameters[(size_t) range * 2 + 1].value = std::clamp(db, -9.f, 9.f);
        }
        model::allocateDeviceIds(song, device);
        device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
        inserts.push_back(model::insertDevice(track, std::move(device), position));
    };
    if (range == -3) ensure("SonoraMaster");
    else if (range == -2) ensure("SonoraMasterEq");
    else if (range < 0 && ! legacyMasterChain(*target))
    {
        // MAS-10. Master EQ, then Sonora Master: dynamics, tone, width and the maximizer in one device.
        ensure("SonoraMaster");
        ensure("SonoraMasterEq");
    }
    else if (range < 0)
    {
        ensure("SonoraMasterLimiter");
        if (! plan || ! plan->match || plan->fullChain)
        {
            ensure("SonoraClipper");
            ensure("SonoraMasterBus");
        }
        else
        {
            // A new matching EQ goes before any existing dynamics processors.
            for (size_t i = 0; i < target->devices.size(); ++i)
                if (target->devices[i].type == "SonoraMasterBus" || target->devices[i].type == "SonoraClipper")
                    position = std::min(position, (int) i);
        }
        ensure("SonoraMasterEq");
    }
    else ensure("SonoraToneGroup");
    for (auto& insert : inserts) edits.push_back(std::move(insert));
    if (edits.empty()) return {};
    return model::compose(plan && plan->fullChain ? "Master full track" : plan && plan->match ? "Match reference" : plan ? "Apply mastering preset" : range < 0 ? "Add mastering chain" : "Link tone group", std::move(edits));
}

inline model::EditCommand distributeTones(model::Song& song, const std::vector<int>& bands, const model::ToneGains& gains)
{
    std::vector<model::EditCommand> edits;
    for (size_t i = 0; i < bands.size() && i < song.tracks.size(); ++i)
    {
        const int band = bands[i];
        if (band < 0 || band >= model::toneBands || song.tracks[i].kind == model::TrackKind::Group) continue;
        auto edit = masteringEdit(song, (int) i, band, gains[(size_t) band]);
        if (edit.apply) edits.push_back(std::move(edit));
    }
    return edits.empty() ? model::EditCommand{} : model::compose("Distribute tone groups", std::move(edits));
}
} // namespace sonora::engine
