// UI-50: Sonora Prism's own .prism presets (plugins/PrismPreset).
#include "TestFramework.h"
#include "Serum1Fixture.h"
#include "plugins/SerumPatch.h"
#include "plugins/SerumLibrary.h"
#include "devices/DeviceFactory.h"
#include "devices/native/WavetableContent.h"
#include "devices/native/WavetableData.h"
#include "devices/native/WavetableSynth.h"
#include "plugins/PrismPreset.h"

#include <juce_core/juce_core.h>
#include <cmath>

using namespace sonora;
namespace
{
using W = devices::WavetableSynth;

std::shared_ptr<const devices::WavetableData> ownTable()
{
    std::vector<float> samples(256 * 2);
    for (int frame = 0; frame < 2; ++frame)
        for (int i = 0; i < 256; ++i)
            samples[(size_t) (frame * 256 + i)] = (float) std::sin(6.283185307179586 * i * (frame + 1) / 256);
    auto result = devices::WavetableData::fromSamples(samples, 1, 256, 48000, "Preset test table");
    REQUIRE(result);
    return result.data;
}

model::Device authored()
{
    auto device = devices::nativeDeviceModel("SonoraWavetable");
    device.id = 42;
    device.displayName = "Glass Lead";
    std::string error;
    REQUIRE(devices::storeWavetableTable(device, 1, *ownTable(), error));
    for (auto& parameter : device.parameters)
        if (parameter.path == "Volume") parameter.value = -7.5;
    device.plain["NoiseSeed"] = 3;
    return device;
}

double parameter(const model::Device& device, const std::string& path)
{
    for (const auto& p : device.parameters)
        if (p.path == path) return p.value;
    return std::nan("");
}
} // namespace

TEST_CASE("prism preset: encode and decode keep controls, plain values, content and name; the id stays the target's")
{
    const auto source = authored();
    const auto bytes = plugins::encodePrismPreset(source);
    CHECK(plugins::isPrismPreset(bytes));
    model::Device restored;
    restored.id = 7;
    std::string error;
    REQUIRE(plugins::decodePrismPreset(bytes, restored, error));
    CHECK(restored.id == 7);
    CHECK(restored.type == "SonoraWavetable");
    CHECK(restored.displayName == "Glass Lead");
    CHECK_NEAR(parameter(restored, "Volume"), -7.5, 1e-9);
    CHECK_NEAR(restored.plain["NoiseSeed"], 3, 1e-9);
    REQUIRE(restored.nativeContent != nullptr);
    CHECK(restored.nativeContent->data == source.nativeContent->data);
    auto synth = devices::createNative(restored);
    auto* prism = dynamic_cast<W*>(synth.get());
    REQUIRE(prism != nullptr);
    CHECK(prism->customTableName(1) == "Preset test table");
}

TEST_CASE("prism preset: restored state migrates the former instrument name")
{
    auto source = devices::nativeDeviceModel("SonoraWavetable");
    source.displayName = "Sonora Wavetable";
    model::Device restored;
    std::string error;
    REQUIRE(plugins::decodePrismPreset(plugins::encodePrismPreset(source), restored, error));
    CHECK(restored.displayName == "Sonora Prism");
}

TEST_CASE("prism preset: files save and open under the file's name; damaged, foreign and newer data are refused")
{
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora_prism_preset_test");
    dir.deleteRecursively();
    const auto file = dir.getChildFile("Bank/Lead/My Lead.prism");
    std::string error;
    REQUIRE(plugins::savePrismPreset(authored(), file, error)); // creates the folders
    const auto loaded = plugins::loadPrismPreset(file);
    REQUIRE(loaded);
    CHECK(loaded.device.displayName == "My Lead");
    CHECK_NEAR(parameter(loaded.device, "Volume"), -7.5, 1e-9);
    CHECK(loaded.warnings.empty());

    model::Device other;
    CHECK(! plugins::savePrismPreset(devices::nativeDeviceModel("Delay"), dir.getChildFile("x.prism"), error));
    const uint8_t junk[] = {'P', 'R', 'S', 'M', 1, 0, 0, 0, 9, 9, 9};
    CHECK(! plugins::decodePrismPreset(junk, other, error));
    const uint8_t newer[] = {'P', 'R', 'S', 'M', 99, 0, 0, 0, 0, 0, 0, 0};
    CHECK(! plugins::decodePrismPreset(newer, other, error));
    CHECK(error.find("newer") != std::string::npos);
    const auto text = dir.getChildFile("notes.prism");
    REQUIRE(text.replaceWithText("not a preset"));
    CHECK(! plugins::loadPrismPreset(text));
    CHECK(! plugins::loadPrismPreset(dir.getChildFile("missing.prism")));
    dir.deleteRecursively();
}

