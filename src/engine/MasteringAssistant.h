#pragma once
#include "core/ToneBands.h"
#include "engine/MasterReference.h"

namespace sonora::engine
{
// MAS-2. Musical starting points, not platform requirements. Always show the
// proposed settings before writing them. No inference from filenames or track names.
struct MasterStyle
{
    const char* name;
    float bass, presence, air, width, monoHz, ratio, attack, release, knee, clipDrive;
};
inline constexpr MasterStyle masterStyles[]{
    {"Melodic Prog Psy", .4f, -.5f, .6f, 108, 90, 1.3f, 32, 170, 28, .7f},
    {"Psytrance", .5f, -.4f, .3f, 104, 110, 1.5f, 20, 95, 12, 1.4f},
    {"Techno", .8f, -.6f, -.2f, 100, 120, 1.6f, 25, 130, 16, 1.6f},
    {"House", .4f, .2f, .5f, 106, 95, 1.4f, 35, 155, 35, .9f},
    {"Minimal", .2f, -.3f, .2f, 101, 80, 1.2f, 45, 210, 40, .4f}
};

struct MasterPlan
{
    std::array<float, 3> eq{};
    std::array<float, 6> bus{}, clip{}, limiter{};
    std::array<float, 4> tone{}; // Master Bus presence, air, detail and bass punch in dB
    bool match = false, fullChain = false;
    static constexpr auto centres = model::masterCentres;
    std::array<float, 8> matchGains{};
};

inline MasterPlan masterPlan(const MasterStyle& style, float ceiling, float lufs = -120, float peak = -120,
                             float correlation = 1, const MasterProfile* input = nullptr, const MasterProfile* ref = nullptr,
                             bool freeMode = false, float referenceLufs = -200)
{
    MasterPlan plan;
    plan.eq = {style.bass, style.presence, style.air};
    const bool listen = input && input->audible && peak > -70 && lufs > -70;
    if (listen)
    {
        const auto total = [](const auto& e) { return e[0] + e[1] + e[2]; };
        const std::array<float, 3> target = ref && ref->audible ? ref->energy :
            std::array<float, 3>{.46f + style.bass * .06f, .45f, .09f + style.air * .02f};
        for (size_t j = 0; j < 3; ++j)
        {
            const float a = input->energy[j], b = target[j];
            if (a < 1.e-8f || b < 1.e-8f) continue;
            const float delta = 10 * std::log10((b / total(target)) / (a / total(input->energy)));
            plan.eq[j] = std::clamp(.35f * delta + (ref && ref->audible ? 0.f : .5f * plan.eq[j]), -2.f, 2.f);
        }
    }
    const float width = listen && correlation < .15f ? 90.f : style.width;
    const float threshold = listen ? std::clamp(lufs + 4, -26.f, -6.f) : -12.f;
    plan.bus = {threshold, style.ratio, style.attack, style.release, width, style.monoHz};
    // A short excerpt cannot predict a whole track. Bound extra drive by both
    // observed peak headroom and loudness. Leave an extra 0.1 dB for interpolation.
    const float wanted = ref && ref->audible && referenceLufs > -70 ? referenceLufs - lufs
        : freeMode ? ceiling - peak + style.clipDrive : -14.f - lufs;
    const float budget = listen ? std::clamp(std::min(wanted, ceiling - peak + 2.f), -6.f, 6.f) : style.clipDrive;
    const float clipDrive = std::min(style.clipDrive, budget);
    plan.clip = {clipDrive, -.3f, style.knee, style.knee > 30 ? 1.f : 0.f, 100, 0};
    plan.limiter = {budget - clipDrive, freeMode ? ceiling : ceiling - .1f, style.release, 1, style.attack < 30 ? 2.5f : 5.f, 1};
    return plan;
}
} // namespace sonora::engine
