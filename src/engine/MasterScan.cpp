#include "engine/MasterScan.h"
#include "engine/MasterSections.h"
#include "engine/ProjectSpectrum.h"
#include "engine/Exporter.h"
#include "engine/MasteringEdit.h"
#include "devices/native/Mastering.h"
#include "devices/native/SonoraMaster.h"

namespace sonora::engine
{
namespace
{
using Eq = devices::MasterEq;
using Limit = devices::MasterLimiter;
using Processor = devices::DeviceProcessor;
using Filter = devices::BiquadCoeffs;

float db(double ratio) { return (float) (10. * std::log10(std::max(1.e-15, ratio))); }

// Use the same insertion anchors, parameter defaults and band positions for the
// preview and the committed edit. Other processors stay in their original order.
struct Preview
{
    OfflineMasterRoute route;
    Eq eq;
    devices::MasterBus bus;
    devices::MasterClipper clip;
    Limit limiter;
    // MAS-10. With Sonora Master on Main the bus, clipper and limiter above only hold the plan's values;
    // sync() writes them onto this device, which does the processing.
    devices::SonoraMaster master;
    bool modern = false, full = false;
    std::array<float, 3> peakReduction{};
    int latency = 0;
    MasterSections::Selection sections;
    juce::AudioBuffer<float> source;
    int cached = 0;
    float beforeLufs = -200, beforePeak = -200;

    std::vector<Processor*> stages()
    {
        if (modern) return {&eq, &master};
        return {&eq, &bus, &clip, &limiter};
    }

    void sync()
    {
        if (! modern) return;
        MasterPlan p;
        p.fullChain = full && ! bus.isBypassed();
        for (int j = 0; j < 6; ++j)
        {
            p.bus[(size_t) j] = bus.getParameter(j);
            p.clip[(size_t) j] = clip.getParameter(j);
            p.limiter[(size_t) j] = limiter.getParameter(j);
        }
        for (size_t i = 0; i < p.tone.size(); ++i) p.tone[i] = bus.getParameter(devices::MasterBus::Presence + (int) i);
        writeSonoraMaster(p, [this](const std::string& id, float value) {
            if (const int i = master.find(id); i >= 0) master.setParameter(i, value);
        });
        master.setBypassed(limiter.isBypassed());
    }

    void resetStages()
    {
        for (auto* stage : stages()) stage->reset();
    }

