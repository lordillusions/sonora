#include "engine/MixCheck.h"
#include "core/ToneBands.h"
#include "engine/MasterScan.h"
#include "engine/Exporter.h"
#include "engine/MasteringEdit.h"
#include "dsp/Fft.h"
#include "dsp/Loudness.h"

#include <numeric>

namespace sonora::engine
{
namespace
{
float db(double power) { return (float) (10 * std::log10(std::max(1.e-12, power))); }

struct Energy
{
    double sub = 0, mids = 0;
    float ratio() const { return sub > 1.e-10 && mids > 1.e-10 ? db(sub / mids) : -200.f; }
};

// Pack L + iR into one FFT. The two mirrored bins recover the complex
// channel spectra separately, including the sign of the mono cross term.
struct Spectrum
{
    explicit Spectrum(double rate) : order(rate > 64000 ? 14 : 13), size(1 << order), fft(order),
                                    window((size_t) size), step(rate / size)
    {
        for (int i = 0; i < size / 2; ++i) eqBins.push_back(model::masterPointAt(i * step));
        for (int i = 0; i < size; ++i)
            window[(size_t) i] = .5f - .5f * std::cos(2.f * (float) M_PI * (float) i / (float) size);
    }
    std::vector<int> eqBins;
    int order, size;
    dsp::Fft fft;
    std::vector<float> window;
    double step;
};

struct Meter
{
    explicit Meter(double rate) : level(rate), hop(std::max(1, (int) std::lround(.005 * rate))) {}
    dsp::LoudnessMeter level;
    int hop;
    int64_t samples = 0;
    double ll = 0, rr = 0, lr = 0, lowMid = 0;
    std::array<double, 5> power{};
    std::array<double, 8> eqPower{};
    Energy energy;
    std::vector<std::complex<float>> frame;
    int filled = 0;
    bool kick = false, bass = false;
    std::vector<float> envelope;
    struct Segment
    {
        double power = 0, sub = 0, spectrum = 0;
        int64_t frames = 0;
        float peak = 0;
    };
    std::vector<Segment> segments;
    float segmentPeak = 0;

    void pushLane(const Spectrum& s, const float* left, const float* right, int count,
                  int64_t start, const std::vector<int64_t>& boundaries)
    {
        // Device latency can put different channels on opposite sides of a bar boundary in one render block.
        size_t index = (size_t) (std::upper_bound(boundaries.begin(), boundaries.end(), start) - boundaries.begin());
        while (count > 0)
        {
            const int n = index == boundaries.size() ? count : (int) std::min<int64_t>(count, boundaries[index] - start);
            if (segments.size() <= index)
            {
                analyse(s);
                segments.resize(index + 1);
            }
            auto& part = segments[index];
            const double before = ll + rr;
            segmentPeak = 0;
            push(s, left, right, n);
            part.frames += n;
            part.power += ll + rr - before;
            part.peak = std::max(part.peak, segmentPeak);
            count -= n;
            start += n;
            left += n;
            right += n;
            ++index;
        }
    }

    void analyse(const Spectrum& s)
    {
        if (! filled) return;
        for (int i = 0; i < filled; ++i) frame[(size_t) i] *= s.window[(size_t) (i * s.size / filled)];
        std::fill(frame.begin() + filled, frame.end(), std::complex<float>{});
        filled = 0;
        s.fft.transform(frame);
        for (int i = 1; i < s.size / 2; ++i)
        {
            const double hz = i * s.step;
            if (hz < 20 || hz > 20000) continue;
            const auto a = frame[(size_t) i], b = std::conj(frame[(size_t) (s.size - i)]);
            const double p = (std::norm(a) + std::norm(b)) * .5 / (s.size * s.size);
            if (! segments.empty())
            {
                auto& part = segments.back();
                part.spectrum += p;
                if (hz >= 30 && hz <= 55) part.sub += p;
            }
            eqPower[(size_t) s.eqBins[(size_t) i]] += p;
            power[hz < 120 ? 0 : hz < 500 ? 1 : hz < 2000 ? 2 : hz < 6000 ? 3 : 4] += p;
            if (hz >= 30 && hz <= 55) energy.sub += p;
            if (hz >= 500 && hz < 2000) energy.mids += p;
            if (hz < 120)
            {
                const auto sum = a + b + (a - b) * std::complex<float>(0, -1);
                lowMid += std::norm(sum) * .125 / (s.size * s.size);
            }
        }
    }

