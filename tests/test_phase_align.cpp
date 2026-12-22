// PLG-21: Sonora Phase Align keeps the bass's low end in phase with the kick (sidechain), hit by hit.
#include "TestFramework.h"
#include "core/DeviceCatalog.h"
#include "devices/DeviceFactory.h"
#include "devices/native/PhaseAlign.h"
#include "plugins/SonoraPluginState.h"

#include <cmath>
#include <cstdio>

using namespace sonora;
namespace
{
using P = devices::PhaseAlign;
constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// A kick every 500 ms: a 60 Hz tone that starts at phase 0 and decays (plus a short click). The bass: a steady 60 Hz
// tone at `bassPhase` degrees from the kick's tone.
struct Material
{
    juce::AudioBuffer<float> bass, kick;
};
Material material(int hits, double bassPhaseDegrees, float bassGain = 0.4f)
{
    const int period = (int) (0.5 * kRate), n = period * hits;
    Material m{juce::AudioBuffer<float>(2, n), juce::AudioBuffer<float>(2, n)};
    for (int s = 0; s < n; ++s)
    {
        const double t = (double) s / kRate, tk = (double) (s % period) / kRate;
        const float kick = (float) (0.8 * std::exp(-tk / 0.12) * std::sin(2 * kPi * 60.0 * t) + (tk < 0.002 ? 0.3 : 0.0));
        const float bass = (float) (bassGain * std::sin(2 * kPi * 60.0 * t + bassPhaseDegrees * kPi / 180.0));
        for (int ch = 0; ch < 2; ++ch)
        {
            m.kick.setSample(ch, s, kick);
            m.bass.setSample(ch, s, bass);
        }
    }
    return m;
}

juce::AudioBuffer<float> run(P& p, const Material& m, int block = 256)
{
    juce::AudioBuffer<float> out(m.bass);
    juce::MidiBuffer midi;
    for (int start = 0; start < out.getNumSamples(); start += block)
    {
        const int len = std::min(block, out.getNumSamples() - start);
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 2, start, len);
        juce::AudioBuffer<float> side(const_cast<float* const*>(m.kick.getArrayOfReadPointers()), 2, start, len);
        p.setSidechain(&side, 1.0f);
        p.process(view, midi);
    }
    p.setSidechain(nullptr, 1.0f);
    return out;
}

// Correlation of the output with the kick's tone over the last hit's first 90 ms (low band only matters here).
double correlation(const juce::AudioBuffer<float>& out, const Material& m, int fromSample, int samples)
{
    double sum = 0, kk = 0, bb = 0;
    for (int s = fromSample; s < fromSample + samples; ++s)
    {
        sum += (double) out.getSample(0, s) * m.kick.getSample(0, s);
        kk += (double) m.kick.getSample(0, s) * m.kick.getSample(0, s);
        bb += (double) out.getSample(0, s) * out.getSample(0, s);
    }
    return sum / std::sqrt(kk * bb + 1e-12);
}
} // namespace

TEST_CASE("phase align: a bass out of phase with the kick is rotated into phase within a few hits")
{
    for (const double offset : {180.0, 90.0, -120.0, 45.0})
    {
        P p;
        p.prepare(kRate, 256);
        p.setParameter(P::Speed, 20.0f);
        const auto m = material(8, offset);
        const auto out = run(p, m);
        const int period = (int) (0.5 * kRate), last = 7 * period;
        CHECK(p.hitCount() == 8u);
        CHECK(p.lastCoherence() > 0.9f);
        // The learned angle undoes the offset (the Hilbert pair adds its own phase, so compare the result, not the number).
        const double before = correlation(m.bass, m, last + 480, 4000);
        const double after = correlation(out, m, last + 480, 4000);
        CHECK(after > 0.95);
        if (std::abs(offset) >= 90.0) CHECK(after > before + 0.3);
        if (offset == 180.0) CHECK(p.lastGainDb() > 3.0f); // a polarity flip: the low end gets much louder together
    }
}