    bool prepare(const model::Song& song, const EngineGraph& graph, const MasterPlan& plan)
    {
        full = plan.fullChain;
        const auto& main = graph.nodes[(size_t) graph.mainNode];
        for (const auto& device : main.devices) latency -= std::max(0, device->latencySamples());
        latency += main.latency;
        if (! plan.match)
        {
            for (const auto& device : main.devices) route.processors.push_back(device.get());
        }
        else
        {
            model::Song preview;
            preview.main = song.main;
            auto edit = masteringEdit(preview, 0, -1, 0, &plan);
            if (! edit.apply) return false;
            edit.apply(preview);
            bool foundEq = false, foundLimiter = false, foundBus = false, foundClip = false;
            for (const auto& model : preview.main.devices)
            {
                if (! foundEq && model.type == "SonoraMasterEq")
                {
                    eq.loadFromModel(model);
                    eq.prepare(graph.preparedSampleRate, graph.preparedBlockSize);
                    route.processors.push_back(&eq);
                    foundEq = true;
                }
                else if (! foundLimiter && model.type == "SonoraMaster")
                {
                    master.loadFromModel(model);
                    master.prepare(graph.preparedSampleRate, graph.preparedBlockSize);
                    for (int j = 0; j < 6; ++j) limiter.setParameter(j, plan.limiter[(size_t) j]);
                    bus.setBypassed(true);
                    clip.setBypassed(true);
                    route.processors.push_back(&master);
                    modern = foundLimiter = foundBus = foundClip = true;
                }
                else if (plan.fullChain && ! foundBus && model.type == "SonoraMasterBus")
                {
                    bus.prepare(graph.preparedSampleRate, graph.preparedBlockSize);
                    bus.setBypassed(true);
                    route.processors.push_back(&bus);
                    foundBus = true;
                }
                else if (plan.fullChain && ! foundClip && model.type == "SonoraClipper")
                {
                    clip.prepare(graph.preparedSampleRate, graph.preparedBlockSize);
                    clip.setBypassed(true);
                    route.processors.push_back(&clip);
                    foundClip = true;
                }
                else if (! foundLimiter && model.type == "SonoraMasterLimiter")
                {
                    limiter.loadFromModel(model);
                    limiter.prepare(graph.preparedSampleRate, graph.preparedBlockSize);
                    route.processors.push_back(&limiter);
                    foundLimiter = true;
                }
                else
                {
                    for (size_t i = 0; i < song.main.devices.size() && i < main.processorForModelDevice.size(); ++i)
                        if (song.main.devices[i].id == model.id && song.main.devices[i].type == model.type)
                        {
                            if (auto* p = main.processorForModelDevice[i]) route.processors.push_back(p);
                            break;
                        }
                }
            }
            if (! foundEq || ! foundLimiter || (plan.fullChain && (! foundBus || ! foundClip))) return false;
        }
        for (const auto* device : route.processors) latency += std::max(0, device->latencySamples());
        route.tap.prepare(route.processors, graph.preparedBlockSize);
        return true;
    }
};

// Keep a bounded copy of the aligned input to a contiguous native chain.
// This lets every pass use the very same performance, including random synth
// voices. Interleaved processors, non-unity faders and longer songs use the
// ordinary complete graph. Nothing from the cache reaches live playback.
MonitorSnapshot measure(AudioEngine& engine, const model::Song& song, Preview& preview,
                        MasterScanResult* project, MasterSections& sections, float start, float span,
                        std::atomic<float>& progress, const std::atomic<bool>& cancel)
{
    preview.sync();
    const auto& graph = *engine.latestGraph();
    const auto& main = graph.nodes[(size_t) graph.mainNode];
    const double rate = engine.sampleRate(), end = Exporter::arrangementEndBeat(song);
    MasterSpectrum spectrum;
    spectrum.prepare(rate);
    dsp::LoudnessMeter wet(rate), dry(rate);
    double ll = 0, rr = 0, lr = 0;
    std::unique_ptr<ProjectSpectrum> tracks;
    if (project)
    {
        tracks = std::make_unique<ProjectSpectrum>(graph, rate, sections.length);
        const auto& route = preview.route.processors;
        const auto stages = preview.stages();
        const double capacity = std::ceil(end * rate * 60. / std::max(1., engine.transport().tempo())) + rate;
        if (project->plan.fullChain && preview.route.tap.first == stages.front() && route.size() >= stages.size()
            && std::equal(stages.rbegin(), stages.rend(), route.rbegin()) && capacity > 0 && capacity <= 24 * 1024 * 1024)
            preview.source.setSize(2, (int) capacity);
    }
    preview.peakReduction = {};
    int64_t frames = 0;
    bool finite = true;
    const auto consume = [&](const float* l, const float* r, int n) {
        auto& gr = preview.peakReduction;
        if (preview.modern)
        {
            if (! preview.master.isBypassed())
            {
                gr[1] = std::max(gr[1], preview.master.maximizerReduction());
                gr[2] = std::max(gr[2], -preview.master.dynamics().gainReduction(0));
            }
        }
        else
        {
            gr[0] = std::max(gr[0], preview.clip.reduction.load(std::memory_order_relaxed));
            gr[1] = std::max(gr[1], preview.limiter.reduction.load(std::memory_order_relaxed));
            gr[2] = std::max(gr[2], preview.bus.reduction.load(std::memory_order_relaxed));
        }
        for (int i = 0; i < n; ++i)
        {
            if (! std::isfinite(l[i]) || ! std::isfinite(r[i])) { finite = false; return; }
            ll += (double) l[i] * l[i];
            rr += (double) r[i] * r[i];
            lr += (double) l[i] * r[i];
        }
        sections.push(spectrum, wet, l, r, n);
        frames += n;
    };
    const bool replay = ! project && preview.cached > 0;
    if (replay)
    {
        const int block = graph.preparedBlockSize;
        juce::AudioBuffer<float> buffer(2, block);
        juce::MidiBuffer midi;
        const int latency = preview.modern ? preview.master.latencySamples() : preview.clip.latencySamples() + preview.limiter.latencySamples();
        for (int pos = 0; pos < preview.cached + latency; pos += block)
        {
            if (cancel.load() || ! finite) return {};
            const int n = std::min(block, preview.cached + latency - pos);
            juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 2, n);
            view.clear();
            if (pos < preview.cached)
                for (int ch = 0; ch < 2; ++ch)
                    view.copyFrom(ch, 0, preview.source, ch, pos, std::min(n, preview.cached - pos));
            for (auto* stage : preview.stages())
                if (! stage->isBypassed()) stage->process(view, midi);
            const int skip = std::clamp(latency - pos, 0, n);
            consume(view.getReadPointer(0) + skip, view.getReadPointer(1) + skip, n - skip);
            progress.store(start + span * (float) pos / (float) (preview.cached + latency));
        }
    }
    else
    {
        int skip = preview.latency, flush = preview.latency;
        const bool finished = engine.renderOffline(0, {}, [&](double position, double samplesPerBeat, int maxBlock) {
            if (cancel.load() || ! finite) return 0;
            progress.store(start + span * (float) std::clamp(position / end, 0., 1.));
            if (position < end - 1.e-9)
                return std::max(1, (int) std::min((double) maxBlock, std::ceil((end - position) * samplesPerBeat - 1.e-9)));
            const int n = std::min(maxBlock, flush);
            flush -= n;
            return n;
        }, [&](const AudioEngine::OfflineBlock& block) {
            if (tracks) tracks->push(graph, block.numFrames);
            const int offset = std::min(skip, block.numFrames);
            skip -= offset;
            const int n = block.numFrames - offset;
            auto& source = preview.source;
            if (source.getNumSamples() && (std::abs(main.lastGainL - 1) > 1.e-6f || std::abs(main.lastGainR - 1) > 1.e-6f
                                            || frames + n > source.getNumSamples()))
                source.setSize(0, 0);
            if (n <= 0) return;
            const auto& tap = preview.route.tap.before;
            if (source.getNumSamples())
                for (int ch = 0; ch < 2; ++ch) source.copyFrom(ch, (int) frames, tap, ch, offset, n);
            dry.process(tap.getReadPointer(0, offset), tap.getReadPointer(1, offset), n);
            consume(block.mainL + offset, block.mainR + offset, n);
        }, false, -1, &preview.route);
        if (! finished) return {};
    }
    if (cancel.load() || ! finite) return {};
    if (project)
    {
        auto activity = tracks->finish(graph, song, sections.windows.size(), *project);
        preview.sections = sections.select(activity);
        if (preview.source.getNumSamples()) preview.cached = (int) frames;
        preview.beforeLufs = dry.integrated();
        preview.beforePeak = dry.truePeakDb();
    }
    MonitorSnapshot result;
    result.profile = spectrum.profile();
    result.sampleRate = rate;
    result.integratedSeconds = (double) frames / rate;
    result.integratedLufs = wet.integrated();
    result.truePeakDb = wet.truePeakDb();
    result.loudnessRange = wet.loudnessRange();
    result.samplePeakDb = wet.samplePeakDb();
    result.beforeLufs = replay ? preview.beforeLufs : dry.integrated();
    result.beforePeakDb = replay ? preview.beforePeak : dry.truePeakDb();
    result.correlation = (float) (lr / std::sqrt(std::max(1.e-20, ll * rr)));
    return result;
}
} // namespace

