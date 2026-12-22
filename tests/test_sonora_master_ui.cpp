// MAS-10: the Sonora Master VST3 (parameters, latency, state, audio equal to the native device) and its face.
#include "TestFramework.h"
#include "ProFaceTestKit.h"
#include "devices/native/SonoraMaster.h"
#include "gfx/SkiaCanvasComponent.h"
#include "plugin/SonoraMasterPlugin.h"
#include "plugin/SonoraMasterPluginEditor.h"
#include "ui/views/SonoraMasterFace.h"
#include "ui/RootWidget.h"

#include <cmath>
#include <random>

using namespace sonora;
namespace
{
using M = devices::SonoraMaster;
constexpr double kRate = 48000.0;

juce::AudioBuffer<float> loud(int n)
{
    juce::AudioBuffer<float> a(2, n);
    std::mt19937 rng(11);
    std::normal_distribution<float> noise(0.0f, 0.2f);
    for (int s = 0; s < n; ++s)
    {
        const float t = (float) s / (float) kRate, beat = std::exp(-std::fmod(t, 0.25f) / 0.05f);
        a.setSample(0, s, 0.7f * beat * std::sin(6.2831853f * 60.0f * t) + noise(rng));
        a.setSample(1, s, 0.7f * beat * std::sin(6.2831853f * 60.0f * t) + noise(rng));
    }
    return a;
}

void set(M& device, const char* id, float value)
{
    const int index = device.find(id);
    REQUIRE(index >= 0);
    device.setParameter(index, value);
}
} // namespace

TEST_CASE("sonora master plugin: every parameter, module names, latency, state and the native device's audio")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugin::SonoraMasterPlugin p;
    CHECK(p.getParameters().size() == (int) p.device().parameters().size());
    const int mode = p.device().find("MaxMode");
    REQUIRE(mode >= 0);
    CHECK(p.getParameters()[mode]->getName(64) == juce::String("Maximizer Mode"));
    CHECK(p.getParameters()[p.device().find("StabAmount")]->getText(0.5f, 0) == juce::String("50.0")); // percent as 0..100
    set(p.device(), "MaxMode", 3);
    set(p.device(), "MaxGain", 9);
    p.prepareToPlay(kRate, 512);
    CHECK(p.getLatencySamples() == p.device().latencySamples());
    CHECK(p.getLatencySamples() > 1000);

    M native;
    set(native, "MaxMode", 3);
    set(native, "MaxGain", 9);
    native.setBypassed(false);
    native.prepare(kRate, 512);
    auto a = loud(48000), b = a;
    juce::MidiBuffer midi;
    float difference = 0, peak = 0;
    for (int at = 0; at + 512 <= a.getNumSamples(); at += 512)
    {
        juce::AudioBuffer<float> pa(a.getArrayOfWritePointers(), 2, at, 512), pb(b.getArrayOfWritePointers(), 2, at, 512);
        p.processBlock(pa, midi);
        native.process(pb, midi);
        for (int ch = 0; ch < 2; ++ch)
            for (int s = 0; s < 512; ++s)
            {
                difference = std::max(difference, std::abs(pa.getSample(ch, s) - pb.getSample(ch, s)));
                peak = std::max(peak, std::abs(pa.getSample(ch, s)));
            }
    }
    CHECK(difference <= 0.0f);
    CHECK(peak <= std::pow(10.0f, -1.0f / 20.0f) + 1.0e-5f); // the default ceiling
    CHECK(peak > 0.5f);

    // State: another instance restores every value.
    set(p.device(), "ImgWidth1", 0.4f);
    set(p.device(), "EqOn", 1);
    juce::MemoryBlock state;
    p.getStateInformation(state);
    plugin::SonoraMasterPlugin q;
    q.setStateInformation(state.getData(), (int) state.getSize());
    for (size_t i = 0; i < p.device().parameters().size(); ++i)
        CHECK(std::abs(q.device().getParameter((int) i) - p.device().getParameter((int) i)) < 1.0e-4f);
}

