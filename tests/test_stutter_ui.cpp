// PLG-18 / PLG-23: the Sonora Stutter face (ProFace kit) in the VST3 window, the app's device chain and its own window,
// driven with real input.
#include "ProFaceTestKit.h"
#include "devices/native/Stutter.h"
#include "plugin/StutterPlugin.h"
#include "plugin/StutterPluginEditor.h"
#include "ui/views/StutterFace.h"
#include "ui/widgets/Buttons.h"

#include <cmath>

using namespace sonora;
using namespace sonora::testkit;
namespace
{
using S = devices::Stutter;
constexpr double kRate = 48000.0;

// A "voice": a 220 Hz tone with a syllable envelope every 250 ms.
juce::AudioBuffer<float> voice(int samples)
{
    juce::AudioBuffer<float> a(2, samples);
    for (int s = 0; s < samples; ++s)
    {
        const float t = (float) s / (float) kRate, syllable = std::fmod(t, 0.25f);
        const float v = 0.5f * std::sin(6.2831853f * 220.0f * t) * std::min(1.0f, syllable * 40.0f) * std::exp(-syllable * 6.0f);
        a.setSample(0, s, v);
        a.setSample(1, s, v);
    }
    return a;
}
} // namespace

TEST_CASE("stutter plugin: host reset and large render blocks keep MIDI sample offsets and mono summing")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugin::StutterPlugin p;
    p.prepareToPlay(kRate, 128);
    const auto input = voice(24000);
    auto render = [&](int channels) {
        juce::AudioBuffer<float> audio(channels, input.getNumSamples());
        for (int ch = 0; ch < channels; ++ch)
            audio.copyFrom(ch, 0, input, ch, 0, input.getNumSamples());
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 64, 1.0f), 12000);
        p.processBlock(audio, midi);
        CHECK(midi.isEmpty());
        S::View view;
        p.device().readView(view);
        CHECK(view.anchor == 12001);
        CHECK(view.engaged && view.mode == S::Shatter);
        return audio;
    };
    const auto stereo = render(2);
    p.reset();
    const auto mono = render(1);
    bool matches = true;
    for (int i = 0; i < mono.getNumSamples(); ++i)
        matches &= std::abs(mono.getSample(0, i) - 0.5f * (stereo.getSample(0, i) + stereo.getSample(1, i))) < 1e-7f;
    CHECK(matches);
}