std::array<float, 8> matchSpectrum(const MasterProfile& input, const MasterProfile& reference, double rate)
{
    // Compare spectral shapes independently of level. Smooth over about half an
    // octave and ignore bins without energy on both sides. Fit overlapping RBJ
    // responses with a small regularizer so narrow gaps don't cause huge boosts.
    std::array<float, 8> gains{};
    if (! input.audible || ! reference.audible) return gains;
    constexpr int bins = MasterProfile::bins;
    std::array<double, bins> a{}, b{}, weights{}, residual{};
    std::array<std::array<double, bins>, 8> response{};
    double sumA = 0, sumB = 0;
    for (int i = 0; i < bins; ++i)
    {
        const auto ix = (size_t) i;
        for (int j = std::max(0, i - 6); j <= std::min(bins - 1, i + 6); ++j)
        {
            const int weight = 7 - std::abs(i - j);
            a[ix] += (double) input.mean[(size_t) j] * weight;
            b[ix] += (double) reference.mean[(size_t) j] * weight;
        }
        sumA += a[ix];
        sumB += b[ix];
    }
    if (sumA <= 0 || sumB <= 0) return gains;
    double bias = 0, total = 0;
    for (size_t i = 0; i < a.size(); ++i)
    {
        a[i] /= sumA;
        b[i] /= sumB;
        weights[i] = std::min(1., std::min(a[i], b[i]) * 100000.);
        residual[i] = std::clamp((double) db(b[i]) - db(a[i]), -10., 10.);
        bias += weights[i] * residual[i];
        total += weights[i];
    }
    if (total < 1) return gains;
    for (auto& x : residual) x -= bias / total;
    for (size_t j = 0; j < gains.size(); ++j)
    {
        const auto type = j == 0 ? Filter::Type::LowShelf : j == 7 ? Filter::Type::HighShelf : Filter::Type::Peak;
        const auto f = Filter::make(type, rate, MasterPlan::centres[j], j == 0 || j == 7 ? .707 : 1.1, 1);
        for (size_t i = 0; i < a.size(); ++i)
        {
            const auto hz = 20 * std::pow(1000., (double) i / (bins - 1));
            if (hz < rate * .48) response[j][i] = 2 * db(f.magnitudeAt(hz, rate));
        }
    }
    for (int step = 0; step < 8; ++step)
        for (size_t j = 0; j < gains.size(); ++j)
        {
            double dot = 0, norm = 0;
            for (size_t i = 0; i < a.size(); ++i)
            {
                dot += weights[i] * response[j][i] * residual[i];
                norm += weights[i] * response[j][i] * response[j][i];
            }
            const float next = (float) std::clamp((dot + norm * gains[j]) / (norm + 2.), -5., 5.);
            for (size_t i = 0; i < a.size(); ++i) residual[i] -= response[j][i] * (next - gains[j]);
            gains[j] = next;
        }
    return gains;
}

