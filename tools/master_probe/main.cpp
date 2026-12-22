// MAS-11: Sonora Master from the command line.
//
//   master_probe --list                          the reference suite's presets found on this machine
//   master_probe --check                         applies every preset found; counts complete / partial / failed
//   master_probe --preset <file.xml> [--bpm 128] [--in in.wav --out out.wav] [--values]
//   master_probe --set "MaxGain=6" ... --in in.wav --out out.wav      (parameters by id; percent as 0..1)
//
// A render is latency compensated (the output lines up with the input) and prints the latency.
#include "devices/native/SonoraMaster.h"
#include "devices/native/SonoraMasterAssist.h"
#include "devices/native/SonoraMasterPresets.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cstdio>
#include <map>

using namespace sonora;

namespace
{
int render(devices::SonoraMaster& device, const juce::File& in, const juce::File& out)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(in));
    if (reader == nullptr) { std::fprintf(stderr, "error: cannot read %s\n", in.getFullPathName().toRawUTF8()); return 1; }
    const int frames = (int) reader->lengthInSamples, block = 512;
    juce::AudioBuffer<float> source(2, frames);
    reader->read(&source, 0, frames, 0, true, true);
    if (reader->numChannels == 1) source.copyFrom(1, 0, source, 0, 0, frames);
    device.setBypassed(false);
    device.prepare(reader->sampleRate, block);
    const int latency = device.latencySamples();
    juce::AudioBuffer<float> work(2, frames + latency + block);
    work.clear();
    for (int ch = 0; ch < 2; ++ch) work.copyFrom(ch, 0, source, ch, 0, frames);
    juce::MidiBuffer midi;
    for (int at = 0; at + block <= work.getNumSamples(); at += block)
    {
        juce::AudioBuffer<float> part(work.getArrayOfWritePointers(), 2, at, block);
        device.process(part, midi);
    }
    juce::AudioBuffer<float> result(2, frames);
    for (int ch = 0; ch < 2; ++ch) result.copyFrom(ch, 0, work, ch, latency, frames);
    out.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream(out.createOutputStream().release());
    if (stream == nullptr) return 1;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(reader->sampleRate).withNumChannels(2).withBitsPerSample(32)
                    .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)));
    if (writer == nullptr) return 1;
    writer->writeFromAudioSampleBuffer(result, 0, frames);
    std::printf("latency %d\n", latency);
    return 0;
}

void printResult(const devices::MasterPresetResult& r)
{
    std::printf("preset: %s\n", r.name.c_str());
    if (! r.comment.empty()) std::printf("comment: %s\n", r.comment.c_str());
    std::string chain;
    for (const auto& name : r.chain) chain += (chain.empty() ? "" : " > ") + name;
    std::printf("chain: %s\n", chain.c_str());
    std::printf("applied: %d modules, %s\n", r.modules, ! r.ok ? r.error.c_str() : r.notes.empty() ? "complete" : "partial");
    for (const auto& note : r.notes) std::printf("  note: %s\n", note.c_str());
}
} // namespace

