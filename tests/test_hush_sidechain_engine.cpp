// PLG-14i / PLG-22: the built-in Hush hears its sidechain through the real engine (reported: "sidechain on or off, listen on,
// nothing changes").
#include "TestFramework.h"
#include "devices/DeviceFactory.h"
#include "devices/native/HushSession.h"
#include "devices/native/CurveLfo.h"
#include "engine/AudioEngine.h"
#include "engine/EngineGraph.h"
#include "engine/SampleCache.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"
#include "gfx/SkiaCanvasComponent.h"
#include "ui/RootWidget.h"
#include "ui/views/HushFace.h"

#include <cmath>

using namespace sonora;
namespace
{
class Tone final : public devices::DeviceProcessor
{
public:
    Tone(float hz, float level) : hz_(hz), level_(level) {}
    std::string name() const override { return "tone"; }
    bool isInstrument() const override { return true; }
    void prepare(double rate, int) override { rate_ = rate; }
    void process(juce::AudioBuffer<float>& a, juce::MidiBuffer&) override
    {
        for (int i = 0; i < a.getNumSamples(); ++i, phase_ += hz_ / rate_)
            for (int ch = 0; ch < 2; ++ch) a.setSample(ch, i, a.getSample(ch, i) + level_ * (float) std::sin(6.283185307 * phase_));
    }
    float hz_, level_;
    double rate_ = 44100, phase_ = 0;
};
} // namespace

TEST_CASE("hush sidechain: through the engine, Sidechain listen plays the routed track")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine eng(host, midi);
    model::Song song;
    for (int i = 0; i < 2; ++i)
    {
        model::Track t;
        t.id = 20 + i;
        t.kind = model::TrackKind::Audio;
        t.name = i == 0 ? "Kick" : "Bass";
        song.tracks.push_back(t);
    }
    auto hush = devices::nativeDeviceModel("SonoraHush");
    hush.sidechain.on = true;
    hush.sidechain.sourceTrackId = 20;
    for (auto& p : hush.parameters)
    {
        if (p.path == "Sidechain_on") p.value = 1;
        if (p.path == "Sidechain_listen") p.value = 1;
    }
    song.tracks[1].devices.push_back(hush);
    // Bass mutes its own output: what reaches the mix from track 1 is only what Hush puts out.
    engine::SampleCache samples;
    devices::BuildContext ctx;
    auto built = engine::buildGraph(song, ctx, samples);
    REQUIRE(built.graph->nodes[1].sidechains.size() == 1);
    auto* device = dynamic_cast<devices::HushDevice*>(built.graph->nodes[1].processorForModelDevice[0]);
    REQUIRE(device != nullptr);
    CHECK(device->getParameter(devices::Hush::Sidechain) > 0.5f);
    CHECK(device->getParameter(devices::Hush::SidechainListen) > 0.5f);
    built.graph->nodes[0].devices.insert(built.graph->nodes[0].devices.begin(), std::make_unique<Tone>(1000.0f, 0.5f));
    built.graph->nodes[1].devices.insert(built.graph->nodes[1].devices.begin(), std::make_unique<Tone>(100.0f, 0.0f));
    built.graph->nodes[0].outputEnabled = false; // only the bass track (Hush listening to the kick) reaches the mix
    eng.installGraph(std::move(built.graph));
    std::vector<float> l(512), r(512);
    float* out[2] = {l.data(), r.data()};
    eng.transport().play();
    float peak = 0;
    for (int b = 0; b < 200; ++b)
    {
        eng.renderBlock(out, 2, 512);
        if (b > 100) for (float v : l) peak = std::max(peak, std::abs(v));
    }
    std::printf("    peak of the bass track with Sidechain listen: %.4f\n", peak);
    CHECK(peak > 0.2f); // the kick's tone, heard through Hush's sidechain listen
}

TEST_CASE("hush sidechain: the reduction follows the sidechain (a 1 kHz key cuts 1 kHz out of noise), and the face shows it")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    // Noise on the main input, a loud 1 kHz tone on the sidechain: with Sidechain on, Hush hears the tone's resonance and
    // cuts 1 kHz from the noise; off, it hears smooth noise and barely cuts there.
    const auto reductionAt1k = [](bool sidechainOn, devices::HushDevice& hush) {
        hush.prepare(48000, 512);
        hush.setParameter(devices::Hush::Sidechain, sidechainOn ? 1.0f : 0.0f);
        juce::AudioBuffer<float> key(2, 512), audio(2, 512);
        juce::Random random(4);
        juce::MidiBuffer midi;
        double phase = 0;
        for (int block = 0; block < 300; ++block)
        {
            for (int i = 0; i < 512; ++i, phase += 1000.0 / 48000.0)
                for (int ch = 0; ch < 2; ++ch)
                {
                    key.setSample(ch, i, 0.6f * (float) std::sin(6.283185307 * phase));
                    audio.setSample(ch, i, random.nextFloat() * 0.4f - 0.2f);
                }
            hush.setSidechain(&key, 1.0f);
            hush.process(audio, midi);
        }
        float most = 0;
        for (int p = 0; p < devices::Hush::kDisplayPoints; ++p)
            if (std::abs(devices::Hush::displayFrequency(p) - 1000.0f) < 60.0f) most = std::max(most, hush.displayReduction(0, p));
        return most;
    };
    devices::HushDevice on, off;
    const float withKey = reductionAt1k(true, on), withoutKey = reductionAt1k(false, off);
    std::printf("    reduction at 1 kHz: sidechain on %.1f dB, off %.1f dB\n", withKey, withoutKey);
    CHECK(withKey > withoutKey + 3.0f);
    CHECK(on.detectingSidechain());
    CHECK(on.sidechainConnected());
    CHECK(! off.detectingSidechain());
    // The detector's spectrum peaks at the key's 1 kHz.
    int loudest = 0;
    for (int p = 1; p < devices::Hush::kDisplayPoints; ++p)
        if (on.displayDetector(p) > on.displayDetector(loudest)) loudest = p;
    CHECK(std::abs(devices::Hush::displayFrequency(loudest) - 1000.0f) < 120.0f);

    ui::UiContext context;
    ui::RootWidget root(context);
    auto* face = root.add<ui::HushFace>(on.session());
    root.setBounds({0, 0, 1050, 621});
    face->setBounds({0, 0, 1050, 621});
    root.layout();
    root.tickTree();
    const auto png = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_hush_sidechain.png");
    CHECK(gfx::renderToPng(root, 1050, 621, 1.0f, png.getFullPathName().toStdString()));
}