TEST_CASE("phase align: Hold keeps the angle, Manual uses the Angle control, no sidechain leaves it alone")
{
    P p;
    p.prepare(kRate, 256);
    p.setParameter(P::Speed, 20.0f);
    run(p, material(6, 180.0));
    const float learned = p.targetAngle();
    p.setParameter(P::ModeParam, (float) P::Hold);
    run(p, material(6, 0.0)); // a different relation: Hold does not follow it
    CHECK_NEAR(p.targetAngle(), learned, 1e-3);
    p.setParameter(P::ModeParam, (float) P::Manual);
    p.setParameter(P::Angle, 33.0f);
    run(p, material(2, 0.0));
    CHECK_NEAR(p.currentAngle(), 33.0, 0.5);

    // No sidechain: no hits, nothing to follow: the bass passes untouched (PLG-23).
    P q;
    q.prepare(kRate, 256);
    const auto m = material(4, 0.0);
    juce::AudioBuffer<float> out(m.bass);
    juce::MidiBuffer midi;
    for (int start = 0; start < out.getNumSamples(); start += 256)
    {
        juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), 2, start, std::min(256, out.getNumSamples() - start));
        q.process(view, midi);
    }
    CHECK(q.hitCount() == 0u);
    CHECK(! q.sidechainPresent());
    CHECK(q.verdict() == P::NoKick);
    for (int s = 0; s < 96000; s += 97) CHECK_NEAR(out.getSample(0, s), m.bass.getSample(0, s), 1e-6);
}

TEST_CASE("phase align: transparent until it helps; the verdict says why there is nothing to align")
{
    const auto untouched = [](const juce::AudioBuffer<float>& out, const juce::AudioBuffer<float>& in) {
        double worst = 0;
        for (int s = 0; s < out.getNumSamples(); ++s) worst = std::max(worst, (double) std::abs(out.getSample(0, s) - in.getSample(0, s)));
        return worst < 1e-5;
    };
    { // already in phase: nothing to gain
        P p;
        p.prepare(kRate, 256);
        const auto m = material(6, 0.0);
        const auto out = run(p, m);
        CHECK(p.verdict() == P::InPhase);
        CHECK(p.lastPotentialDb() < P::kWorthDb);
        CHECK(p.processedAmount() < 0.01f);
        CHECK(untouched(out, m.bass));
    }
    { // an off-beat bass, ducked: silent from just before the kick until its tail is gone
        auto m = material(6, 180.0);
        const int period = (int) (0.5 * kRate);
        for (int s = 0; s < m.bass.getNumSamples(); ++s)
            if (const int at = s % period; at < (int) (0.22 * kRate) || at > period - (int) (0.06 * kRate))
                for (int ch = 0; ch < 2; ++ch) m.bass.setSample(ch, s, 0.0f);
        P p;
        p.prepare(kRate, 256);
        const auto out = run(p, m);
        CHECK(p.verdict() == P::Silent);
        CHECK(p.lastBassUnderKickDb() < -40.0f);
        CHECK(untouched(out, m.bass));
    }
    { // together but at another pitch: no shared frequency
        Material m = material(6, 0.0);
        for (int s = 0; s < m.bass.getNumSamples(); ++s)
            for (int ch = 0; ch < 2; ++ch) m.bass.setSample(ch, s, (float) (0.4 * std::sin(2 * kPi * 97.0 * (double) s / kRate)));
        P p;
        p.prepare(kRate, 256);
        const auto out = run(p, m);
        CHECK(p.verdict() == P::Unrelated);
        CHECK(untouched(out, m.bass));
    }
    { // a polarity problem: it processes, and says how much it adds
        P p;
        p.prepare(kRate, 256);
        p.setParameter(P::Speed, 20.0f);
        run(p, material(6, 180.0));
        CHECK(p.verdict() == P::Aligning);
        CHECK(p.processedAmount() > 0.95f);
        CHECK(p.lastPotentialDb() > 3.0f);
        CHECK(p.history(0).potentialDb > 3.0f);
    }
}