TEST_CASE("stutter plugin: the full face; modes, Motion and the hold pad with real clicks; Macro hands over to the knobs")
{
    juce::ScopedJuceInitialiser_GUI init;
    plugin::StutterPlugin p;
    CHECK(p.getParameters().size() == S::NumParams);
    p.prepareToPlay(kRate, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    auto* window = dynamic_cast<plugin::StutterPluginEditor*>(editor.get());
    REQUIRE(window != nullptr);
    CHECK(window->getWidth() > 800);
    auto& view = window->view();
    const auto size = ui::StutterFace::kFull;
    view.setBounds({0, 0, size.w, size.h});
    view.layout();
    auto& face = window->face();
    CHECK(face.layoutMode() == ui::ProFace::Layout::Full);
    CHECK_NEAR(face.scale(), 1.0f, 1e-4);

    REQUIRE(click(view, face, "Freeze"));
    CHECK(std::lround(p.device().getParameter(S::ModeParam)) == S::Freeze);
    REQUIRE(click(view, face, "Sync to tempo"));
    CHECK(p.device().getParameter(S::Sync) > 0.5f);
    REQUIRE(click(view, face, "Free"));
    REQUIRE(click(view, face, "4 Bars"));
    CHECK(std::lround(p.device().getParameter(S::Capture)) == 3);
    const float motion = p.device().getParameter(S::Motion);
    REQUIRE(drag(view, face, "MOTION", -60));
    CHECK(p.device().getParameter(S::Motion) > motion + 0.1f);
    CHECK(p.device().getParameter(S::Macro) > 0.5f);

    // Hold the pad while the voice plays: it stutters; the display shows the grains.
    const auto pad = face.controlCentre("HOLD");
    REQUIRE(pad.has_value());
    auto audio = voice(96000);
    for (int start = 0, block = 0; start < 96000; start += 512, ++block)
    {
        if (start == 48128) view.dispatchMouseDown(designAt(face, pad->first, pad->second));
        if (block % 4 == 0) view.tickTree();
        juce::AudioBuffer<float> chunk(audio.getArrayOfWritePointers(), 2, start, std::min(512, 96000 - start));
        juce::MidiBuffer midi;
        p.processBlock(chunk, midi);
    }
    view.tickTree();
    CHECK(face.view().engaged);
    CHECK(face.view().grains.size() > 4);
    CHECK(face.statusLine().find("grains") != std::string::npos);
    const auto png = testFile("sonora_stutter_plugin.png");
    CHECK(gfx::renderToPng(view, (int) size.w, (int) size.h, 2.0f, png.getFullPathName().toStdString()));
    view.dispatchMouseUp(designAt(face, pad->first, pad->second));
    juce::AudioBuffer<float> chunk(2, 512);
    chunk.clear();
    juce::MidiBuffer midi;
    p.processBlock(chunk, midi);
    view.tickTree();
    CHECK(! face.view().engaged);

    // A grain knob turned by hand takes over from Motion, from where Motion had it.
    const float speedBefore = p.device().settings().speed;
    REQUIRE(drag(view, face, "SPEED", -10));
    CHECK(p.device().getParameter(S::Macro) < 0.5f);
    CHECK(p.device().getParameter(S::Speed) > speedBefore);
    // AUTO: the presets are chips; Follow; one click on AUTO, then a voice plays the preset by itself.
    REQUIRE(click(view, face, "Tape Stop"));
    CHECK(std::lround(p.device().getParameter(S::AutoPreset)) == 3);
    const auto chip = face.controlCentre("Tape Stop");
    REQUIRE(chip.has_value());
    view.dispatchMouseMove(designAt(face, chip->first, chip->second));
    CHECK(face.helpLine().rfind("Tape Stop:", 0) == 0);
    REQUIRE(click(view, face, "Voice"));
    CHECK(std::lround(p.device().getParameter(S::AutoFollow)) == S::FollowVoice);
    REQUIRE(click(view, face, "Bars"));
    REQUIRE(click(view, face, "Vocal Chop"));
    CHECK(std::lround(p.device().getParameter(S::AutoPreset)) == 0);
    REQUIRE(click(view, face, "AUTO"));
    CHECK(p.device().getParameter(S::Auto) > 0.5f);
    view.tickTree();
    CHECK(face.autoLine().find("waiting for the voice") != std::string::npos);
    {
        juce::AudioBuffer<float> speech(2, 4 * 48000);
        for (int s = 0; s < speech.getNumSamples(); ++s)
        {
            const double t = (double) s / kRate, inCycle = std::fmod(t, 1.6);
            const float v = inCycle < 1.0 ? (float) (0.4 * (0.55 + 0.45 * std::sin(6.2831853 * 4.0 * inCycle)) * std::sin(6.2831853 * 180.0 * t)) : 0.0f;
            speech.setSample(0, s, v);
            speech.setSample(1, s, v);
        }
        // The transport is stopped (no host): the cycle starts when the voice comes in (1.6 s); the 1/16 move plays
        // 3.5 beats later.
        int autoBlocks = 0;
        bool nextShown = false;
        for (int start = 0, block = 0; start < speech.getNumSamples(); start += 512, ++block)
        {
            juce::AudioBuffer<float> part(speech.getArrayOfWritePointers(), 2, start, std::min(512, speech.getNumSamples() - start));
            juce::MidiBuffer none;
            p.processBlock(part, none);
            view.tickTree();
            if (! nextShown && face.autoLine().find("next: 1/16 in") != std::string::npos)
            {
                nextShown = true;
                CHECK(gfx::renderToPng(view, (int) size.w, (int) size.h, 1.0f, testFile("sonora_stutter_countdown.png").getFullPathName().toStdString()));
            }
            if (face.view().autoEngaged && ++autoBlocks == 14)
            {
                CHECK(face.autoLine().find("1/16") != std::string::npos);
                CHECK(gfx::renderToPng(view, (int) size.w, (int) size.h, 2.0f, testFile("sonora_stutter_auto.png").getFullPathName().toStdString()));
            }
        }
        CHECK(autoBlocks >= 14);
        CHECK(nextShown);
    }

    // Hover help.
    const auto every = face.controlCentre("EVERY");
    REQUIRE(every.has_value());
    view.dispatchMouseMove(designAt(face, every->first, every->second));
    CHECK(face.helpLine().rfind("Every:", 0) == 0);
    p.editorBeingDeleted(editor.get());
    editor.reset();
}

TEST_CASE("stutter: the compact face in the app's chain, mapped, with a window button; the window shows the full face")
{
    Chain chain(model::TrackKind::Audio, {devices::nativeDeviceModel("SonoraStutter")});
    ui::MainLayout root(chain.context);
    root.setBounds({0, 0, 1400, 900});
    root.layout();
    std::vector<ui::StutterFace*> faces;
    collect(root, faces);
    REQUIRE(faces.size() == 1);
    auto& face = *faces[0];
    CHECK(face.layoutMode() == ui::ProFace::Layout::Compact);
    CHECK_NEAR(face.width() / face.height(), ui::StutterFace::kCompact.w / ui::StutterFace::kCompact.h, 0.01);
    CHECK(face.mappingTarget != nullptr);
    const auto motion = face.controlCentre("MOTION");
    REQUIRE(motion.has_value());
    const auto local = face.designToLocal(motion->first, motion->second);
    const auto target = face.mappingTargetAt(local.x, local.y);
    REQUIRE(target.has_value());
    CHECK(target->param == "Motion");
    std::vector<ui::IconButton*> icons;
    collect(root, icons);
    bool windowButton = false;
    for (auto* b : icons) windowButton = windowButton || b->tooltip == "Open the editor in its own window";
    CHECK(windowButton);
    REQUIRE(click(root, face, "Shatter"));
    CHECK(std::lround(chain.processor()->getParameter(S::ModeParam)) == S::Shatter);
    // AUTO and the preset button (it shows the preset's name; a click picks the next one).
    REQUIRE(click(root, face, "AUTO"));
    CHECK(chain.processor()->getParameter(S::Auto) > 0.5f);
    root.dispatchMouseDown(designAt(face, 54, 119));
    root.dispatchMouseUp(designAt(face, 54, 119));
    CHECK(std::lround(chain.processor()->getParameter(S::AutoPreset)) == 1);
    root.tickTree();
    CHECK(gfx::renderToPng(root, 1400, 900, 1.0f, testFile("sonora_stutter_chain.png").getFullPathName().toStdString()));

    ui::ProFaceWindowView window(chain.context, {1, 10, -1, -1});
    window.setBounds({0, 0, ui::StutterFace::kFull.w, ui::StutterFace::kFull.h});
    window.sync();
    REQUIRE(window.face() != nullptr);
    CHECK(window.face()->layoutMode() == ui::ProFace::Layout::Full);
    CHECK(window.title() == "Sonora Stutter/Bass");
}
