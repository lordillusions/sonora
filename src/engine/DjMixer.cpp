#include "engine/DjMixer.h"
#include "engine/TempoAnalysis.h"
#include <numbers>

namespace sonora::engine
{
std::string DjAnalysis::key() const
{
    constexpr const char* names[]{"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    return root < 0 ? "—" : std::string(names[root]) + (minor ? " min" : " maj");
}

double DjAnalysis::compatibility(const DjAnalysis& other) const
{
    // Relative majors share a wheel position. Fifths are neighbours on the wheel.
    const int a = (root + (minor ? 3 : 0)) * 7, b = (other.root + (other.minor ? 3 : 0)) * 7;
    const int distance = std::abs(a - b) % 12;
    const double harmony = root < 0 || other.root < 0 ? .4 : 1. - std::min(distance, 12 - distance) / 6.;
    const double tempo = bpm > 0 && other.bpm > 0 ? std::exp(-12. * std::abs(std::log(bpm / other.bpm))) : .25;
    return 100. * (.45 * tempo + .32 * harmony + .23 * (1. - std::abs(energy - other.energy)));
}

DjAnalysis analyseDj(const juce::AudioBuffer<float>& audio, double rate)
{
    DjAnalysis result;
    if (rate <= 0 || audio.getNumChannels() == 0 || audio.getNumSamples() < 2) return result;
    result.duration = audio.getNumSamples() / rate;
    // Avoid beat-count inference from the artificial edges of an excerpt.
    const int length = std::min(audio.getNumSamples(), static_cast<int>(rate * 23.73));
    const int start = (audio.getNumSamples() - length) / 3;
    juce::AudioBuffer<float> excerpt(1, length);
    excerpt.copyFrom(0, 0, audio, 0, start, length);
    if (audio.getNumChannels() > 1)
    {
        excerpt.applyGain(.5f);
        excerpt.addFrom(0, 0, audio, 1, start, length, .5f);
    }
    const auto grid = estimateSampleTempo(excerpt, rate, 128, false);
    if (grid.bpm > 0 && grid.confidence >= .2)
    {
        result.bpm = grid.bpm;
        result.confidence = grid.confidence;
        const double period = 60. / result.bpm;
        result.beat = std::fmod(start / rate + grid.firstBeat, period);
    }
    // Subsampled Hann windows and a fixed 4-octave Goertzel bank: bounded cost even for long sets.
    const int stride = std::max(1, static_cast<int>(rate / 6000.));
    constexpr int n = 2048;
    std::array<double, 12> chroma{};
    double power = 0, lowPower = 0;
    int frames = 0;
    for (int offset = 0; offset + n * stride <= length && frames < 32; offset += std::max(n * stride, length / 32))
    {
        double low = 0;
        std::array<double, n> window{};
        for (int i = 0; i < n; ++i)
        {
            double v = 0;
            for (int k = 0; k < stride; ++k) v += excerpt.getSample(0, offset + i * stride + k);
            v /= stride;
            low += .16 * (v - low);
            power += v * v;
            lowPower += low * low;
            window[static_cast<size_t>(i)] = v * (.5 - .5 * std::cos(2 * std::numbers::pi * i / n));
        }
        for (int note = 36; note < 84; ++note)
        {
            const double hz = 440. * std::exp2((note - 69.) / 12.);
            const double coeff = 2. * std::cos(2 * std::numbers::pi * hz * stride / rate);
            double a = 0, b = 0;
            for (double v : window)
            {
                const double next = v + coeff * a - b;
                b = a; a = next;
            }
            chroma[static_cast<size_t>(note % 12)] += std::sqrt(std::max(0., a * a + b * b - coeff * a * b));
        }
        ++frames;
    }
    if (! frames || power < 1.e-6) return result;
    result.level = std::sqrt(power / (frames * n));
    result.energy = std::clamp((10. * std::log10(power / (frames * n)) + 36.) / 36. + .14 * lowPower / power, 0., 1.);
    double best = 0, second = 0;
    for (int key = 0; key < 24; ++key)
    {
        const auto tone = [&](int semitones) { return chroma[static_cast<size_t>((key + semitones) % 12)]; };
        const double score = tone(0) + .8 * tone(key < 12 ? 4 : 3) + .7 * tone(7) + .2 * tone(5);
        if (score > best)
        {
            second = best; best = score; result.root = key % 12; result.minor = key >= 12;
        }
        else second = std::max(score, second);
    }
    if (second > .985 * best) result.root = -1;
    return result;
}

DjFormat inspectDjFile(const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (! reader || reader->sampleRate <= 0 || reader->lengthInSamples <= 0) return {};
    DjFormat info;
    info.duration = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    auto name = file.getFileExtension().substring(1).toUpperCase();
    // Check the stream header. A container extension alone cannot establish losslessness.
    juce::FileInputStream in(file);
    char bytes[64]{};
    const int size = in.read(bytes, 64);
    const auto tag = [&](int at, const char* text) { return at + 4 <= size && std::memcmp(bytes + at, text, 4) == 0; };
    if (tag(0, "fLaC")) { info.lossless = true; name = "FLAC"; }
    else if (tag(0, "FORM") && tag(8, "AIFF")) { info.lossless = true; name = "AIFF"; }
    else if (tag(0, "RIFF") && tag(8, "WAVE"))
    {
        name = "WAV";
        in.setPosition(12);
        for (int chunk = 0; chunk < 64 && ! in.isExhausted(); ++chunk)
        {
            const auto id = in.readInt(), length = in.readInt();
            if (length < 0) break;
            if (id == 0x20746d66) // fmt
            {
                int code = static_cast<unsigned short>(in.readShort());
                if (code == 65534 && length >= 40) { in.skipNextBytes(22); code = in.readShort(); }
                info.lossless = code == 1 || code == 3;
                break;
            }
            if (! in.setPosition(in.getPosition() + length + (length & 1))) break;
        }
    }
    else if (reader->getFormatName().containsIgnoreCase("mp3")) name = "MP3";
    const auto rate = juce::String(reader->sampleRate / 1000., 1).trimCharactersAtEnd("0").trimCharactersAtEnd(".");
    const auto detail = info.lossless ? "lossless  " + juce::String(reader->bitsPerSample) + " bit"
                                     : "~" + juce::String(static_cast<int>(std::min(99999., std::round(.008 * static_cast<double>(file.getSize()) / info.duration)))) + " kbps";
    info.label = (name + "  " + detail + "  " + rate + " kHz").toStdString();
    return info;
}

// DJ-5. The excerpt gives a tempo prior. The decoded deck supplies real low-end
// attacks, including after an unmetered intro and on either side of a breakdown.
namespace
{
struct Attack
{
    double time, strength;
};

// The bass envelope identifies the drum, but the loudest part of the body
// can be tens of milliseconds behind its attack. Locate that attack in the
// original samples. Using two short windows rejects sustained synth notes.
struct AttackEnergy { double edge = 0, body = 0; };

double refineAttack(const DjTrack& track, double coarse, std::vector<AttackEnergy>& sums)
{
    const auto& audio = track.audio;
    const double rate = track.rate;
    const int centre = juce::roundToInt(coarse * rate);
    const int lo = std::max(0, centre - juce::roundToInt(.036 * rate));
    const int hi = std::min(audio.getNumSamples(), centre + juce::roundToInt(.022 * rate));
    const int shortWindow = std::max(3, juce::roundToInt(rate * .0008));
    const int clickWindow = std::max(3, juce::roundToInt(rate * .00035));
    const int before = shortWindow * 6, after = shortWindow * 9;
    const int start = std::max(0, lo - before * 2);
    const auto alpha = [rate](double hz) { return 1. - std::exp(-2 * std::numbers::pi * hz / rate); };
    const double sub = alpha(260), top = alpha(5400), highPass = alpha(950);
    // Window sums use source sample positions (including the file's leading silence).
    sums.resize(static_cast<size_t>(hi - start + 1));
    double slow = 0, fast = 0, edgeLow = 0, edgeLow2 = 0;
    for (int i = start; i < hi; ++i)
    {
        const double x = .5 * (audio.getSample(0, i) + audio.getSample(1, i));
        slow += sub * (x - slow);
        fast += top * (x - fast);
        auto& next = sums[static_cast<size_t>(i - start + 1)];
        next = sums[static_cast<size_t>(i - start)];
        edgeLow += highPass * (fast - edgeLow);
        const double hp = fast - edgeLow;
        edgeLow2 += highPass * (hp - edgeLow2);
        next.edge += (hp - edgeLow2) * (hp - edgeLow2);
        next.body += slow * slow;
    }
    const auto at = [&](int sample) { return sums[static_cast<size_t>(std::max(0, sample - start))]; };
    int bestEdge = centre, bestBody = centre;
    double edgeScore = 0, bodyScore = 0;
    for (int i = lo; i + after <= hi; ++i)
    {
        const auto past = at(i - before), now = at(i), click = at(i + clickWindow), sustain = at(i + after);
        const double noise = (now.edge - past.edge) / before;
        const double edge = (click.edge - now.edge) / clickWindow;
        const double rise = (sustain.body - now.body) / after - (now.body - past.body) / before;
        if (rise > bodyScore) { bodyScore = rise; bestBody = i; }
        // A bright transient must emerge above the local bed. Favour a
        // leading click over percussion arriving after the kick.
        const double score = (edge - 1.65 * noise) / std::sqrt(edge + 1.e-9);
        if (score > edgeScore) { edgeScore = score; bestEdge = i; }
    }
    if (edgeScore > .007 && bestEdge <= bestBody + shortWindow * 4)
        return bestEdge / rate;
    // Rounded, clickless kicks: use the leading rise of low-band energy.
    const int floor = std::max(lo, bestBody - before * 2);
    const double base = (at(floor).body - at(floor - before).body) / before;
    for (int i = floor; i < bestBody + before && i + shortWindow < hi; ++i)
        if ((at(i + shortWindow).body - at(i).body) / shortWindow > base + bodyScore * .075)
            return i / rate;
    return coarse;
}

void refineGrid(std::vector<double>& kicks, const DjTrack& track, double& beat)
{
    std::vector<double> offsets;
    offsets.reserve(kicks.size());
    std::vector<AttackEnergy> sums;
    for (double time : kicks) offsets.push_back(refineAttack(track, time, sums) - time);
    // Isolated claps, fills and noisy sections should not pull the transport
    // off the train of attacks on either side. Use a local median residual.
    std::vector<double> refined(kicks.size());
    for (size_t i = 0; i < kicks.size(); ++i)
    {
        std::array<double, 17> residuals{};
        int count = 0;
        for (size_t j = i > 8 ? i - 8 : 0; j < std::min(kicks.size(), i + 9); ++j)
        {
            const double distance = kicks[j] - kicks[i];
            if (std::abs(distance) < beat * 12)
                residuals[static_cast<size_t>(count++)] = std::remainder(distance, beat) + offsets[j];
        }
        std::sort(residuals.begin(), residuals.begin() + count);
        const double median = residuals[static_cast<size_t>(count / 2)];
        const double offset = std::abs(offsets[i] - median) < .004 ? offsets[i] : median;
        refined[i] = std::max(0., kicks[i] + offset);
    }
    kicks.swap(refined);
    // Refit the period after moving from bass peaks to attack times.
    std::vector<double> periods;
    const size_t span = std::min<size_t>(96, kicks.size() / 2);
    for (size_t i = span; i < kicks.size(); ++i)
    {
        const double seconds = kicks[i] - kicks[i - span];
        const double beats = std::round(seconds / beat);
        if (beats >= 4 && beats <= 160 && std::abs(seconds - beats * beat) < .030)
            periods.push_back(seconds / beats);
    }
    if (periods.size() >= 4)
    {
        auto middle = periods.begin() + static_cast<std::ptrdiff_t>(periods.size() / 2);
        std::nth_element(periods.begin(), middle, periods.end());
        beat = *middle;
    }
}

void findKicks(DjTrack& track, const std::vector<float>& power, double step)
{
    auto& a = track.analysis;
    if (power.size() < 300) return;
    const int n = static_cast<int>(power.size());
    std::vector<double> sum(power.size() + 1);
    for (int i = 0; i < n; ++i) sum[static_cast<size_t>(i + 1)] = sum[static_cast<size_t>(i)] + power[static_cast<size_t>(i)];
    const auto mean = [&](int from, int to) {
        return (sum[static_cast<size_t>(std::min(n, to))] - sum[static_cast<size_t>(std::max(0, from))]) / (to - from);
    };
    std::vector<Attack> attacks;
    for (int i = 0; i + 20 < n; ++i)
    {
        const double before = mean(i - 20, i), body = mean(i, i + 20);
        // A sustained bass note and a short click both make poor timing anchors.
        if (body <= before * 1.9 + 1.e-7 || mean(i + 6, i + 17) < body * .07) continue;
        const double strength = (body - before) * body / (body + mean(i + 35, i + 75));
        const double time = i * step;
        if (! attacks.empty() && time - attacks.back().time < .15)
        {
            if (strength > attacks.back().strength) attacks.back() = {time, strength};
        }
        else attacks.push_back({time, strength});
    }
    if (attacks.size() < 4) return;
    std::vector<double> strengths;
    for (const auto& hit : attacks) strengths.push_back(hit.strength);
    const auto p = strengths.begin() + static_cast<std::ptrdiff_t>(strengths.size() * 3 / 4);
    std::nth_element(strengths.begin(), p, strengths.end());
    const double floor = *p * .055;
    std::erase_if(attacks, [floor](const auto& h) { return h.strength < floor; });
    if (attacks.size() < 4) return;

    // Vote for the most frequent kick interval, including intervening hats.
    // This also supplies a clock if the tempo excerpt happened to be a breakdown.
    std::array<int, 801> votes{};
    for (size_t i = 0; i < attacks.size(); ++i)
        for (size_t j = i + 1; j < attacks.size(); ++j)
        {
            const int ms = juce::roundToInt(1000 * (attacks[j].time - attacks[i].time));
            if (ms > 784) break;
            if (ms < 300) continue;
            for (int k = -14; k <= 14; ++k) votes[static_cast<size_t>(ms + k)] += 15 - std::abs(k);
        }
    const auto winner = std::max_element(votes.begin(), votes.end());
    const double pulse = static_cast<double>(winner - votes.begin()) * .001;
    double beat = a.bpm > 0 ? 60. / a.bpm : 0;
    if (pulse > 0 && (beat <= 0 || *winner > static_cast<int>(attacks.size()) * 6))
    {
        // Prefer the measured tempo for near ties until the regression below.
        if (std::abs(pulse - beat) > .012) beat = pulse;
    }
    if (beat < .29 || beat > 1.05) return;
    auto nearest = [&](double time) -> const Attack* {
        auto it = std::lower_bound(attacks.begin(), attacks.end(), time,
                                   [](const auto& hit, double t) { return hit.time < t; });
        if (it != attacks.begin() && (it == attacks.end() || time - (it - 1)->time < it->time - time)) --it;
        return std::abs(it->time - time) < .032 ? &*it : nullptr;
    };
    // Score complete runs, not a single early thump. Competing offbeat runs
    // are separated by strength, then we walk back to the first supported kick.
    double best = 0, anchor = 0;
    for (const auto& hit : attacks)
    {
        int count = 0;
        double score = 0;
        for (int j = 0; j < 8; ++j)
            if (const auto* h = nearest(hit.time + j * beat))
            {
                ++count;
                score += std::min(2., std::sqrt(h->strength / *p));
            }
        if (count >= 4 && score > best) { best = score; anchor = hit.time; }
    }
    if (best <= 0) return;
    // Estimate the clock from long baselines. This avoids accumulating the
    // rounding error of a one- or two-millisecond onset measurement per beat.
    for (int span : {8, 32, 96})
    {
        std::vector<double> periods;
        for (const auto& hit : attacks)
            if (const auto* later = nearest(hit.time + span * beat))
                periods.push_back((later->time - hit.time) / span);
        if (periods.size() < 4) continue;
        auto middle = periods.begin() + static_cast<std::ptrdiff_t>(periods.size() / 2);
        std::nth_element(periods.begin(), middle, periods.end());
        beat = *middle;
    }
    auto kicks = std::make_shared<std::vector<double>>();
    for (const auto& hit : attacks)
    {
        if (std::abs(std::remainder(hit.time - anchor, beat)) > .07) continue;
        if (! nearest(hit.time - beat) && ! nearest(hit.time + beat)) continue;
        if (kicks->empty() && (! nearest(hit.time + beat) || ! nearest(hit.time + 2 * beat))) continue;
        kicks->push_back(hit.time);
    }
    if (kicks->size() < 4) return;
    refineGrid(*kicks, track, beat);
    a.kicks = kicks;
    a.bpm = 60. / beat;
    a.beat = std::fmod(kicks->front(), beat);
    a.intro = kicks->front();
}

double nearestKick(const DjAnalysis& a, double time)
{
    if (! a.kicks || a.kicks->empty()) return time;
    const auto& hits = *a.kicks;
    auto it = std::lower_bound(hits.begin(), hits.end(), time);
    if (it != hits.begin() && (it == hits.end() || time - *(it - 1) < *it - time)) --it;
    return std::abs(*it - time) <= .075 ? *it : time;
}
}

// The full deck pass measures 20 ms RMS and bass envelopes while it builds the overview.
// Pick a grid anchor near the first sustained sound, and favour a late eight-bar boundary
// where the arrangement thins out. Neither silence at the end nor intro padding is mixed.
static void findSections(DjAnalysis& a, const std::vector<double>& levels, const std::vector<double>& bass)
{
    if (levels.empty()) return;
    const double step = a.duration / static_cast<double>(levels.size());
    const double threshold = *std::max_element(levels.begin(), levels.end()) * .0025;
    auto hot = [&](double x) { return x > threshold; };
    const auto first = std::find_if(levels.begin(), levels.end(), hot);
    if (first == levels.end()) return;
    const auto last = std::find_if(levels.rbegin(), levels.rend(), hot);
    const double onset = step * static_cast<double>(first - levels.begin());
    a.end = a.duration - step * static_cast<double>(last - levels.rbegin());
    if (! a.kicks) a.intro = onset;
    if (a.bpm <= 0 || a.end - onset < 12.) return;
    const double beat = 60. / a.bpm;
    if (! a.kicks) a.intro = std::max(0., a.beat + std::round((onset - a.beat) / beat) * beat);
    const double phrase = 32 * beat;
    const auto mean = [&](const std::vector<double>& envelope, double t) {
        const size_t start = std::min(envelope.size(), static_cast<size_t>(std::max(0., t) / step));
        const size_t end = std::min(envelope.size(), start + static_cast<size_t>(8 * beat / step));
        double sum = 0;
        for (auto j = start; j < end; ++j) sum += envelope[j];
        return sum / static_cast<double>(std::max<size_t>(1, end - start));
    };
    double best = .15;
    for (double t = a.intro + phrase; t + 16 * beat < a.end; t += phrase)
    {
        if (t < a.end * .63 || a.end - t > 3 * phrase) continue;
        const auto drop = [&](const auto& v) {
            const double before = mean(v, t - 8 * beat);
            return (before - mean(v, t)) / (before + 1.e-9);
        };
        const double score = .6 * drop(levels) + .4 * drop(bass) - .1 * std::abs((a.end - t) / phrase - 1.);
        if (score > best && mean(levels, t) > threshold) { best = score; a.outro = t; }
    }
}

DjTrack::Spectrum DjTrack::spectrumAt(double seconds) const noexcept
{
    if (spectrum.empty() || spectrumStep <= 0) return {};
    const double pos = std::clamp(seconds / spectrumStep, 0., static_cast<double>(spectrum.size() - 1));
    const auto i = static_cast<size_t>(pos);
    const float t = static_cast<float>(pos - static_cast<double>(i));
    const auto& a = spectrum[i];
    const auto& b = spectrum[std::min(i + 1, spectrum.size() - 1)];
    return {std::lerp(a.mid, b.mid, t), std::lerp(a.high, b.high, t)};
}

// Centred two-bar RMS follows the actual transition material without chasing
// every hat. Stereo channel powers are summed so wide sounds are represented.
static void smoothSpectrum(DjTrack& track, int hop)
{
    track.spectrumStep = hop / track.rate;
    const auto bpm = track.analysis.bpm;
    const int radius = juce::roundToInt((bpm > 0 ? 240. / bpm : 2.) / track.spectrumStep);
    const auto& bins = track.spectrum;
    std::vector<DjTrack::Spectrum> envelope(bins.size());
    double mids = 0, highs = 0;
    int left = 0, right = 0;
    for (int i = 0; i < static_cast<int>(bins.size()); ++i)
    {
        while (right <= i + radius && right < static_cast<int>(bins.size()))
        {
            const auto bin = bins[static_cast<size_t>(right++)];
            mids += bin.mid; highs += bin.high;
        }
        while (left < i - radius)
        {
            const auto bin = bins[static_cast<size_t>(left++)];
            mids -= bin.mid; highs -= bin.high;
        }
        const double count = 2. * hop * (right - left);
        envelope[static_cast<size_t>(i)] = {static_cast<float>(std::sqrt(std::max(0., mids / count))),
                                           static_cast<float>(std::sqrt(std::max(0., highs / count)))};
    }
    track.spectrum.swap(envelope);
}

std::unique_ptr<DjTrack> readDjTrack(const juce::File& file, bool full)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (! reader || reader->sampleRate < 8000 || reader->sampleRate > 192000 || reader->lengthInSamples < 2
        || reader->lengthInSamples > 48000000 || reader->numChannels == 0) return {};
    auto track = std::make_unique<DjTrack>();
    const double rate = track->rate = reader->sampleRate;
    const int total = static_cast<int>(reader->lengthInSamples);
    const int count = full ? total : std::min(total, static_cast<int>(rate * 23.73));
    const int start = (total - count) / 3;
    track->audio.setSize(full ? 2 : 1, count);
    // An MP3's declared length can run a fraction of a second past its last decodable frame, and the
    // decoder reports that as a failed read (leaving silence there). Only a failure before the last second is an error.
    const int tail = full && count > 2 * static_cast<int>(rate) ? static_cast<int>(rate) : 0;
    if (! reader->read(&track->audio, 0, count - tail, start, true, full)) return {};
    if (tail > 0) reader->read(&track->audio, count - tail, tail, start + count - tail, true, full);
    if (full && reader->numChannels == 1) track->audio.copyFrom(1, 0, track->audio, 0, 0, count);
    track->analysis = analyseDj(track->audio, rate);
    track->analysis.duration = total / rate;
    if (! full)
    {
        track->audio.setSize(0, 0);
        return track;
    }
    const int hop = static_cast<int>(rate * .02);
    std::vector<double> levels(static_cast<size_t>((count + hop - 1) / hop)), low(levels.size());
    const int frame = static_cast<int>(rate * .002);
    std::vector<float> power(static_cast<size_t>((count + frame - 1) / frame));
    track->spectrum.resize(levels.size());
    float lowState[2]{}, highState[2]{}, lowLeak[2]{}, midLeak[2]{};
    const float upper = static_cast<float>(1. - std::exp(-2 * std::numbers::pi * 2600. / rate));
    float bass = 0, filtered = 0, sub = 0;
    const float reject = static_cast<float>(1. - std::exp(-2 * std::numbers::pi * 32. / rate));
    const float alpha = static_cast<float>(1. - std::exp(-2 * std::numbers::pi * 160. / rate));
    for (int i = 0; i < count; ++i)
    {
        auto& peak = track->peaks[static_cast<size_t>(i) * track->peaks.size() / static_cast<size_t>(count)];
        const float v = .5f * (track->audio.getSample(0, i) + track->audio.getSample(1, i));
        auto& bin = track->spectrum[static_cast<size_t>(i / hop)];
        for (int ch = 0; ch < 2; ++ch)
        {
            const float sample = track->audio.getSample(ch, i);
            lowState[ch] += alpha * (sample - lowState[ch]);
            highState[ch] += upper * (sample - highState[ch]);
            // Measure above the rumble and kick fundamental. A second pole
            // prevents a loud sub or a pad from masquerading as hats.
            const float body = highState[ch] - lowState[ch], air = sample - highState[ch];
            lowLeak[ch] += alpha * (body - lowLeak[ch]);
            midLeak[ch] += upper * (air - midLeak[ch]);
            const float mid = body - lowLeak[ch], high = air - midLeak[ch];
            bin.mid += mid * mid; bin.high += high * high;
        }
        bass = .5f * (lowState[0] + lowState[1]);
        filtered += alpha * (bass - filtered);
        sub += reject * (filtered - sub);
        power[static_cast<size_t>(i / frame)] += (filtered - sub) * (filtered - sub);
        levels[static_cast<size_t>(i / hop)] += v * v;
        low[static_cast<size_t>(i / hop)] += bass * bass;
        peak.bass = std::max(peak.bass, std::abs(bass));
        peak.level = std::max(peak.level, std::abs(v));
    }
    findKicks(*track, power, frame / rate);
    smoothSpectrum(*track, hop);
    findSections(track->analysis, levels, low);
    return track;
}

DjMixer::State DjMixer::status() const { const juce::ScopedLock guard(lock_); return state_; }
void DjMixer::load(int d, std::unique_ptr<DjTrack> audio)
{
    auto fresh = ! effects_[d] && audio ? std::make_unique<Effects>() : nullptr;
    const juce::ScopedLock guard(lock_);
    if (fresh) effects_[d].swap(fresh);
    audio_[d].swap(audio);
    grains_[d] = {};
    if (effects_[d]) effects_[d]->reset();
    // Keep physical knob positions across track loads, including live MIDI changes.
    auto& slot = state_.decks[d];
    slot.seconds = 0; slot.speed = 1; slot.matchGain = 1;
    slot.playing = slot.roll = false; slot.peak = 0;
    if (state_.finished == d) state_.finished = -1;
    state_.fading = false;
    if (audio_[d] && state_.automatic && state_.startPending && ! state_.decks[1 - d].playing)
    {
        state_.lead = d; state_.crossfade = d;
        state_.decks[d].playing = true;
        state_.startPending = false;
    }
    replan();
}
void DjMixer::play(int d)
{
    const juce::ScopedLock guard(lock_);
    if (! audio_[d]) return;
    auto& deck = state_.decks[d];
    if (! deck.playing && ! state_.decks[1 - d].playing)
    {
        state_.lead = d; state_.crossfade = d;
    }
    if (deck.seconds * audio_[d]->rate >= audio_[d]->audio.getNumSamples() - 1) deck.seconds = 0;
    if (state_.finished == d) state_.finished = -1;
    if (state_.fading)
    {
        state_.automatic = false;
        state_.lead = 1 - d;
    }
    deck.playing = ! deck.playing;
    state_.startPending = state_.fading = false;
    replan();
}
void DjMixer::cue(int d)
{
    const juce::ScopedLock guard(lock_);
    state_.decks[d].seconds = 0; state_.decks[d].playing = false; state_.decks[d].speed = 1;
    state_.decks[d].matchGain = 1;
    if (state_.finished == d) state_.finished = -1;
    if (state_.fading)
    {
        state_.lead = 1 - d;
        state_.crossfade = state_.lead;
        state_.automatic = false;
    }
    grains_[d] = {};
    if (effects_[d]) effects_[d]->reset();
    state_.decks[d].roll = false;
    state_.fading = false;
    replan();
}
void DjMixer::seek(int d, double fraction)
{
    const juce::ScopedLock guard(lock_);
    if (audio_[d]) state_.decks[d].seconds = std::clamp(fraction, 0., 1.) * audio_[d]->analysis.duration;
    grains_[d] = {};
    if (effects_[d]) effects_[d]->reset();
    if (state_.fading)
    {
        // A manual seek invalidates the remaining kick anchors.
        state_.plan.kickLocked = false;
        followSpeed_ = state_.decks[1 - state_.lead].speed;
    }
    else replan();
}
void DjMixer::trim(int d, float gain)
{
    const juce::ScopedLock guard(lock_);
    state_.decks[d].gain = std::clamp(gain, 0.f, 1.25f);
}
void DjMixer::crossfade(double value)
{
    const juce::ScopedLock guard(lock_);
    state_.fading = state_.automatic = false;
    state_.crossfade = std::clamp(value, 0., 1.);
    state_.lead = value < .5 ? 0 : 1;
    state_.startPending = false;
    replan();
}
void DjMixer::automatic(bool on)
{
    const juce::ScopedLock guard(lock_);
    state_.automatic = on;
    if (on && state_.decks[1 - state_.lead].playing && ! state_.decks[state_.lead].playing)
        state_.lead = 1 - state_.lead;
    if (on && ! state_.fading && ! state_.decks[1 - state_.lead].playing)
        state_.crossfade = state_.lead;
    if (! on) state_.startPending = false;
    if (! state_.fading) replan();
}
void DjMixer::stop()
{
    const juce::ScopedLock guard(lock_);
    for (auto& deck : state_.decks) deck.playing = false;
    state_.startPending = state_.automatic = state_.fading = false;
    replan();
}
DjMixer::Plan DjMixer::plan(const DjAnalysis& a, const DjAnalysis& b, double speed, double now, bool early, int requestedBars)
{
    Plan p;
    const double end = a.end > a.intro + 1 ? a.end : a.duration;
    const double ratio = b.bpm > 0 ? a.bpm * speed / b.bpm : 0;
    const bool grids = a.kicks && b.kicks && ! a.kicks->empty() && ! b.kicks->empty();
    p.matched = grids ? ratio >= .8 && ratio <= 1.24 : ratio >= .94 && ratio <= 1.06;
    p.speed = p.matched ? ratio : 1.;
    p.entry = b.kicks && ! b.kicks->empty() ? b.kicks->front() : b.intro;
    const double beat = a.bpm > 0 ? 60. / a.bpm : .5;
    const double bar = beat * 4;
    const double incoming = (b.end > p.entry + 1 ? b.end : b.duration) - p.entry;
    const double available = std::min({(end - a.intro) * (grids ? .72 : .36), end - now,
                                       incoming * (grids ? .65 : .4) * speed / p.speed});
    // No reliable pulse on either deck: limit the unquantised fallback.
    const int limit = p.matched ? std::clamp(requestedBars, 1, 32) : 2;
    for (int bars : {32, 16, 8, 4, 2, 1})
        if (bars <= limit && bars * bar <= available + .025) { p.bars = bars; break; }
    const double length = p.bars ? p.bars * bar : std::min(available, 6.);
    p.start = end - length;
    if (early)
    {
        p.start = now;
        if (a.bpm > 0 && now + bar < end)
            p.start = a.intro + std::ceil((now - a.intro) / bar - 1.e-6) * bar;
    }
    else if (p.bars && a.bpm > 0)
    {
        const double stride = bar * std::min(4, p.bars);
        p.start = a.intro + std::floor((end - length - a.intro) / stride + .001) * stride;
        if (a.outro > a.intro && p.matched && end - a.outro >= length - .03 && end - a.outro <= length + stride)
            p.start = a.outro;
    }
    p.start = std::max(now, p.start);
    if (grids && p.matched)
    {
        // Find an actual outgoing kick. Prefer a phrase boundary with audible
        // drums through the low exchange, rather than the start of a breakdown.
        const auto& kicks = *a.kicks;
        double best = -1.e10, selected = p.start;
        auto first = std::lower_bound(kicks.begin(), kicks.end(), early ? now : std::max(now, p.start - 16 * bar));
        for (auto it = first; it != kicks.end() && *it < end; ++it)
        {
            const double time = *it;
            if (early && time > now + bar + .05 && best > -1.e10) break;
            const auto index = std::llround((time - a.intro) / beat);
            const double phrase = index % 16 == 0 ? 3. : index % 4 == 0 ? 2. : 0.;
            const auto hits = [&](double until) {
                return static_cast<double>(std::lower_bound(it, kicks.end(), until) - it);
            };
            const double density = hits(time + length * .55) / std::max(1., length * .55 / beat);
            const double penalty = std::max(0., time + length - end - .03) / beat;
            const double score = (early ? (index % 4 == 0 ? 3. : 0.) : phrase + 5 * density)
                - std::abs(time - p.start) / bar - penalty * 2.;
            if (score > best) { best = score; selected = time; p.kickLocked = true; }
        }
        if (p.kickLocked) p.start = selected;
    }
    p.duration = std::max(.001, std::min(length, end - p.start) / speed);
    if (p.bars && p.duration * speed < length - .05)
        p.bars = std::max(0, static_cast<int>(std::floor(p.duration * speed / bar)));
    return p;
}

void DjMixer::setMixBars(int bars)
{
    const juce::ScopedLock guard(lock_);
    state_.mixBars = bars <= 8 ? 8 : bars <= 16 ? 16 : 32;
    if (state_.fading) return;
    if (state_.mixQueued) mixNow();
    else replan();
}

// The fader opens the incoming channel gently, sustains the blend, and closes
// the outgoing tail. Three separate envelopes steer the spectral handoff.
DjMixer::Bands DjMixer::mixBands(double progress, bool incoming) noexcept
{
    const auto ramp = [progress](double start, double end) {
        const double t = std::clamp((progress - start) / (end - start), 0., 1.);
        return t * t * (3. - 2. * t);
    };
    const auto weight = [incoming](double amount) {
        return static_cast<float>(std::sin((incoming ? amount : 1. - amount) * std::numbers::pi / 2.));
    };
    const double low = ramp(.08, .55);
    // Correlated kicks add in amplitude. Use complementary low gains, then
    // equal power for the less correlated instruments and air above them.
    return {static_cast<float>(incoming ? low : 1. - low),
            weight(.22 * ramp(0, .30) + .78 * ramp(.265, .945)),
            weight(.23 * ramp(0, .34) + .77 * ramp(.445, 1.))};
}

// Measure spectral contrast after automatic level matching and before the
// performer's EQ. The level path is geometric between the two local RMS values.
// For equal levels this reduces exactly to the ordinary equal-power law.
void DjMixer::updateBands(int lead, double progress, double rate) noexcept
{
    const int next = 1 - lead;
    auto& a = state_.mix[lead];
    auto& b = state_.mix[next];
    a = mixBands(progress, false);
    b = mixBands(progress, true);
    if (balanceCountdown_ <= 0)
    {
        const auto& from = state_.decks[lead];
        const auto& to = state_.decks[next];
        const auto source = audio_[lead]->spectrumAt(from.seconds);
        const auto dest = audio_[next]->spectrumAt(to.seconds);
        const auto contrast = [&](float x, float y) {
            x *= from.matchGain;
            y *= to.matchGain;
            if (std::min(x, y) < .0001f) return 0.f;
            // Regularise near silence and limit correction for sparse intros.
            return std::clamp(std::log((y + .001f) / (x + .001f)), -1.04f, 1.04f);
        };
        balanceTarget_ = {contrast(source.mid, dest.mid), contrast(source.high, dest.high)};
        if (fadeSeconds_ <= 2. / rate) balance_ = balanceTarget_;
        balanceCountdown_ = std::max(1, static_cast<int>(rate / 50));
    }
    --balanceCountdown_;
    const float smoothing = static_cast<float>(std::min(1., 5. / rate));
    const auto adapt = [&](float& current, float target, float& outgoing, float& incoming, float start) {
        current += smoothing * (target - current);
        if (std::abs(current) < .00001f) return;
        // Spread a tonal difference over a longer interval than the actual
        // swap. This is especially useful when the incoming track is darker.
        const float t = std::clamp((static_cast<float>(progress) - start) / (1.f - start), 0.f, 1.f);
        const float share = .8f * t * t * (3.f - 2.f * t) + .2f * incoming * incoming;
        // Keep the quieter side present, with no more than 2 dB of lift.
        outgoing *= std::exp(std::min(.23f, current * share));
        incoming *= std::exp(std::min(.23f, -current * (1 - share)));
    };
    adapt(balance_.mid, balanceTarget_.mid, a.mid, b.mid, .07f);
    adapt(balance_.high, balanceTarget_.high, a.high, b.high, .19f);
}

void DjMixer::followKick(int lead) noexcept
{
    const auto& a = audio_[lead]->analysis;
    const auto& b = audio_[1 - lead]->analysis;
    const auto& p = state_.plan;
    const double target = p.start + (++syncBeat_) * 60. / a.bpm;
    const double destination = p.entry + syncBeat_ * 60. / b.bpm;
    const double remaining = (nearestKick(a, target) - state_.decks[lead].seconds) / state_.decks[lead].speed;
    nextSync_ = fadeSeconds_ + std::max(.05, remaining);
    if (remaining > .08)
        followSpeed_ = std::clamp((nearestKick(b, destination) - state_.decks[1 - lead].seconds) / remaining,
                                  p.speed * .975, p.speed * 1.025);
}

void DjMixer::replan()
{
    state_.mixQueued = false;
    const int d = state_.lead;
    state_.plan = audio_[d] && audio_[1 - d] && state_.finished != 1 - d ? plan(audio_[d]->analysis, audio_[1 - d]->analysis,
        state_.decks[d].speed, state_.decks[d].seconds, false, state_.mixBars) : Plan{};
}
void DjMixer::mixNow()
{
    const juce::ScopedLock guard(lock_);
    const int d = state_.lead;
    if (! audio_[d] || ! audio_[1 - d] || state_.fading || state_.finished == 1 - d) return;
    if (! state_.decks[d].playing) play(d);
    state_.plan = plan(audio_[d]->analysis, audio_[1 - d]->analysis, state_.decks[d].speed, state_.decks[d].seconds, true, state_.mixBars);
    state_.mixQueued = true;
    if (! state_.decks[1 - d].playing) state_.crossfade = d;
}
void DjMixer::transition(const Plan& p)
{
    const int from = state_.lead, to = 1 - from;
    const auto& a = audio_[from]->analysis;
    const auto& b = audio_[to]->analysis;
    auto& next = state_.decks[to];
    const bool silent = std::abs(state_.crossfade - from) < .001;
    if (! next.playing || silent)
    {
        next.seconds = p.entry;
        next.speed = p.speed;
        grains_[to] = {};
        effects_[to]->reset();
        next.matchGain = a.level > .001 && b.level > .001
            ? static_cast<float>(std::clamp(a.level * state_.decks[from].matchGain / b.level, .71, 1.41)) : 1.f;
        next.playing = true;
    }
    else
    {
        // Respect a live manual blend. Never rewind an audible incoming deck.
        state_.plan.kickLocked = false;
        state_.plan.matched = false;
    }
    fadeDuration_ = std::max(.001, std::min({p.duration, (a.duration - state_.decks[from].seconds) / state_.decks[from].speed,
                                            (b.duration - next.seconds) / next.speed}));
    fadeSeconds_ = (from == 0 ? state_.crossfade : 1. - state_.crossfade) * fadeDuration_;
    balance_ = balanceTarget_ = {};
    balanceCountdown_ = 0;
    followSpeed_ = next.speed;
    nextSync_ = 0;
    syncBeat_ = 0;
    state_.fading = true;
    state_.mixQueued = false;
}
void DjMixer::render(float* const* outputs, int channels, int count, double rate) noexcept
{
    if (rate <= 0 || channels <= 0 || (! state_.decks[0].playing && ! state_.decks[1].playing)) return;
    for (auto& deck : state_.decks) deck.peak *= .88f;
    const double dt = 1. / rate;
    for (int i = 0; i < count; ++i)
    {
        const int lead = state_.lead;
        const auto& outgoing = state_.decks[lead];
        if ((state_.automatic || state_.mixQueued) && ! state_.fading && outgoing.playing && audio_[1 - lead]
            && (state_.mixQueued || state_.finished != 1 - lead) && outgoing.seconds >= state_.plan.start)
            transition(state_.plan);
        if (state_.fading)
        {
            if (state_.plan.kickLocked && fadeSeconds_ >= nextSync_) followKick(lead);
            fadeSeconds_ += dt;
            const double t = std::min(1., fadeSeconds_ / fadeDuration_);
            state_.crossfade = lead == 0 ? t : 1. - t;
            if (state_.plan.matched) updateBands(lead, t, rate);
            if (t >= 1.)
            {
                state_.decks[lead].playing = false; state_.decks[lead].seconds = 0;
                state_.finished = lead; state_.lead = 1 - lead; state_.fading = false;
                state_.decks[lead].roll = false;
                grains_[lead] = {};
                effects_[lead]->reset();
                state_.plan = {};
            }
        }
        float mix[2]{};
        for (int d = 0; d < 2; ++d)
        {
            auto& deck = state_.decks[d];
            if (! deck.playing) continue;
            const auto& track = *audio_[d];
            const double pos = deck.seconds * track.rate;
            const int index = static_cast<int>(pos);
            if (index >= track.audio.getNumSamples() - 1)
            {
                deck.playing = false;
                if (d == lead && state_.automatic && ! state_.fading) state_.finished = d;
                continue;
            }
            float samples[2]{};
            const double speed = state_.fading && d != lead ? followSpeed_ : deck.speed;
            grains_[d].read(track, pos, rate, speed, samples);
            const float blend = static_cast<float>(d ? state_.crossfade : 1. - state_.crossfade);
            const bool shaping = state_.fading && (state_.plan.kickLocked || track.analysis.level > 0);
            Bands bands;
            float volume = std::sin(blend * std::numbers::pi_v<float> * .5f);
            if (shaping && state_.plan.matched)
            {
                bands = state_.mix[d];
                // Normalise the spectral gains by a common envelope. Applying the
                // latter after FX also fades delay tails without chopping them.
                volume = std::max({bands.low, bands.mid, bands.high, .00001f});
                bands.low /= volume;
                bands.mid /= volume;
                bands.high /= volume;
            }
            else if (shaping) bands.low = std::clamp((blend - .36f) / .28f, 0.f, 1.f);
            auto live = deck;
            if (shaping && ! state_.plan.matched && d == lead)
            {
                // Unrelated grids: let the echo carry the outgoing rhythm as the dry
                // transients drop away. Do not change the performer's send position.
                const float send = std::clamp((1.f - blend) * 3.f, 0.f, 1.f);
                live.echo = std::max(live.echo, .72f * send);
                const float dry = std::clamp(blend * 2.f, 0.f, 1.f);
                for (auto& sample : samples) sample *= dry;
            }
            effects_[d]->process(samples, live, rate, track.analysis.bpm * deck.speed, bands);
            const float gain = deck.matchGain * deck.gain * volume;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float v = gain * samples[ch];
                deck.peak = std::max(deck.peak, std::abs(v));
                mix[ch] += v;
            }
            deck.seconds += dt * speed;
        }
        for (int ch = 0; ch < std::min(2, channels); ++ch)
            if (outputs[ch]) outputs[ch][i] = std::clamp(channels == 1 ? .5f * (mix[0] + mix[1]) : mix[ch], -1.f, 1.f);
    }
}
}