TEST_CASE("hush sidechain: choosing the source in the app (a device edit on a running engine) links it at once")
{
    // The reported case: the set was loaded without a sidechain, then the Sidechain panel routed Hush to the kick track.
    // That is AudioEngine::updateTrackDevices (no full rebuild), which used to drop new links on the floor.
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine eng(host, midi);
    model::Song song;
    for (int i = 0; i < 2; ++i)
    {
        model::Track t;
        t.id = 30 + i;
        t.kind = model::TrackKind::Audio;
        t.name = i == 0 ? "Bass" : "Kick"; // the listener comes first: the source must be moved before it
        song.tracks.push_back(t);
    }
    auto hush = devices::nativeDeviceModel("SonoraHush");
    hush.id = 7;
    for (auto& p : hush.parameters) if (p.path == "Sidechain_listen") p.value = 1;
    song.tracks[0].devices.push_back(hush);
    eng.loadSong(song);
    auto* graph = eng.latestGraph();
    REQUIRE(graph != nullptr);
    graph->nodes[1].devices.insert(graph->nodes[1].devices.begin(), std::make_unique<Tone>(1000.0f, 0.5f)); // the kick
    graph->nodes[1].outputEnabled = false;
    CHECK(graph->nodes[0].sidechains.empty());

    // The edit: Hush (a fresh processor, as editDevice makes) now listens to the kick track, Sidechain on.
    auto edited = song;
    auto& device = edited.tracks[0].devices[0];
    device.id = 8;
    device.sidechain.on = true;
    device.sidechain.sourceTrackId = 31;
    device.sidechain.edited = true;
    for (auto& p : device.parameters) if (p.path == "Sidechain_on") p.value = 1;
    eng.updateTrackDevices(0, edited);
    REQUIRE(graph->nodes[0].sidechains.size() == 1);
    CHECK(graph->nodes[0].sidechains[0].sourceNode == 1);
    CHECK(graph->nodes[1].needTap[1]);
    const auto kickAt = std::find(graph->trackOrder.begin(), graph->trackOrder.end(), 1);
    const auto bassAt = std::find(graph->trackOrder.begin(), graph->trackOrder.end(), 0);
    CHECK(kickAt < bassAt); // the source runs first now

    std::vector<float> l(512), r(512);
    float* out[2] = {l.data(), r.data()};
    eng.transport().play();
    float peak = 0;
    for (int b = 0; b < 200; ++b)
    {
        eng.renderBlock(out, 2, 512);
        if (b > 100) for (float v : l) peak = std::max(peak, std::abs(v));
    }
    std::printf("    after the app's edit, the bass track with Sidechain listen peaks at %.4f\n", peak);
    CHECK(peak > 0.2f);
    auto* listener = dynamic_cast<devices::HushDevice*>(graph->nodes[0].processorForModelDevice[0]);
    REQUIRE(listener != nullptr);
    CHECK(listener->sidechainConnected());
    CHECK(listener->detectingSidechain());
}

TEST_CASE("curve LFO: engine taps a separate kick without mixing it into the output")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    plugins::PluginHost host;
    midi::MidiManager midi;
    engine::AudioEngine eng(host, midi);
    model::Song song;
    for (int i = 0; i < 2; ++i)
    {
        model::Track t;
        t.id = 20 + i;
        t.kind = model::TrackKind::Audio;
        t.name = i == 0 ? "Kick" : "Bass";
        song.tracks.push_back(t);
    }
    auto curve = devices::nativeDeviceModel("SonoraCurveLfo");
    curve.sidechain.on = true;
    curve.sidechain.sourceTrackId = 20;
    song.tracks[1].devices.push_back(curve);
    engine::SampleCache samples;
    devices::BuildContext ctx;
    auto built = engine::buildGraph(song, ctx, samples);
    REQUIRE(built.graph->nodes[1].sidechains.size() == 1);
    auto* lfo = dynamic_cast<devices::CurveLfo*>(built.graph->nodes[1].processorForModelDevice[0]);
    REQUIRE(lfo);
    built.graph->nodes[0].devices.push_back(std::make_unique<Tone>(80.0f, 0.5f));
    built.graph->nodes[0].outputEnabled = false;
    eng.installGraph(std::move(built.graph));
    std::vector<float> left(512), right(512);
    float* out[2] = {left.data(), right.data()};
    eng.transport().play();
    for (int b = 0; b < 100; ++b) eng.renderBlock(out, 2, 512);
    CHECK(lfo->scopeSidechain(64) > 0.4f);
    CHECK_NEAR(lfo->scopeOutput(64), 0, 1e-7);
    CHECK(std::all_of(left.begin(), left.end(), [](float v) { return std::abs(v) < 1e-7f; }));
}