    void push(const Spectrum& s, const float* left, const float* right, int n)
    {
        if (n <= 0) return;
        const int64_t start = samples;
        samples += n;
        if (kick || bass) envelope.resize((size_t) ((samples + hop - 1) / hop));
        // Long empty lanes are common. Once audio starts, preserve gaps in the R128 gate.
        if (ll + rr <= 0 && std::all_of(left, left + n, [](float v) { return std::abs(v) <= 0; })
                         && std::all_of(right, right + n, [](float v) { return std::abs(v) <= 0; })) return;
        level.process(left, right, n);
        if (frame.empty()) frame.resize((size_t) s.size);
        for (int j = 0; j < n; ++j)
        {
            const double l = left[j], r = right[j];
            segmentPeak = std::max(segmentPeak, std::max(std::abs(left[j]), std::abs(right[j])));
            ll += l * l;
            rr += r * r;
            lr += l * r;
            if (kick || bass) envelope[(size_t) ((start + j) / hop)] += (float) (l * l + r * r);
            frame[(size_t) filled++] = {left[j], right[j]};
            if (filled == s.size) analyse(s);
        }
    }

    MixChannel finish(const Spectrum& s)
    {
        analyse(s);
        MixChannel m;
        m.lufs = level.integrated();
        m.peak = level.truePeakDb();
        const double total = ll + rr;
        if (! m.audible() || total <= 0) return m;
        m.rms = db(total / (2. * (double) samples));
        if (ll * rr > 0) m.correlation = (float) (lr / std::sqrt(ll * rr));
        m.mono = db(std::clamp(.5 + lr / total, 0., 1.));
        if (power[0] > 0) m.lowMono = db(std::min(1., lowMid / power[0]));
        const double sum = std::accumulate(power.begin(), power.end(), 0.);
        if (sum > 0)
            for (size_t i = 0; i < power.size(); ++i) m.bands[i] = (float) (power[i] / sum);
        if (sum > 0)
            for (size_t i = 0; i < eqPower.size(); ++i) m.eqPower[i] = (float) (eqPower[i] / sum);
        return m;
    }
};

void compareAttacks(const std::vector<Meter>& lanes, MixReport& report, const std::vector<double>& beats, double rate)
{
    for (size_t k = 0; k < lanes.size(); ++k)
    {
        if (! lanes[k].kick || ! report.tracks[k].audible()) continue;
        const auto& kick = lanes[k].envelope;
        const float gate = .025f * *std::max_element(kick.begin(), kick.end());
        std::vector<size_t> onsets;
        for (size_t i = 3; i + 2 < kick.size(); ++i)
        {
            if (kick[i] <= gate || kick[i] < 3 * (kick[i - 1] + kick[i - 2] + kick[i - 3])) continue;
            onsets.push_back(i);
            i += 23; // 120 ms refractory interval
        }
        for (size_t b = 0; b < lanes.size(); ++b)
        {
            if (! lanes[b].bass || ! report.tracks[b].audible() || report.tracks[b].bands[0] < .10f) continue;
            const auto& bass = lanes[b].envelope;
            double attack = 0, tail = 0;
            MixOverlap pair;
            pair.kick = (int) k;
            pair.bass = (int) b;
            for (auto i : onsets)
            {
                if (i + 2 >= bass.size()) break;
                const double a = kick[i] + kick[i + 1] + kick[i + 2];
                // Require bass leading into the hit, not merely a note starting after it.
                if (bass[i - 1] + bass[i - 2] + bass[i - 3] < .0001 * a) continue;
                attack += a;
                const double overlap = bass[i] + bass[i + 1] + bass[i + 2];
                tail += overlap;
                ++pair.hits;
                if (overlap < .16 * a || i + 1 >= beats.size()) continue;
                const double step = (beats[i + 1] - beats[i]) * rate / lanes[k].hop;
                const double t = beats[i];
                if (step > 0 && t >= .021 * step)
                    pair.dips.push_back({t - .021 * step, t - .003 * step, t + .032 * step, t + .094 * step});
            }
            if (pair.hits >= 4)
            {
                pair.gap = -db(tail / attack);
                report.pairs.push_back(std::move(pair));
            }
        }
    }
    std::sort(report.pairs.begin(), report.pairs.end(), [](const auto& a, const auto& b) { return a.gap < b.gap; });
}
} // namespace

void scanMix(AudioEngine& engine, const model::Song& song, MasterScanResult& result,
             std::atomic<float>& progress, const std::atomic<bool>& cancel)
{
    const auto& graph = *engine.latestGraph();
    const double rate = engine.sampleRate(), end = Exporter::arrangementEndBeat(song);
    const double span = 64. * std::max(1, song.timeSigNumerator) / std::max(1, song.timeSigDenominator);
    auto& report = result.mix;
    report.endBeat = end;
    report.waveform.resize(4096);
    const auto& main = graph.nodes[(size_t) graph.mainNode];
    // Main's processors never run. Only flush latency accumulated upstream.
    OfflineMasterRoute clean;
    clean.preFader = true;
    clean.tap.prepare({}, graph.preparedBlockSize);
    int latency = main.latency;
    for (const auto& p : main.devices) latency -= std::max(0, p->latencySamples());
    latency = std::max(0, latency);
    Spectrum spectrum(rate);
    Meter sum(rate), section(rate);
    std::vector<Meter> lanes;
    lanes.reserve((size_t) graph.mainNode);
    for (int i = 0; i < graph.mainNode; ++i)
    {
        auto& m = lanes.emplace_back(rate);
        if ((size_t) i >= song.tracks.size() || song.tracks[(size_t) i].kind == model::TrackKind::Group) continue;
        const auto name = juce::String::fromUTF8(model::displayTrackName(song, i).c_str()).toLowerCase();
        m.kick = name.contains("kick") || name.containsWholeWord("bumbo");
        m.bass = ! m.kick && (name.contains("bass") || name.contains("baixo") || name.containsWholeWord("sub") || name.contains("kbb"));
    }
    std::vector<int64_t> boundaries;
    std::vector<double> beats;
    int64_t clockSample = 0;
    double blockBeat = 0, samplesPerBeat = 1;
    double next = span;
    int64_t position = 0, length = INT64_MAX;
    int flush = latency;
    bool valid = true;
    const std::vector<float> silence((size_t) graph.preparedBlockSize);
    std::vector<double> strengths;
    const auto closeSection = [&] {
        if (! section.samples) return;
        section.analyse(spectrum);
        auto& passage = report.sections.emplace_back();
        passage.beat = (double) (report.sections.size() - 1) * span;
        passage.end = std::min(end, passage.beat + span);
        passage.lufs = section.level.integrated();
        passage.peak = section.level.truePeakDb();
        passage.subVsMid = section.energy.ratio();
        strengths.push_back(section.energy.sub / (double) section.samples);
        section = Meter(rate);
    };
    const auto rendered = engine.renderOffline(0, {}, [&](double beat, double spb, int block) {
        if (cancel.load() || ! valid) return 0;
        progress.store((float) std::clamp(beat / std::max(end, .01), 0., 1.));
        blockBeat = beat;
        samplesPerBeat = spb;
        if (beat < end - 1.e-8)
        {
            if (beat >= next - 1.e-8) { boundaries.push_back(position); next += span; }
            return std::max(1, (int) std::min((double) block, std::ceil((std::min(end, next) - beat) * spb - 1.e-8)));
        }
        length = std::min(length, position);
        const int n = std::min(flush, block);
        flush -= n;
        return n;
    }, [&](const AudioEngine::OfflineBlock& block) {
        const int count = block.numFrames;
        while (clockSample < position + count)
        {
            beats.push_back(blockBeat + (double) (clockSample - position) / samplesPerBeat);
            clockSample += sum.hop;
        }
        for (size_t i = 0; i < lanes.size(); ++i)
        {
            const auto& node = graph.nodes[i];
            const auto start = position - node.latency;
            const int skip = (int) std::clamp<int64_t>(-start, 0, count);
            if (skip == count) continue; // the lane is still entirely within its latency
            const int n = (int) std::min<int64_t>(count - skip, length - (start + skip));
            if (n <= 0) continue;
            bool audible = node.blockEmitStem;
            int parent = node.outputNode;
            for (size_t depth = 0; audible && parent >= 0 && depth < lanes.size(); ++depth)
            {
                const auto& bus = graph.nodes[(size_t) parent];
                audible = bus.blockEmit;
                parent = bus.outputNode;
            }
            if (audible && parent < 0)
                lanes[i].pushLane(spectrum, node.buffer.getReadPointer(0, skip), node.buffer.getReadPointer(1, skip), n, start + skip, boundaries);
            else lanes[i].pushLane(spectrum, silence.data(), silence.data(), n, start + skip, boundaries);
        }
        int offset = (int) std::clamp<int64_t>(latency - position, 0, count);
        while (offset < count)
        {
            const size_t index = report.sections.size();
            int n = count - offset;
            if (index < boundaries.size()) n = (int) std::min<int64_t>(n, boundaries[index] - sum.samples);
            if (n <= 0) { closeSection(); continue; }
            const auto *l = block.mainL + offset, *r = block.mainR + offset;
            // Use the latency-aligned beat clock, including tempo changes, for the seek overview.
            for (int i = 0; i < n; ++i)
            {
                if (! std::isfinite(l[i]) || ! std::isfinite(r[i])) { valid = false; return; }
                const auto sample = sum.samples + i;
                const double at = beats[(size_t) (sample / sum.hop)] + (double) (sample % sum.hop) / samplesPerBeat;
                const auto bin = (size_t) std::clamp(at / end * (double) report.waveform.size(), 0., (double) report.waveform.size() - 1);
                report.waveform[bin] = std::max({report.waveform[bin], std::abs(l[i]), std::abs(r[i])});
            }
            sum.push(spectrum, l, r, n);
            section.push(spectrum, l, r, n);
            offset += n;
        }
        position += count;
    }, false, -1, &clean);
    if (cancel.load()) return;
    if (! rendered || ! valid) { result.error = "Could not measure the complete mix."; return; }
    closeSection();
    report.main = sum.finish(spectrum);
    if (! report.main.audible()) { result.error = "No mix audio. Check Arrangement clips, mute and solo."; return; }
    double strongest = 0;
    for (size_t i = 0; i < report.sections.size(); ++i)
    {
        const auto& w = report.sections[i];
        if (w.lufs < -60 || (w.beat > 0 && end - w.beat < span * .75)) continue;
        if (report.loud < 0 || w.lufs > report.sections[(size_t) report.loud].lufs) report.loud = (int) i;
        // Do not diagnose a quiet intro or outro as a breakdown.
        if ((report.sections.size() <= 3 || (i > 0 && i + 1 < report.sections.size()))
            && (report.quiet < 0 || w.lufs < report.sections[(size_t) report.quiet].lufs)) report.quiet = (int) i;
        if (strengths[i] > strongest && w.subVsMid > -200) { strongest = strengths[i]; report.heavy = (int) i; }
    }
    if (report.quiet < 0) report.quiet = report.loud;
    for (auto& m : lanes) m.analyse(spectrum);
    double sub = 0;
    for (size_t i = 0; i < lanes.size(); ++i)
        if (graph.nodes[i].outputNode < 0) sub += lanes[i].energy.sub;
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        auto m = lanes[i].finish(spectrum);
        const auto* track = model::trackAt(song, (int) i);
        if (track) m.id = track->id;
        if (graph.nodes[i].outputNode < 0 && sub > 1.e-9) m.subShare = (float) (lanes[i].energy.sub / sub);
        if (track && ! track->frozen && ! track->deactivated && m.audible())
        {
            if (m.peak > -.5f) m.trim = -1.5f - m.peak;
            m.trim = std::round(std::max(-6.f, m.trim) * 10) / 10;
        }
        report.tracks.push_back(m);
    }
    for (size_t i = 0; i < report.sections.size(); ++i)
    {
        auto& passage = report.sections[i];
        // A bus and its members must never receive the same lift. Only offer audible source tracks.
        for (size_t t = 0; t < song.tracks.size() && t < lanes.size(); ++t)
        {
            const auto& src = song.tracks[t];
            if (src.kind == model::TrackKind::Group || src.deactivated || lanes[t].segments.size() <= i) continue;
            const auto& part = lanes[t].segments[i];
            if (! part.frames || part.peak < .0001f) continue;
            const float rms = db(part.power / (2 * (double) part.frames));
            if (rms > -70) passage.channels.push_back({(int) t, rms, db((double) part.peak * part.peak), 0});
        }
        // Attribute sub to the source tracks heard here. Compare like with like, excluding bus copies.
        double sourceSub = 0;
        for (const auto& entry : passage.channels) sourceSub += lanes[(size_t) entry.track].segments[i].sub;
        for (auto& entry : passage.channels)
        {
            const auto t = (size_t) entry.track;
            const auto& local = lanes[t].segments[i];
            if (sourceSub <= 1.e-9) continue;
            entry.subShare = (float) (local.sub / sourceSub);
            // A full-band move only makes sense on a sub-heavy part. Leave mixed sources for manual EQ.
            if (passage.subVsMid > 10 && entry.subShare >= .1f && local.sub >= .25 * local.spectrum &&
                ! song.tracks[t].frozen && ! report.tracks[t].cancellation())
                entry.cut = -.1f * std::round(10 * std::clamp(.5f * (passage.subVsMid - 9) *
                    std::sqrt(entry.subShare), .5f, 3.f));
        }
        std::sort(passage.channels.begin(), passage.channels.end(), [](const auto& a, const auto& b) { return a.rms > b.rms; });
        if (passage.channels.empty() || report.loud < 0 || passage.lufs <= -60) continue;
        const float gap = report.sections[(size_t) report.loud].lufs - passage.lufs;
        const float strongestRms = passage.channels.front().rms;
        const float sumPeak = passage.peak;
        for (auto& entry : passage.channels)
        {
            const auto t = (size_t) entry.track;
            const float behind = strongestRms - entry.rms;
            if (behind > 24 || song.tracks[t].frozen || report.tracks[t].cancellation()) continue;
            // Leave at least 80% of the original contrast as a design target. Use a smaller lift on
            // dominant voices and cap against measured channel and bus headroom. Recheck after edits.
            const float lift = std::min({3.f, .2f * gap, .9f + .1f * behind, -1.5f - entry.peak, -1.5f - sumPeak});
            if (lift >= .5f) entry.lift = std::floor(lift * 10.f) / 10.f;
        }
    }
    compareAttacks(lanes, report, beats, rate);
    result.output.integratedLufs = report.main.lufs;
    result.output.truePeakDb = report.main.peak;
    result.output.loudnessRange = sum.level.loudnessRange();
    progress.store(1);
}