TEST_CASE("prism preset: Serum 1 FXP embeds its table and preserves controls and routing after an edit and reload")
{
    const auto bytes = test::serum1Fixture();
    auto result = plugins::importSerumPatch(bytes);
    REQUIRE(result);
    auto& device = result.device;
    REQUIRE(device.nativeContent);
    CHECK(device.nativeContent->data == bytes);
    CHECK(device.displayName == "Prism test");
    CHECK_NEAR(parameter(device, "Osc.0/Octave"), 1, 1e-6);
    CHECK_NEAR(parameter(device, "Osc.0/Level"), .5625, 1e-6);
    CHECK_NEAR(parameter(device, "Mod.0/Source"), W::Env2, 1e-6);
    CHECK_NEAR(parameter(device, "Mod.0/Destination"), W::Osc1Position, 1e-6);
    std::string error;
    REQUIRE(devices::storeWavetableVoiceRate(device, 1, error));
    model::Device restored;
    REQUIRE(plugins::decodePrismPreset(plugins::encodePrismPreset(device), restored, error));
    auto processor = devices::createNative(restored);
    auto* synth = dynamic_cast<W*>(processor.get());
    REQUIRE(synth && synth->customTable(0));
    CHECK(synth->customTable(0)->frames() == 1);
    CHECK_NEAR(synth->customTable(0)->originalSamples()[512], plugins::serumTableGain, 1e-5);
    CHECK(synth->requestedVoiceRateFactor() == 1);
    synth->prepare(48000, 256);
    juce::AudioBuffer<float> audio(2, 256);
    audio.clear();
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8) 100), 0);
    synth->process(audio, midi);
    CHECK(audio.getMagnitude(0, 256) > .001f);
}

TEST_CASE("prism preset: FXP high pass, compressor threshold and end-of-cycle ramp survive import")
{
    for (bool modern : {false, true})
    {
        auto imported = plugins::importSerumPatch(test::serum1Fixture(true, modern));
        REQUIRE(imported);
        auto processor = devices::createNative(imported.device);
        auto* synth = dynamic_cast<W*>(processor.get());
        REQUIRE(synth);
        const auto ramp = synth->lfoCurve(0);
        CHECK_NEAR(ramp.eval(.25f), .25, .001);
        CHECK_NEAR(ramp.eval(.99f), .99, .001);
        const int mode = synth->fxParameterIndex(9, 2), threshold = synth->fxParameterIndex(6, 2);
        REQUIRE(mode >= 0 && threshold >= 0);
        CHECK_NEAR(synth->getParameter(mode), 1, 0);
        CHECK_NEAR(synth->getParameter(threshold), -4, .05);
    }
}

TEST_CASE("prism preset: reject unrelated FXPs, bad length, corrupt compressed state and truncation")
{
    const auto bytes = test::serum1Fixture();
    for (const size_t offset : {8u, 16u, 56u, 60u})
    {
        auto bad = bytes;
        bad[offset] ^= 1;
        CHECK(! plugins::importSerumPatch(bad));
    }
    for (size_t length = 0; length < bytes.size(); length += 17)
        CHECK(! plugins::importSerumPatch(std::span(bytes).first(length)));
}

TEST_CASE("prism preset: resolve a sibling library from a relocated bank and Windows-style references")
{
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("PrismTest", "", false);
    const auto folder = root.getChildFile("Presets/Bank/Bass");
    const auto file = root.getChildFile("Noises/Custom/example.aif");
    REQUIRE(folder.createDirectory().wasOk());
    REQUIRE(file.getParentDirectory().createDirectory().wasOk());
    REQUIRE(file.create().wasOk());
    CHECK(plugins::serumAsset(folder.getFullPathName().toStdString(), "Noises\\Custom\\example.aif", "Noises") == file);
    CHECK(root.deleteRecursively());
}