TEST_CASE("phase align: Listen Sum adds the kick; a hit's picture and history are published; catalog and state")
{
    P p;
    p.prepare(kRate, 256);
    p.setParameter(P::Listen, (float) P::ListenOriginalSum);
    const auto m = material(3, 0.0);
    const auto out = run(p, m);
    CHECK_NEAR(out.getSample(0, 30000), m.bass.getSample(0, 30000) + m.kick.getSample(0, 30000), 1e-5);
    P::Shape shape;
    CHECK(p.takeShape(shape, 0));
    CHECK(shape.bins > 100);
    CHECK(p.history(0).used);
    CHECK(! p.history(5).used); // only 3 hits so far

    const auto* entry = model::findCatalogEntry("SonoraPhaseAlign");
    REQUIRE(entry != nullptr);
    CHECK(std::string(entry->displayName) == "Sonora Phase Align");
    auto d = devices::nativeDeviceModel("SonoraPhaseAlign");
    CHECK(dynamic_cast<P*>(devices::createNative(d).get()) != nullptr);
    P a;
    a.setParameter(P::Crossover, 120.0f);
    a.setParameter(P::Monitor, 3);
    a.setParameter(P::ModeParam, (float) P::Manual);
    const auto bytes = plugins::encodeParameterState(a, "SonoraPhaseAlign");
    P b;
    std::string error;
    REQUIRE(plugins::decodeParameterState(bytes.data(), bytes.size(), b, "SonoraPhaseAlign", "Sonora Phase Align", error));
    for (int i = 0; i < P::NumParams; ++i) CHECK_NEAR(b.getParameter(i), a.getParameter(i), 1e-6);
}

TEST_CASE("phase align: 138 BPM psytrance tails, late offbeats and a short kick with no overlap")
{
    constexpr int beat = 20870, step = beat / 4;
    for (const std::string pattern : {"KBBB", "K-BB", "K-B-", "KB=="})
    {
        const int first = (int) pattern.find('B') * step;
        auto m = material(8, 0);
        const int n = 8 * beat;
        m.kick.setSize(2, n);
        m.bass.setSize(2, n);
        for (int i = 0; i < n; ++i)
        {
            const int s = i % beat;
            const double t = s / kRate;
            const double phase = 2 * kPi * 48 * t;
            const float kick = s < first + 3600 ? (float) (0.5 * std::sin(phase - 4 * std::exp(-t / 0.015))) : 0;
            const int slot = std::min(3, s / step);
            const bool on = pattern[(size_t) slot] != '-' && s >= first && s < beat - 400;
            const double note = (pattern == "KB==" ? s - first : s % step) / kRate;
            const float bass = on ? (float) (-0.4 * std::sin(2 * kPi * 48 * note + 2 * kPi * 48 * first / kRate)
                                              + 0.09 * std::sin(2 * kPi * 144 * note)) : 0;
            for (int ch = 0; ch < 2; ++ch)
            {
                m.kick.setSample(ch, i, kick);
                m.bass.setSample(ch, i, bass);
            }
        }
        P p;
        p.prepare(kRate, 512);
        const auto out = run(p, m, 127);
        CHECK(p.hitCount() == 8);
        CHECK(p.verdict() == P::Aligning);
        CHECK_NEAR(p.history(7).gainDb, 0.0f, 1e-6);
        CHECK_NEAR(p.history(6).gainDb, 0.0f, 1e-6);
        const int at = 7 * beat + first + 900;
        CHECK(correlation(m.bass, m, at, 2400) < -0.9);
        CHECK(correlation(out, m, at, 2400) > 0.85);
        P q;
        q.prepare(kRate, 512);
        const auto other = run(q, m, 512);
        CHECK(std::equal(out.getReadPointer(0), out.getReadPointer(0) + n, other.getReadPointer(0)));

        for (int i = 0; i < n; i += beat)
            m.kick.clear(i + step - 900, beat - step + 900);
        p.reset();
        CHECK(p.hitCount() == 0);
        const auto dry = run(p, m);
        CHECK_NEAR(p.processedAmount(), 0.0f, 1e-6);
        CHECK(std::equal(dry.getReadPointer(0), dry.getReadPointer(0) + n, m.bass.getReadPointer(0)));
    }
}

TEST_CASE("phase align: Auto releases stale rotation when the dry sum recovers or the key stops")
{
    P p;
    p.prepare(kRate, 256);
    auto cancelled = material(6, 180);
    run(p, cancelled);
    CHECK(p.processedAmount() > 0.99f);
    const auto clean = material(3, 0);
    const auto out = run(p, clean);
    CHECK(p.history(2).gainDb < 0.0f); // an unexpected attack needs some evidence
    CHECK(p.history(2).gainDb > -1.5f);
    // The second guard checks at 24 ms plus detection and a 3 ms release.
    CHECK(std::equal(out.getReadPointer(0) + 1680, out.getReadPointer(0) + 24000, clean.bass.getReadPointer(0) + 1680));
    CHECK(correlation(out, clean, 24000 + 480, 4000) > 0.95);
    CHECK_NEAR(p.processedAmount(), 0.0f, 1e-6);
    run(p, cancelled);
    cancelled.kick.clear();
    run(p, cancelled);
    CHECK_NEAR(p.processedAmount(), 0.0f, 1e-6);
}