model::EditCommand mixSectionGain(model::Song& song, int track, int id, float gain, double start, double end)
{
    if (track < 0 || (size_t) track >= song.tracks.size() || ! std::isfinite(gain) || std::abs(gain) < .05f || std::abs(gain) > 3 ||
        ! std::isfinite(start) || ! std::isfinite(end) || start < 0 || !(end > start)) return {};
    const auto& source = song.tracks[(size_t) track];
    if (source.id != id || source.frozen || source.deactivated || source.kind == model::TrackKind::Group) return {};
    auto device = devices::nativeDeviceModel("StereoGain");
    const double bar = 4. * std::max(1, song.timeSigNumerator) / std::max(1, song.timeSigDenominator);
    const auto barNumber = std::to_string(1 + std::lround(start / bar));
    device.displayName = (gain > 0 ? "Mix Check • Lift at bar " : "Mix Check • Cut at bar ") + barNumber;
    for (const auto& d : source.devices)
        if (d.type == device.type && (d.displayName == "Mix Check • Lift at bar " + barNumber ||
                                      d.displayName == "Mix Check • Cut at bar " + barNumber)) return {};
    for (auto& p : device.parameters)
        if (p.path == "Gain")
        {
            p.value = 1;
            model::allocateDeviceIds(song, device);
            device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
            const double fade = std::min(bar, (end - start) * .25);
            const float amount = dsp::dbToGain(gain);
            model::AutomationEnvelope env;
            env.targetId = p.automationTargetId;
            env.points = {{start, 1}, {start + fade, amount}, {end - fade, amount}, {end, 1}};
            return model::compose("Adjust track in passage", {model::insertDevice(track, std::move(device)),
                                                           model::setAutomation(song, track, std::move(env))});
        }
    return {};
}