namespace
{
float balance(const MasterProfile& profile, size_t band)
{
    return db(std::max(1.e-12f, profile.energy[band]) / std::max(1.e-12f, profile.energy[1]));
}

// MAS-6. Separate broad tonal changes from the small corrective EQ. Use
// ratios of stereo power, independent of input gain. A missing register
// (e.g. a solo kick or a band-limited reference) cannot justify a boost.
void matchBus(MasterPlan& plan, const MasterProfile& source, const MasterProfile& target,
              float correlation, double rate)
{
    const auto regions = [](const MasterProfile& p) {
        const auto& x = p.points;
        return std::array{x[0] + x[1], x[3] + x[4] + x[5], x[6] + x[7]};
    };
    const auto a = regions(source), b = regions(target);
    const auto present = [](const auto& x, size_t i) {
        return x[i] > std::max(1.e-10f, *std::max_element(x.begin(), x.end()) * 1.e-5f);
    };
    const auto delta = [&](size_t i, size_t anchor) {
        return db(b[i] / b[anchor]) - db(a[i] / a[anchor]);
    };
    const auto attenuate = [](float value) {
        return std::copysign(std::max(0.f, std::abs(value) - .5f), value);
    };
    if (present(a, 1) && present(b, 1))
    {
        const bool low = present(a, 0) && present(b, 0);
        const float focus = low ? std::clamp(attenuate(delta(1, 0)) * .62f, -2.f, 4.5f) : 0.f;
        plan.tone[0] = focus;
        if (rate > 2.1 * devices::MasterBus::airHz && present(a, 2) && present(b, 2))
        {
            // The first shelf already moves the top. Spend only part of the
            // remaining gap and avoid adding air to an already bright mix.
            const float tilt = delta(2, 1);
            const float gap = low ? delta(2, 0) - focus : tilt;
            const float air = .85f * attenuate(gap) + .32f * attenuate(tilt);
            plan.tone[1] = std::clamp(air, -3.f, std::clamp(4.5f + tilt, 0.f, 4.5f));
            plan.tone[2] = std::clamp(.46f * (plan.tone[1] - .5f), 0.f, 1.75f);
        }
    }

    // Measure Side/Mid above the bass. Never synthesize a side channel,
    // chase phase cancellation or let mono bass mask an already wide image.
    if (correlation < .5f || source.image[0] <= 1.e-10f || target.image[0] <= 1.e-10f) return;
    const float side = source.image[1] / source.image[0], goal = target.image[1] / target.image[0];
    if (side < .0001f || goal < .0001f) { plan.bus[4] = 100; return; }
    const float widthDb = std::clamp(.55f * db(goal / side), -1.5f, 2.8f);
    const float safe = std::max(1.f, std::sqrt(.45f / side));
    plan.bus[4] = 100.f * std::min(safe, dsp::dbToGain(widthDb));
}

// A comparable 20–160 Hz total can hide a dominant fundamental and weak
// upper bass. Compare the first two EQ regions in active sections, independent
// of absolute level. A sparse or missing register is not a correction target.
float bassContour(const MasterProfile& source, const MasterProfile& reference)
{
    const auto supported = [](const MasterProfile& p) {
        const float peak = *std::max_element(p.points.begin(), p.points.end());
        return peak > 1.e-9f && p.points[0] > .05f * peak && p.points[1] > .005f * peak;
    };
    if (! supported(source) || ! supported(reference)) return 0;
    const auto tilt = [](const MasterProfile& p) { return db(p.points[0] / p.points[1]); };
    const float excess = tilt(source) - std::max(0.f, tilt(reference));
    return std::clamp((excess - 1.f) / 3.f, 0.f, 1.f);
}

// Constrain the sum of overlapping filters, not just each control. Broad
// differences between arrangements are not EQ errors to correct in full.
void limitTone(MasterPlan& plan, double rate, bool protectBass)
{
    if (protectBass)
        for (size_t i = 0; i < 2; ++i) plan.matchGains[i] = std::max(-.45f, plan.matchGains[i]);
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        std::array<Filter, 8> filters{};
        for (size_t i = 0; i < filters.size(); ++i)
            filters[i] = devices::ToneGroup::filter(model::broadBands + (int) i, rate, plan.matchGains[i]);
        float peak = 0;
        for (int k = 0; k < 192; ++k)
        {
            const double hz = 20 * std::pow(1000., k / 191.);
            if (hz >= rate * .49) break;
            double magnitude = 1;
            for (const auto& f : filters) magnitude *= f.magnitudeAt(hz, rate);
            peak = std::max(peak, std::abs(2 * db(magnitude)));
        }
        if (peak <= 1.5f) break;
        for (auto& gain : plan.matchGains) gain *= 1.49f / peak;
    }
}
} // namespace