TEST_CASE("phase align: a short decaying tail can use direct polarity and shows the real learning hit")
{
    auto m = material(6, 0);
    for (int s = 0; s < m.bass.getNumSamples(); ++s)
    {
        const double t = (s % 24000) / kRate;
        const double time = t - 0.217;
        const float kick = (float) (0.11 * std::sin(2 * kPi * 50 * time) * std::exp(-std::max(0.0, time) / 0.013));
        const float bass = time >= 0 && time < 0.1 ? (float) (-0.5 * std::sin(2 * kPi * 44 * time)) : 0;
        for (int ch = 0; ch < 2; ++ch)
        {
            m.kick.setSample(ch, s, kick);
            m.bass.setSample(ch, s, bass);
        }
    }
    P p;
    p.prepare(kRate, 256);
    const auto out = run(p, m);
    REQUIRE(p.polarityFlipped());
    CHECK_NEAR(p.history(5).gainDb, 0, 1e-6);
    CHECK(p.history(5).potentialDb > 0.25f);
    CHECK(p.lastGainDb() > 0.25f);
    CHECK_NEAR(p.lastGainDb(), p.lastPotentialDb(), 1e-5);
    for (int i = 5 * 24000; i < out.getNumSamples(); i += 47)
        CHECK_NEAR(out.getSample(0, i), -m.bass.getSample(0, i), 1e-6);
}

TEST_CASE("phase align: musical monitor integrates live tempo independently of Auto")
{
    const auto capture = [](int division, double bpm, int changeAt = -1) {
        P p;
        p.setParameter(P::Monitor, (float) division);
        p.prepare(kRate, 1);
        devices::HostInfo host;
        host.tempo = bpm;
        p.setHostInfo(host);
        P::Shape shape;
        p.takeShape(shape, 0); // empty snapshot from prepare
        juce::AudioBuffer<float> bass(1, 1), kick(1, 1);
        juce::MidiBuffer midi;
        p.setSidechain(&kick, 1);
        for (int i = 0; i < 110000; ++i)
        {
            if (i == changeAt)
            {
                host.tempo = 240;
                p.setHostInfo(host);
            }
            kick.setSample(0, 0, i < 4000 ? 0.6f : 0.0f);
            bass.setSample(0, 0, i >= 5100 ? 0.25f : 0.0f);
            p.process(bass, midi);
            if (p.takeShape(shape, shape.serial))
            {
                CHECK(shape.division == division);
                CHECK(shape.bins == P::kShapeBins);
                CHECK(shape.kick.front() > 0.5f);
                CHECK_NEAR(shape.before.front(), 0, 1e-6);
                if (division == P::kQuarter) CHECK_NEAR(shape.before.back(), 0.25f, 1e-6);
                return i + 1;
            }
        }
        return -1;
    };
    const int onset = capture(P::kQuarter, 120) - 24000;
    REQUIRE(onset == 0);
    for (int i = 0; i < (int) P::kDivisors.size(); ++i)
    {
        const double expected = 4.0 * 60.0 * kRate / (138 * P::kDivisors[(size_t) i]);
        CHECK_NEAR(capture(i, 138) - onset, expected, 1.0);
    }
    // Half a beat at 120 followed by half at 240, measured from the detector onset.
    CHECK_NEAR(capture(P::kQuarter, 120, onset + 12000) - onset, 18000, 1);
    P a, b;
    a.prepare(kRate, 256);
    b.prepare(kRate, 256);
    b.setParameter(P::Monitor, 0);
    const auto m = material(6, 180);
    const auto x = run(a, m), y = run(b, m);
    CHECK(std::equal(x.getReadPointer(0), x.getReadPointer(0) + x.getNumSamples(), y.getReadPointer(0)));
}