int main(int argc, char** argv)
{
    juce::StringArray args(argv + 1, argc - 1);
    const auto value = [&](const char* flag) {
        const int i = args.indexOf(flag);
        return i >= 0 && i + 1 < args.size() ? args[i + 1] : juce::String();
    };
    if (args.contains("--list"))
    {
        const auto presets = devices::scanMasterPresets();
        for (const auto& p : presets) std::printf("%s\t%s\t%s\n", p.folder.c_str(), p.name.c_str(), p.path.c_str());
        std::fprintf(stderr, "%d presets\n", (int) presets.size());
        return 0;
    }
    if (args.contains("--check"))
    {
        int complete = 0, partial = 0, failed = 0;
        std::map<std::string, int> notes;
        for (const auto& p : devices::scanMasterPresets())
        {
            devices::SonoraMaster device;
            const auto r = devices::applyMasterPreset(device, p.path);
            if (! r.ok) { ++failed; std::printf("FAILED %s / %s: %s\n", p.folder.c_str(), p.name.c_str(), r.error.c_str()); }
            else if (r.notes.empty()) ++complete;
            else ++partial;
            for (const auto& note : r.notes) ++notes[note.substr(0, note.find(" (number"))];
        }
        std::printf("%d complete, %d partial, %d failed\n", complete, partial, failed);
        for (const auto& [note, count] : notes) std::printf("%5d  %s\n", count, note.c_str());
        return failed > 0 ? 1 : 0;
    }
    devices::SonoraMaster device;
    if (const auto preset = value("--preset"); preset.isNotEmpty())
    {
        const auto bpm = value("--bpm");
        const auto r = devices::applyMasterPreset(device, preset.toStdString(), bpm.isEmpty() ? 120.0 : bpm.getDoubleValue());
        printResult(r);
        if (! r.ok) return 1;
    }
    for (int i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--set")
        {
            const auto id = args[i + 1].upToFirstOccurrenceOf("=", false, false).toStdString();
            const int index = device.find(id);
            if (index < 0) { std::fprintf(stderr, "error: no parameter %s\n", id.c_str()); return 1; }
            device.setParameter(index, args[i + 1].fromFirstOccurrenceOf("=", false, false).getFloatValue());
        }
    if (const auto assist = value("--assist"); assist.isNotEmpty())
    {
        // The one-click assistant on the first 8 s of --in (or from --at seconds).
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File::getCurrentWorkingDirectory().getChildFile(value("--in"))));
        if (reader == nullptr) { std::fprintf(stderr, "error: --assist needs --in file\n"); return 1; }
        const auto start = (juce::int64) (value("--at").getDoubleValue() * reader->sampleRate);
        const int frames = (int) std::min<juce::int64>((juce::int64) (devices::SonoraMaster::learnSeconds * reader->sampleRate), reader->lengthInSamples - start);
        juce::AudioBuffer<float> audio(2, std::max(1, frames));
        reader->read(&audio, 0, frames, start, true, true);
        int target = 0;
        const auto targets = devices::masterAssistTargets();
        for (size_t i = 0; i < targets.size(); ++i)
            if (assist.equalsIgnoreCase(targets[i].name)) target = (int) i;
        const auto lufs = value("--lufs");
        const auto began = juce::Time::getMillisecondCounterHiRes();
        const auto r = devices::masterAssist(audio.getReadPointer(0), audio.getReadPointer(1), frames, reader->sampleRate, target, lufs.isEmpty() ? 1.f : lufs.getFloatValue());
        std::printf("assist: %s (%.0f ms)\n", r.summary().c_str(), juce::Time::getMillisecondCounterHiRes() - began);
        if (! r.ok) return 1;
        std::printf("  impact %.0f %.0f %.0f %.0f   width %.0f %.0f %.0f %.0f\n", (double) r.impact[0], (double) r.impact[1], (double) r.impact[2],
                    (double) r.impact[3], (double) r.width[0], (double) r.width[1], (double) r.width[2], (double) r.width[3]);
        for (const auto& band : r.eq) std::printf("  eq %s %.0f Hz %+.2f dB q %.2f\n", band.shape == 1 ? "low shelf" : band.shape == 2 ? "high shelf" : "bell", (double) band.hz, (double) band.gain, (double) band.q);
        devices::applyMasterAssist(device, r);
    }
    if (args.contains("--values"))
        for (size_t i = 0; i < device.parameters().size(); ++i)
            if (const auto& info = device.parameters()[i]; std::abs(device.getParameter((int) i) - info.defaultValue) > 1.0e-6f)
                std::printf("  %s = %g\n", info.id.c_str(), (double) device.getParameter((int) i));
    if (const auto in = value("--in"), out = value("--out"); in.isNotEmpty() && out.isNotEmpty())
        return render(device, juce::File::getCurrentWorkingDirectory().getChildFile(in), juce::File::getCurrentWorkingDirectory().getChildFile(out));
    return 0;
}