model::EditCommand mixTrim(model::Song& song, int track, int id, float gain, const MixOverlap* overlap)
{
    const auto* target = model::trackAt(song, track);
    if (! target || target == &song.main || target->id != id || target->frozen || target->deactivated
        || ! std::isfinite(gain) || gain >= 0 || gain < -6) return {};
    auto device = devices::nativeDeviceModel("StereoGain");
    if (overlap && (overlap->bass != track || overlap->dips.empty())) return {};
    device.displayName = overlap ? "Mix Check • Bass duck" : "Mix Check • Trim";
    for (const auto& d : target->devices)
        if (d.type == device.type && d.displayName == device.displayName) return {};
    for (auto& param : device.parameters)
        if (param.path == "Gain")
        {
            param.value = overlap ? 1 : dsp::dbToGain(gain);
            model::allocateDeviceIds(song, device);
            device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
            if (! overlap) return model::insertDevice(track, std::move(device));
            model::AutomationEnvelope lane;
            lane.targetId = param.automationTargetId;
            for (const auto& dip : overlap->dips)
                for (size_t i = 0; i < dip.size(); ++i)
                    lane.points.push_back({dip[i], (i == 1 || i == 2) ? dsp::dbToGain(gain) : 1.f});
            return model::compose("Duck bass at kick attacks", {model::insertDevice(track, std::move(device)),
                                                               model::setAutomation(song, track, std::move(lane))});
        }
    return {};
}

