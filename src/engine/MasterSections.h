#pragma once

#include "engine/MasterReference.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace sonora::engine
{
// MAS-5. Offline only. Keep one spectrum per three seconds, using the same
// samples and FFT as the full-file profile. A second pass uses the original
// window indices, so a limiter cannot reclassify a lifted break as a drop.
class MasterSections
{
public:
    struct Window
    {
        MasterProfile::Curve spectrum{};
        std::array<float, 3> energy{};
        std::array<float, 2> image{};
        std::array<float, model::masterCentres.size()> points{};
        float lufs = dsp::kSilenceDb;
    };
    struct Selection
    {
        std::vector<size_t> dense, breaks;
    };
    struct Activity
    {
        double low = 0, density = 0;
    };

    explicit MasterSections(double rate) : length((int) std::lround(rate * 3)) {}
    const int length;
    std::vector<Window> windows;

    void push(MasterSpectrum& spectrum, dsp::LoudnessMeter& meter, const float* l, const float* r, int n)
    {
        while (n > 0)
        {
            const int count = std::min(n, length - filled_);
            spectrum.push(l, r, count);
            meter.process(l, r, count);
            filled_ += count;
            n -= count;
            l += count;
            r += count;
            if (filled_ < length) break;
            const auto& p = spectrum.profile();
            const auto difference = [&](float now, float before) {
                const double sum = (double) now * (double) p.audible - (double) before * (double) previous_.audible;
                return (float) (std::max(0., sum) / (double) std::max<uint64_t>(1, p.frames - previous_.frames));
            };
            auto& w = windows.emplace_back();
            w.lufs = meter.shortTerm();
            for (size_t i = 0; i < w.energy.size(); ++i) w.energy[i] = difference(p.energy[i], previous_.energy[i]);
            for (size_t i = 0; i < w.image.size(); ++i) w.image[i] = difference(p.image[i], previous_.image[i]);
            for (size_t i = 0; i < w.points.size(); ++i) w.points[i] = difference(p.points[i], previous_.points[i]);
            for (size_t i = 0; i < w.spectrum.size(); ++i) w.spectrum[i] = difference(p.mean[i], previous_.mean[i]);
            previous_ = p;
            filled_ = 0;
        }
    }

    Selection select(const std::vector<Activity>& sources = {}) const
    {
        Selection result;
        std::vector<float> levels;
        std::vector<double> lows, density;
        const bool project = sources.size() == windows.size();
        const auto bass = [&](size_t i) -> double { return project ? sources[i].low : windows[i].energy[0]; };
        for (size_t i = 0; i < windows.size(); ++i)
            if (windows[i].lufs > -70)
            {
                levels.push_back(windows[i].lufs);
                lows.push_back(bass(i));
                if (project) density.push_back(sources[i].density);
            }
        if (levels.size() < 3) return result;
        const float loud = percentile(levels, .8);
        const double low = percentile(lows, .8), busy = percentile(density, .8);
        for (size_t i = 0; i < windows.size(); ++i)
        {
            const float delta = windows[i].lufs - loud;
            if (windows[i].lufs <= -70 || delta < -30) continue;
            const bool thin = project && sources[i].density < busy * .5;
            const bool bassOut = low > 1.e-12 && bass(i) < low * .10;
            if (delta >= -3 && bass(i) >= low * .32 && ! thin)
                result.dense.push_back(i);
            else if (delta < -6 || ((thin || bassOut) && delta < -2))
                result.breaks.push_back(i);
        }
        if (result.dense.size() < 2) return {};
        return result;
    }

    float level(const std::vector<size_t>& indices) const
    {
        std::vector<float> levels;
        for (auto i : indices) if (i < windows.size()) levels.push_back(windows[i].lufs);
        return levels.empty() ? dsp::kSilenceDb : percentile(levels, .5);
    }

    MasterFocus focus(const std::vector<size_t>& indices) const
    {
        MasterFocus f;
        f.lufs = level(indices);
        auto& p = f.profile;
        for (auto i : indices)
        {
            if (i >= windows.size() || windows[i].lufs <= -70) continue;
            const auto& w = windows[i];
            const float weight = 1.f / (float) ++p.audible;
            for (size_t j = 0; j < p.image.size(); ++j) p.image[j] += (w.image[j] - p.image[j]) * weight;
            for (size_t j = 0; j < p.points.size(); ++j) p.points[j] += (w.points[j] - p.points[j]) * weight;
            for (size_t j = 0; j < p.mean.size(); ++j) p.mean[j] += (w.spectrum[j] - p.mean[j]) * weight;
            for (size_t j = 0; j < p.energy.size(); ++j) p.energy[j] += (w.energy[j] - p.energy[j]) * weight;
        }
        p.frames = p.audible;
        return f;
    }

private:
    template <typename T>
    static T percentile(std::vector<T>& v, double fraction)
    {
        if (v.empty()) return {};
        auto it = v.begin() + (ptrdiff_t) ((double) (v.size() - 1) * fraction);
        std::nth_element(v.begin(), it, v.end());
        return *it;
    }

    MasterProfile previous_;
    int filled_ = 0;
};
} // namespace sonora::engine