TEST_CASE("sonora master face: module tabs, band pages and both layouts")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugin::SonoraMasterPlugin p;
    p.prepareToPlay(kRate, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    auto* window = dynamic_cast<plugin::SonoraMasterPluginEditor*>(editor.get());
    REQUIRE(window != nullptr);
    auto& view = window->view();
    const auto size = ui::SonoraMasterFace::kFull;
    view.setBounds({0, 0, size.w, size.h});
    view.layout();
    auto& face = window->face();
    view.tickTree();
    CHECK(face.layoutMode() == ui::ProFace::Layout::Full);
    CHECK(face.module() == M::Max);
    // Every module's parameters fit the face, a band at a time for the equaliser and the dynamics.
    for (int module = 0; module < M::moduleCount; ++module)
    {
        face.choose(module);
        const auto shown = face.shownParameters();
        CHECK(! shown.empty());
        CHECK((int) shown.size() <= ui::SonoraMasterFace::kPerPage);
        size_t covered = 0;
        for (int page = 0; page < face.pages(); ++page)
        {
            face.choose(module, page);
            for (int param : face.shownParameters())
            {
                CHECK(param > p.device().firstParameter(module));
                CHECK(param < p.device().firstParameter(module) + p.device().parameterCount(module));
            }
            covered += face.shownParameters().size();
        }
        CHECK((int) covered >= p.device().parameterCount(module) - 1);
    }
    // A tab click chooses the module; its switch turns it on.
    const auto tab = face.controlCentre("IMAGER");
    REQUIRE(tab.has_value());
    face.mouseDown(face.designToLocal(tab->first, tab->second));
    face.mouseUp(face.designToLocal(tab->first, tab->second));
    CHECK(face.module() == M::Img);
    CHECK(face.controlCentre("WIDTH 1").has_value());
    CHECK(face.parameterAt(tab->first, tab->second + 38) == p.device().enableIndex(M::Img));
    CHECK(gfx::renderToPng(view, (int) size.w, (int) size.h, 1.0f, testkit::testFile("sonora_master_face.png").getFullPathName().toStdString()));

    // The device chain's layout: module switches and the maximizer's main knobs.
    const auto compact = ui::SonoraMasterFace::kCompact;
    view.setBounds({0, 0, compact.w, compact.h});
    view.layout();
    CHECK(face.layoutMode() == ui::ProFace::Layout::Compact);
    CHECK(face.controlCentre("GAIN").has_value());
    CHECK(face.controlCentre("MAX").has_value());
}

TEST_CASE("sonora master face: graph edits a band at full gain scale and leaves audio bypass under user control")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugin::SonoraMasterPlugin p;
    p.prepareToPlay(kRate, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    auto* window = dynamic_cast<plugin::SonoraMasterPluginEditor*>(editor.get());
    REQUIRE(window);
    auto& face = window->face();
    window->view().setBounds({0, 0, 1180, 700});
    window->view().layout();
    face.choose(M::Eq);
    const auto point = face.designToLocal(38 + 858 * std::log10(250.f / 20) / 3, 277.5f);
    const auto target = face.designToLocal(point.x + 8, point.y - 18.3f);
    face.mouseDown(point);
    face.mouseDrag(target);
    face.mouseUp(target);
    auto& d = p.device();
    CHECK(d.getParameter(d.find("Eq3On")) > .5f);
    CHECK(d.getParameter(d.find("EqOn")) < .5f);
    CHECK_NEAR(d.getParameter(d.find("Eq3Gain")), 6.f, .01f);
    CHECK_NEAR(d.eqMagnitudeDb(d.getParameter(d.find("Eq3Hz"))), 6., .1);
}

#if JUCE_MAC
#include <CoreFoundation/CoreFoundation.h>

TEST_CASE("sonora master face: compact Assist shares progress and waits for explicit approval")
{
    juce::ScopedJuceInitialiser_GUI init;
    M master;
    master.prepare(kRate, 512);
    ui::UiContext context;
    ui::RootWidget view(context);
    view.setBounds({0, 0, 900, 170});
    auto& face = *view.add<ui::SonoraMasterFace>(master);
    face.setBounds({0, 0, 900, 170});
    ui::SonoraMasterFace other(master);
    REQUIRE(&other.assistant() == &face.assistant());
    auto& job = face.assistant();
    const auto click = [&](const char* label) {
        const auto point = face.controlCentre(label);
        REQUIRE(point.has_value());
        const auto e = face.designToLocal(point->first, point->second);
        face.mouseDown(e);
        face.mouseUp(e);
    };
    const auto capture = [&](const char* name) {
        if (const auto* dir = std::getenv("SONORA_ASSIST_PREVIEW"))
            REQUIRE(gfx::renderToPng(view, 900, 170, 1, std::string(dir) + "/" + name + ".png"));
    };
    job.start(master, 0);
    view.tickTree();
    CHECK(job.status().find("Waiting") != std::string::npos);
    click("CANCEL");
    CHECK(! job.active());
    auto source = loud(384000);
    juce::MidiBuffer midi;
    const auto run = [&] {
        job.start(master, 0);
        for (int i = 0; i < 750; ++i)
        {
            juce::AudioBuffer<float> buffer(2, 512);
            for (int c = 0; c < 2; ++c) buffer.copyFrom(c, 0, source, c, i * 512, 512);
            master.process(buffer, midi);
            if (i == 374)
            {
                view.tickTree();
                CHECK_NEAR(job.progress(), .5f, .02f);
                capture("listening");
            }
        }
        view.tickTree();
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 15000;
        while (job.active() && juce::Time::getMillisecondCounterHiRes() < deadline)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, .01, true);
        view.tickTree();
        REQUIRE(job.ready());
        capture("review");
        CHECK(master.getParameter(master.find("EqOn")) < .5f);
    };
    run();
    click("DISCARD");
    CHECK(! job.ready());
    CHECK(master.getParameter(master.find("EqOn")) < .5f);
    run();
    click("APPLY");
    CHECK(master.getParameter(master.find("EqOn")) > .5f);
    CHECK(job.status().find("Applied") != std::string::npos);
    capture("applied");
}
#endif