bool mixUtility(const model::Device& device)
{
    if (device.type != "StereoGain") return false;
    const auto& name = device.displayName;
    if (name == "Mix Check • Trim" || name == "Mix Check • Bass duck") return true;
    for (std::string_view prefix : {"Mix Check • Lift at bar ", "Mix Check • Cut at bar "})
        if (name.starts_with(prefix) && name.size() > prefix.size() &&
            name.find_first_not_of("0123456789", prefix.size()) == std::string::npos) return true;
    return false;
}

model::EditCommand removeMixDevices(const model::Song& song, MixCleanup kind)
{
    std::vector<model::EditCommand> edits;
    const bool tones = kind == MixCleanup::ToneGroups;
    for (int i = 0; i < (int) (song.tracks.size() + song.returns.size()); ++i)
    {
        const auto* track = model::trackAt(song, i);
        if (! track || track->frozen || track->deactivated) continue;
        for (const auto& d : track->devices)
            if (tones ? d.type == "SonoraToneGroup" : mixUtility(d))
                edits.push_back(model::removeDevice(song, i, d.id));
    }
    if (edits.empty()) return {};
    return model::compose(tones ? "Unlink all EQ bands" : "Remove Mix Check adjustments", std::move(edits));
}

model::EditCommand applyMixAdjustments(model::Song& song, const std::vector<MixAdjustment>& batch)
{
    std::vector<model::EditCommand> edits;
    std::vector<int> automated, trims;
    for (const auto& a : batch)
    {
        // One automation envelope per track per batch. setAutomation snapshots the existing lanes.
        auto& seen = a.duck || a.end > 0 ? automated : trims;
        if (std::find(seen.begin(), seen.end(), a.track) != seen.end()) return {};
        seen.push_back(a.track);
        auto edit = a.end > 0 ? mixSectionGain(song, a.track, a.id, a.db, a.start, a.end)
                               : mixTrim(song, a.track, a.id, a.db, a.duck);
        if (! edit.apply) return {};
        edits.push_back(std::move(edit));
    }
    if (edits.empty()) return {};
    return model::compose("Apply Mix Check suggestions", std::move(edits));
}
} // namespace sonora::engine
