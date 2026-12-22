#pragma once
#include "engine/EngineGraph.h"
#include "engine/MasterScan.h"
#include "engine/MasterSections.h"
#include <numeric>

namespace sonora::engine
{
// MAS-5. Called by the offline worker after all render jobs have completed.
// A node has its own FFT input, but all nodes share one transform and window.
// Group outputs set the level arriving at Main. Children describe activity and
// divide their parent's contribution, never add a second copy of that signal.
class ProjectSpectrum
{
    static constexpr int size = 4096;
    using Bands = std::array<double, model::masterCentres.size()>;
    struct Channel
    {
        std::vector<std::complex<float>> data;
        int fill = 0;
        Bands bands{};
        std::vector<MasterSections::Activity> windows;
    };

public:
    ProjectSpectrum(const EngineGraph& graph, double rate, int length)
        : channels_((size_t) graph.mainNode), length_(length)
    {
        for (int i = 0; i < size; ++i)
            window_[(size_t) i] = .5f - .5f * std::cos(2.f * (float) M_PI * (float) i / size);
        for (int k = 0; k < size / 2; ++k) band_[(size_t) k] = model::masterPointAt(k * rate / size);
    }

    void push(const EngineGraph& graph, int n)
    {
        for (size_t i = 0; i < channels_.size(); ++i)
        {
            const auto& node = graph.nodes[i];
            if (! node.blockEmitStem) continue;
            int parent = node.outputNode;
            for (size_t depth = 0; parent >= 0 && depth < channels_.size(); ++depth)
            {
                const auto& bus = graph.nodes[(size_t) parent];
                if (! bus.blockEmit) break;
                parent = bus.outputNode;
            }
            if (parent >= 0) continue;
            auto& c = channels_[i];
            const int64_t start = position_ - node.latency;
            const int skip = (int) std::clamp<int64_t>(-start, 0, n);
            if (skip == n) continue;
            if (! c.fill && node.buffer.getMagnitude(skip, n - skip) < 1.e-7f) continue;
            if (c.data.empty()) c.data.resize(size);
            const auto* l = node.buffer.getReadPointer(0);
            const auto* r = node.buffer.getReadPointer(1);
            for (int j = skip; j < n; ++j)
            {
                c.data[(size_t) c.fill++] = {l[j], r[j]};
                if (c.fill == size) analyse(c, (size_t) ((start + j) / length_));
            }
        }
        position_ += n;
    }

    std::vector<MasterSections::Activity> finish(const EngineGraph& graph, const model::Song& song,
                                                size_t count, MasterScanResult& result)
    {
        auto& p = result.project;
        p.bands.resize(channels_.size());
        p.activity.resize(channels_.size());
        result.suggestions.assign(song.tracks.size(), -1);
        std::vector<MasterSections::Activity> mix(count);
        std::vector<double> low(channels_.size()), children(channels_.size());
        double routedEnergy = 0;
        for (size_t i = 0; i < channels_.size(); ++i)
        {
            auto& c = channels_[i];
            if (c.fill) analyse(c, (size_t) (position_ / length_));
            const auto& node = graph.nodes[i];
            const bool bus = i < song.tracks.size() && song.tracks[i].kind == model::TrackKind::Group;
            const double sum = std::accumulate(c.bands.begin(), c.bands.end(), 0.);
            if (sum < 1.e-8) continue;
            if (node.outputNode < 0) routedEnergy += sum;
            if (i >= song.tracks.size()) ++p.returns;
            else if (bus) ++p.groups;
            else ++p.tracks;
            for (size_t b = 0; b < c.bands.size(); ++b) p.bands[i][b] = (float) (c.bands[b] / sum);
            const auto best = std::max_element(c.bands.begin(), c.bands.end());
            if (i < song.tracks.size() && ! bus && ! song.tracks[i].frozen && ! song.tracks[i].deactivated && *best >= sum * .25)
                result.suggestions[i] = model::broadBands + (int) (best - c.bands.begin());
            low[i] = c.bands[0] + c.bands[1];
            if (node.outputNode >= 0) children[(size_t) node.outputNode] += low[i];
            double maxPower = 0;
            for (auto& w : c.windows) maxPower = std::max(maxPower, w.density);
            int active = 0;
            for (size_t k = 0; k < c.windows.size(); ++k)
            {
                const auto& w = c.windows[k];
                if (k < count && node.outputNode < 0) mix[k].low += w.low;
                if (w.density < std::max(1.e-8, maxPower * .01)) continue;
                ++active;
                if (! bus && k < count) mix[k].density += 1;
            }
            p.activity[i] = (float) active / (float) std::max<size_t>(1, std::max(count, c.windows.size()));
        }

        // Distribute each group's measured low end among its children in
        // proportion to their own energy, including nested groups.
        double largest = 0, total = 0;
        for (size_t i = 0; i < channels_.size(); ++i)
        {
            if (graph.nodes[i].outputNode < 0) total += low[i];
            if (children[i] > 0 || low[i] <= 0) continue;
            double amount = low[i];
            int parent = graph.nodes[i].outputNode;
            for (size_t depth = 0; parent >= 0 && depth < channels_.size(); ++depth)
            {
                const size_t j = (size_t) parent;
                amount *= low[j] / std::max(1.e-20, children[j]);
                parent = graph.nodes[j].outputNode;
            }
            if (amount > largest) { largest = amount; p.bassSource = (int) i; }
        }
        p.lowShare = (float) (total / std::max(1.e-12, routedEnergy));
        if (total < std::max(1.e-8, routedEnergy * .01) || largest < .20 * total) p.bassSource = -1;
        return mix;
    }

private:
    void analyse(Channel& c, size_t section)
    {
        const size_t valid = (size_t) c.fill;
        for (size_t i = 0; i < valid; ++i) c.data[i] *= window_[i * size / valid];
        std::fill(c.data.begin() + c.fill, c.data.end(), std::complex<float>{});
        fft_.transform(c.data);
        if (c.windows.size() <= section) c.windows.resize(section + 1);
        auto& w = c.windows[section];
        for (size_t k = 1; k < size / 2; ++k)
        {
            if (band_[k] < 0) continue;
            const double power = (std::norm(c.data[k]) + std::norm(c.data[size - k])) / (double) (size * size);
            c.bands[(size_t) band_[k]] += power;
            if (band_[k] < 2) w.low += power;
            w.density += power;
        }
        c.fill = 0;
    }
    dsp::Fft fft_{12};
    std::array<float, size> window_{};
    std::array<int, size / 2> band_{};
    std::vector<Channel> channels_;
    int length_;
    int64_t position_ = 0;
};
} // namespace sonora::engine