MasterScanResult scanArrangement(AudioEngine& engine, const model::Song& song, const MasterScanRequest& request,
                                 std::atomic<float>& progress, const std::atomic<bool>& cancel)
{
    MasterScanResult result;
    if (! engine.offlineActive() || ! engine.latestGraph())
    {
        result.error = "The audio engine is not ready";
        return result;
    }
    if (request.match && (! request.reference.audible || ! std::isfinite(request.targetLufs) || request.targetLufs <= -70))
    {
        result.error = "Choose a reference with measurable audio.";
        return result;
    }
    // An analysis started just after opening a large set must not measure a
    // partial mix, or calibrate the limiter while the rest of it is loading.
    for (int i = 0; i < 150 && engine.sampleCache().pendingLoads() > 0; ++i)
    {
        if (cancel.load()) return {};
        engine.sampleCache().waitForLoads(100);
    }
    if (engine.sampleCache().pendingLoads() > 0)
    {
        result.error = "Samples are still loading. Try again when the project is ready.";
        return result;
    }
    if (request.mixCheck)
    {
        scanMix(engine, song, result, progress, cancel);
        return result;
    }
    auto preview = std::make_unique<Preview>();
    auto& plan = result.plan;
    plan.match = request.match || request.assisted;
    plan.fullChain = request.assisted;
    result.usedReference = request.match;
    result.requestedCeiling = request.ceiling;
    plan.limiter = {0, std::clamp(request.ceiling, -12.f, 0.f), 150, 1, 5, 1};
    if (! preview->prepare(song, *engine.latestGraph(), plan))
    {
        result.error = "Main is unavailable for mastering.";
        return result;
    }
    const double tempo = engine.transport().tempo();
    if (plan.match) preview->limiter.setBypassed(true);
    constexpr int passes = 7;
    constexpr float fraction = 1.f / (passes + 1);
    MasterSections baseline(engine.sampleRate());
    const auto first = measure(engine, song, *preview, &result, baseline, 0, plan.match ? fraction : 1.f, progress, cancel);
    if (cancel.load()) return {};
    if (! first.profile.audible || first.integratedLufs <= -70)
    {
        result.error = "No measurable Main audio. Check Arrangement clips, mute and solo.";
        return result;
    }
    auto& project = result.project;
    const auto& selection = preview->sections;
    project.dense = (int) selection.dense.size();
    project.breaks = (int) selection.breaks.size();
    const auto focus = baseline.focus(selection.dense);
    const bool contrast = project.dense >= 2 && project.breaks >= 2;
    if (contrast) project.beforeContrast = project.afterContrast = focus.lufs - baseline.level(selection.breaks);
    if (! plan.match)
    {
        result.output = first;
        progress = 1;
        return result;
    }
    // MAS-4. Calibrate the whole chain against the unprocessed song, even on a
    // second run. Keep manual inserts and bands 9–24 in the signal path.
    const auto& style = masterStyles[std::clamp(request.style, 0, (int) std::size(masterStyles) - 1)];
    const float crest = first.truePeakDb - first.integratedLufs;
    const float preserve = std::clamp((crest - 12.f) * .4f, 0.f, 3.f);
    const float density = 10.5f - style.clipDrive * 1.5f + preserve;
    result.targetLufs = request.match ? request.targetLufs :
        request.freeMode ? request.ceiling - density : std::max(-14.f, request.ceiling - density);
    const float wanted = result.targetLufs - first.integratedLufs;
    project.sectionMatch = request.match && request.assisted && focus.profile.audible && request.referenceFocus.profile.audible;
    const auto& source = project.sectionMatch ? focus.profile : first.profile;
    const auto& reference = project.sectionMatch ? request.referenceFocus.profile : request.reference;
    const bool bassDriven = project.lowShare >= .1f && source.energy[0] > .28f * source.energy[1];
    if (request.match)
    {
        plan.matchGains = matchSpectrum(source, reference, engine.sampleRate());
        if (request.assisted)
            for (auto& gain : plan.matchGains) gain *= .28f;
    }
    // Loud unrestricted references can use a little more transient shaving.
    // Keep the same post-chain contrast, bass and true-peak checks.
    const float denseCrest = first.truePeakDb - std::max(focus.lufs, first.integratedLufs);
    const float loudTarget = request.freeMode && request.match && request.assisted
        ? std::clamp((result.targetLufs + 11.f) / 3.f, 0.f, 1.f) : 0.f;
    const float contour = project.sectionMatch && bassDriven && loudTarget > 0 && wanted > 0
        ? loudTarget * bassContour(source, reference) * std::clamp((project.lowShare - .4f) * 2.f, 0.f, 1.f) : 0.f;
    const float shave = std::clamp((crest - 9.f) * .35f, -2.f, style.clipDrive)
                        + loudTarget * std::clamp((denseCrest - 6.f) * .4f, 0.f, 1.1f);
    if (request.assisted)
    {
        if (! request.match)
        {
            auto preset = masterPlan(style, request.ceiling, first.integratedLufs, first.truePeakDb,
                                     first.correlation, focus.profile.audible ? &focus.profile : &first.profile, nullptr, request.freeMode);
            plan.matchGains = {.55f * preset.eq[0], .45f * preset.eq[0], 0, .4f * preset.eq[1],
                               .6f * preset.eq[1], 0, .55f * preset.eq[2], .45f * preset.eq[2]};
        }
        if (contour > 0)
        {
            // MAS-9. Match the upper bass and the leading edge together.
            // Keep the sub floor and the summed EQ guard. A full contour
            // reaches the EQ guard only on strong evidence of missing body.
            auto& body = plan.matchGains[1];
            body = std::lerp(std::max(-.45f, body), std::max(1.5f, body), contour);
        }
        limitTone(plan, engine.sampleRate(), bassDriven);
        // Keep the linked compressor light. Time its recovery to the beat, with
        // less widening for poorly correlated or already-wide material.
        const float release = std::clamp(.5f * style.release + (float) (7500. / std::max(30., tempo)), 70.f, 220.f);
        const float width = first.correlation < .15f ? 95.f : first.correlation < .5f ? 100.f : style.width;
        const float threshold = std::clamp(first.integratedLufs + 1.5f, -36.f, -5.f);
        plan.bus = {threshold, bassDriven ? std::min(1.25f, style.ratio) : style.ratio,
                    bassDriven ? std::max(30.f, style.attack) : style.attack, release, width,
                    bassDriven ? std::min(80.f, style.monoHz) : style.monoHz};
        if (request.match) matchBus(plan, source, reference, first.correlation, engine.sampleRate());
        if (contour > 0)
        {
            // Leave the band's existing stereo information above the
            // fundamental when the original signal is well correlated.
            if (first.correlation > .75f)
                plan.bus[devices::MasterBus::MonoHz] *= 1.f - .18f * contour;
            // Lift the upper harmonics only if presence is already needed.
            plan.tone[0] += .5f * contour * std::clamp(plan.tone[0] / 4.f, 0.f, 1.f);
            // The fast and slow power envelopes converge on sustained
            // notes. Use the available attack range before adding drive.
            plan.tone[3] = 3.f * contour;
        }
        for (size_t i = 0; i < plan.tone.size(); ++i)
            preview->bus.setParameter(devices::MasterBus::Presence + (int) i, plan.tone[i]);
        // Distribute large gain changes across stages. Spend available headroom
        // before the limiter and soften only the tops of high-crest transients.
        const float pre = std::clamp(std::min(wanted, -.3f - first.truePeakDb + shave), -12.f, 24.f);
        plan.clip = {pre, -.3f, std::clamp(style.knee * .5f, 6.f, 20.f), 0, 100, 0};
        plan.limiter[Limit::Lookahead] = style.attack >= 40 ? 5.f : 2.5f;
        const float recovery = std::clamp(release * (crest > 10 ? .65f : .9f), 60.f, 180.f);
        const float fastRelease = std::lerp(recovery, std::max(45.f, recovery * .52f), loudTarget);
        // Let the adaptive limiter's fast attack recovery handle the kick.
        // For sustained lows, allow more recovery time to avoid lifting the
        // tail into the next note. Bound that extension at a quarter.
        const float sustain = std::clamp((float) (8400. / std::max(30., tempo)), fastRelease, 1.25f * fastRelease);
        plan.limiter[Limit::Release] = std::lerp(fastRelease, sustain, contour);
        for (int j = 0; j < 6; ++j)
        {
            preview->bus.setParameter(j, plan.bus[(size_t) j]);
            preview->clip.setParameter(j, plan.clip[(size_t) j]);
            preview->limiter.setParameter(j, plan.limiter[(size_t) j]);
        }
        preview->clip.setBypassed(false);
        preview->bus.setBypassed(false);
    }
    for (int j = 0; j < 8; ++j) preview->eq.setParameter(j * Eq::Stride + Eq::Gain, plan.matchGains[(size_t) j]);
    preview->limiter.setBypassed(false);
    float pre = plan.clip[0];
    // Shifting a quiet recording up to its headroom costs no dynamic range.
    // Only the drive above that point needs a budget.
    // Allow brief extra peak reduction on transient-rich kicks. Discount
    // long breakdowns when estimating crest, so they do not increase drive.
    const float transientAllowance = std::clamp((denseCrest - 12.f) * 3.f, 0.f, 4.f);
    const float budget = request.assisted ? std::clamp(request.ceiling - first.truePeakDb + 9.f + transientAllowance, 0.f, 48.f) : 24.f;
    auto maxDrive = [&] { return std::min(24.f, budget - pre); };
    float drive = std::clamp(wanted - pre, -12.f, maxDrive());
    float lastDrive = drive, lastLufs = first.integratedLufs;
    float low = -12.f, high = maxDrive();
    float ceiling = plan.limiter[Limit::Ceiling], best = 1.e6f;
    bool bestWithinCeiling = false, backedOff = false;
    for (int pass = 0; pass < passes; ++pass)
    {
        if (cancel.load()) return {};
        preview->resetStages();
        preview->clip.setParameter(devices::MasterClipper::Drive, pre);
        preview->limiter.setParameter(Limit::Drive, drive);
        preview->limiter.setParameter(Limit::Ceiling, ceiling);
        preview->route.tap.delay.reset();
        engine.transport().setTempo(tempo);
        MasterSections sections(engine.sampleRate());
        auto measured = measure(engine, song, *preview, nullptr, sections, fraction * (float) (pass + 1), fraction, progress, cancel);
        if (cancel.load()) return {};
        if (measured.integratedLufs <= -70) break;
        const float error = result.targetLufs - measured.integratedLufs;
        const float overshoot = std::max(0.f, measured.truePeakDb - request.ceiling);
        // The EQ can add several dB to a kick or hi-hat. Check real reduction
        // after EQ and compression instead of treating that boost as headroom.
        const float excess = request.assisted ? std::max(0.f, preview->peakReduction[0] - std::max(0.f, shave) - .25f) : 0;
        const auto active = sections.focus(selection.dense);
        const auto& measuredTone = project.sectionMatch ? active.profile : measured.profile;
        const float afterContrast = contrast ? active.lufs - sections.level(selection.breaks) : 0;
        const float lostContrast = contrast ? std::max(0.f, project.beforeContrast * .72f - afterContrast - 1.f) : 0;
        const float lostRange = std::max(0.f, first.loudnessRange * .65f - measured.loudnessRange - 1.5f);
        const float lowChange = balance(measuredTone, 0) - balance(source, 0);
        // A deliberate lift in the mids changes the bass/mid ratio even
        // when the kick has retained its weight at equal perceived volume.
        const float levelShift = project.sectionMatch ? active.lufs - focus.lufs : measured.integratedLufs - first.integratedLufs;
        const float lowAtEqualLevel = db(measuredTone.energy[0]) - db(source.energy[0]) - levelShift;
        const float bassLoss = bassDriven ? std::max(0.f, -lowAtEqualLevel - 1.5f) : 0;
        const float extra = std::max(transientAllowance, 2.6f * loudTarget * preview->limiter.briefPeakWeight());
        const float overLimit = std::max(0.f, preview->peakReduction[1] - 6.f - extra);
        const float strain = request.assisted ? std::max({lostRange, lostContrast, bassLoss, overLimit}) : 0;
        float toneError = 0;
        if (request.match && request.assisted)
            for (size_t band : {0u, 2u})
            {
                if (reference.energy[band] < 1.e-9f || source.energy[band] < 1.e-9f) continue;
                const float desired = std::clamp(balance(reference, band) - balance(source, band),
                                                 band == 0 ? -4.5f : -3.f, band == 0 ? 2.f : 5.f);
                toneError += std::abs(balance(measuredTone, band) - balance(source, band) - desired);
            }
        const float score = std::abs(error) + 10 * overshoot + .2f * excess + 2.f * strain + .25f * toneError;
        // Even a sub-display-resolution overrun can clip a full-scale render.
        // Prefer any measured pass within the requested limit to one above it.
        const bool withinCeiling = measured.truePeakDb <= request.ceiling;
        if ((withinCeiling && ! bestWithinCeiling) || (withinCeiling == bestWithinCeiling && score < best))
        {
            bestWithinCeiling = withinCeiling;
            best = score;
            result.output = measured;
            result.peakReduction = preview->peakReduction;
            project.afterContrast = afterContrast;
            project.lowChange = lowChange;
            plan.clip[0] = pre;
            plan.limiter[Limit::Drive] = drive;
            plan.limiter[Limit::Ceiling] = ceiling;
        }
        if (pass == 0 && excess > 0 && pre > -12.f && drive < 24.f)
        {
            const float shift = std::min({excess, pre + 12.f, 24.f - drive});
            pre -= shift;
            high = maxDrive();
            drive = std::clamp(drive + shift + error, -12.f, high);
            lastDrive = drive;
            if (! withinCeiling) ceiling = std::max(-12.f, ceiling - overshoot - .1f);
            continue;
        }
        if (strain > .1f && drive > -12.f)
        {
            backedOff = true;
            high = drive;
            low = -12.f;
            lastDrive = drive;
            lastLufs = measured.integratedLufs;
            drive = std::max(low, drive - std::clamp(strain, .5f, 4.f));
            if (! withinCeiling) ceiling = std::max(-12.f, ceiling - overshoot - .1f);
            continue;
        }
        if (std::abs(error) < .08f && withinCeiling) break;
        // The limiter's dB-in to LU-out slope falls on dense mixes. Estimate
        // it from successive renders, bounding the search on both sides.
        const float delta = drive - lastDrive;
        const float slope = std::abs(delta) > .05f ? std::clamp((measured.integratedLufs - lastLufs) / delta, .12f, 1.5f) : .85f;
        lastDrive = drive;
        lastLufs = measured.integratedLufs;
        if (withinCeiling)
        {
            if (error > 0) low = drive;
            else high = drive;
        }
        else { low = -12.f; high = maxDrive(); }
        float next = std::clamp(drive + std::clamp(error / slope, -8.f, 8.f), low, high);
        if ((next <= low && low > -12.f) || (next >= high && (backedOff || high < maxDrive()))) next = (low + high) * .5f;
        if (std::abs(next - drive) < .01f && withinCeiling) break;
        drive = next;
        if (! withinCeiling) ceiling = std::max(-12.f, ceiling - overshoot - .1f);
    }
    project.protectedDynamics = request.assisted && result.output.integratedLufs < result.targetLufs - .5f
        && (backedOff || plan.clip[0] + plan.limiter[Limit::Drive] >= budget - .01f);
    if (result.output.integratedLufs <= -70) result.error = "The matched output could not be measured.";
    progress = 1;
    return result;
}
} // namespace sonora::engine
