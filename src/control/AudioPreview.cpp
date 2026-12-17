#include "control/AudioPreview.h"
#include "engine/AudioClipPlayer.h"
#include "engine/AudioFileFormats.h"
#include "engine/TempoAnalysis.h"
#include <juce_dsp/juce_dsp.h>
#include <juce_graphics/juce_graphics.h>
#include <numbers>

namespace sonora::control
{
namespace
{
constexpr int rate = 44100;
using Buffer = juce::AudioBuffer<float>;

double rounded(double x) { return std::round(x * 100) / 100; }
double db(double x) { return rounded(20 * std::log10(std::max(1.e-6, x))); }

// Use both channels' power, so out-of-phase material remains visible. Time runs left to
// right. Log frequency increases from 22 Hz at the bottom to 20 kHz at the top.
juce::var analyse(Buffer& audio)
{
    const int frames = audio.getNumSamples();
    double cross = 0, left = 0, right = 0, peak = 0;
    for (int i = 0; i < frames; ++i)
    {
        const double a = audio.getSample(0, i), b = audio.getSample(1, i);
        if (! std::isfinite(a) || ! std::isfinite(b)) throw std::runtime_error("Non-finite audio");
        left += a * a; right += b * b; cross += a * b;
        peak = std::max({peak, std::abs(a), std::abs(b)});
    }
    constexpr int n = 4096, width = 480, height = 192;
    juce::Image image(juce::Image::RGB, width, height, true, juce::SoftwareImageType());
    juce::dsp::FFT fft(12);
    juce::dsp::WindowingFunction<float> hann(n, juce::dsp::WindowingFunction<float>::hann, false);
    std::array<float, n * 2> input{};
    std::array<double, n / 2> power{}, interval{};
    std::array<double, 5> bands{};
    juce::Array<juce::var> timeline;
    const int bins = std::clamp(static_cast<int>(std::ceil(frames * 4. / rate)), 1, 48);
    int segment = 0;
    for (int x = 0; x < width; ++x)
    {
        const int centre = static_cast<int>((x + .5) * frames / width);
        power.fill(0);
        for (int channel = 0; channel < 2; ++channel)
        {
            input.fill(0);
            const int start = std::max(0, centre - n / 2);
            std::copy_n(audio.getReadPointer(channel, start), std::min(frames, centre + n / 2) - start,
                        input.data() + start - centre + n / 2);
            hann.multiplyWithWindowingTable(input.data(), n);
            fft.performFrequencyOnlyForwardTransform(input.data(), true);
            for (size_t k = 1; k < power.size(); ++k) power[k] += static_cast<double>(input[k]) * input[k];
        }
        for (size_t k = 1; k < power.size(); ++k)
        {
            const double hz = static_cast<double>(k) * rate / n;
            bands[hz < 80 ? 0 : hz < 250 ? 1 : hz < 2000 ? 2 : hz < 6000 ? 3 : 4] += power[k];
            interval[k] += power[k];
        }
        for (int y = 0; y < height; ++y)
        {
            const auto index = [](int row) { return static_cast<size_t>(22. * std::pow(20000. / 22., row / 192.) * n / rate); };
            const auto lo = index(y), hi = std::max(lo + 1, index(y + 1));
            const auto energy = *std::max_element(power.data() + lo, power.data() + hi);
            const float strength = static_cast<float>(std::clamp((db(std::sqrt(energy * .5) * 4 / n) + 85.) / 85., 0., 1.));
            image.setPixelAt(x, height - y - 1, juce::Colour::fromHSV(.7f - .62f * strength, .81f, strength, 1.f));
        }
        if ((x + 1) * bins >= (segment + 1) * width)
        {
            const int i = static_cast<int>(std::max_element(interval.begin(), interval.end()) - interval.begin());
            double frequency = 0;
            if (i > 0 && i < n / 2 - 1 && interval[static_cast<size_t>(i)] > 1.e-5)
            {
                const auto* p = interval.data() + i;
                const double a = std::log(p[-1] + 1.e-20), b = std::log(p[0] + 1.e-20), c = std::log(p[1] + 1.e-20);
                frequency = (i + .5 * (a - c) / std::min(-1.e-9, a - 2 * b + c)) * rate / n;
            }
            const int first = frames * segment / bins, last = frames * (segment + 1) / bins;
            timeline.add(object({{"s", rounded(static_cast<double>(first) / rate)}, {"peakHz", rounded(frequency)},
                {"peakDb", db(audio.getMagnitude(first, last - first))}}));
            interval.fill(0); ++segment;
        }
    }
    double total = 0;
    for (auto value : bands) total += value;
    juce::Array<juce::var> percentages;
    for (auto value : bands) percentages.add(rounded(100 * value / std::max(total, 1.e-20)));
    juce::MemoryOutputStream png;
    juce::PNGImageFormat().writeImageToStream(image, png);
    auto data = object({{"durationSeconds", static_cast<double>(frames) / rate}, {"peakDbFS", db(peak)},
        {"rmsDbFS", db(std::sqrt((left + right) / (2 * frames)))}, {"correlation", rounded(cross / std::max(1.e-20, std::sqrt(left * right)))},
        {"powerPercentBelow80_250_2000_6000_above", percentages}, {"timeline", timeline},
        {"spectrumPng", juce::Base64::toBase64(png.getData(), png.getDataSize())},
        {"spectrumAxes", "Time left to right, log frequency 22 Hz bottom to 20 kHz top. peakHz is strongest frequency, not necessarily pitch."}});
    if (frames >= rate * 3)
    {
        const auto tempo = engine::estimateSampleTempo(audio, rate, 120, false);
        if (tempo.bpm > 0 && tempo.confidence > .2) data.getDynamicObject()->setProperty("estimatedBpm", rounded(tempo.bpm));
    }
    // Preserve the measured levels above, attenuate only over-range float samples for PCM.
    if (peak > 1.) audio.applyGain(static_cast<float>(1. / peak));
    data.getDynamicObject()->setProperty("previewAttenuationDb", db(std::max(1., peak)));
    juce::MemoryBlock wav;
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream>(wav, false);
    auto writer = juce::WavAudioFormat().createWriterFor(stream,
        juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
    if (! writer || ! writer->writeFromAudioSampleBuffer(audio, 0, frames)) throw std::runtime_error("Cannot encode preview");
    writer.reset();
    data.getDynamicObject()->setProperty("wav", juce::Base64::toBase64(wav.getData(), wav.getSize()));
    return data;
}

Buffer readExcerpt(juce::AudioFormatReader& reader, double offset, double seconds)
{
    const double sr = reader.sampleRate;
    const auto first = static_cast<juce::int64>(std::round(offset * sr));
    const int count = static_cast<int>(std::min(reader.lengthInSamples - first, static_cast<juce::int64>(std::ceil(seconds * sr))));
    if (count <= 0) throw std::runtime_error("Offset is past the end of this file");
    Buffer input(2, count);
    if (! reader.read(&input, 0, count, first, true, true)) throw std::runtime_error("Cannot read this audio range");
    if (reader.numChannels == 1) input.copyFrom(1, 0, input, 0, 0, count);
    if (std::abs(sr - rate) < .01) return input;
    Buffer output(2, std::max(1, static_cast<int>(std::round(static_cast<double>(count) * rate / sr))));
    for (int ch = 0; ch < 2; ++ch)
    {
        juce::WindowedSincInterpolator resampler;
        const double ratio = sr / rate;
        const int delay = static_cast<int>(std::round(resampler.getBaseLatency() / ratio));
        std::vector<float> resized(static_cast<size_t>(output.getNumSamples() + delay));
        resampler.process(ratio, input.getReadPointer(ch), resized.data(), output.getNumSamples() + delay, count, 0);
        output.copyFrom(ch, 0, resized.data() + delay, output.getNumSamples());
    }
    return output;
}

Buffer render(const model::Clip& clip, std::shared_ptr<engine::SampleSlot> slot, double tempo, bool session,
              double offset, double seconds)
{
    auto prepared = session ? engine::prepareSessionClip(clip, slot) : engine::prepareClip(clip, slot);
    const double start = prepared.currentStart + offset * tempo / 60.;
    const double length = std::min(seconds, (prepared.currentEnd - start) * 60. / tempo);
    if (! std::isfinite(length) || length <= 0) throw std::runtime_error("Offset is past the end of this clip");
    constexpr int block = 512;
    Buffer audio(2, static_cast<int>(std::ceil(length * rate))), scratch(2, block);
    engine::AudioPlayState player;
    player.prepare(rate, block);
    const double spb = 60. * rate / tempo;
    for (int pos = 0; pos < audio.getNumSamples(); pos += block)
    {
        const int count = std::min(block, audio.getNumSamples() - pos);
        scratch.clear();
        player.render(prepared, {0, count, start + pos / spb, spb}, tempo, scratch);
        for (int ch = 0; ch < 2; ++ch) audio.copyFrom(ch, pos, scratch, ch, 0, count);
    }
    return audio;
}
}

AudioWork audioPreview(juce::File file, double offset, double seconds, juce::var receipt,
                       std::optional<model::Clip> clip, double tempo, bool session, std::shared_ptr<engine::SampleSlot> slot)
{
    return [=]() mutable {
        auto* out = receipt.getDynamicObject();
        try
        {
            if (! std::isfinite(offset) || offset < 0 || offset > 86400 || ! std::isfinite(seconds) || seconds <= 0 || seconds > 12)
                throw std::runtime_error("Choose a preview up to 12 seconds long");
            if (! file.existsAsFile() || ! engine::isAudioFile(file)) throw std::runtime_error("Missing or unsupported audio file");
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            if (! reader || reader->sampleRate < 8000 || reader->sampleRate > 384000 || reader->lengthInSamples <= 0)
                throw std::runtime_error("Cannot decode this audio file");
            double duration = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            Buffer audio;
            if (clip)
            {
                if (! std::isfinite(tempo) || tempo <= 0) throw std::runtime_error("Invalid project tempo");
                if (slot)
                {
                    for (int i = 0; i < 500 && ! slot->get() && ! slot->failed(); ++i) juce::Thread::sleep(10);
                }
                else
                {
                    if (reader->lengthInSamples > 32000000) throw std::runtime_error("Load the clip first or choose source mode");
                    engine::SampleCache cache;
                    slot = engine::SampleSlot::makeReady(cache.load(file.getFullPathName().toStdString()));
                }
                if (! slot->get()) throw std::runtime_error("Clip sample is missing or still loading");
                audio = render(*clip, slot, tempo, session, offset, seconds);
                duration = (clip->currentEnd - clip->currentStart) * 60. / tempo;
            }
            else audio = readExcerpt(*reader, offset, seconds);
            auto data = analyse(audio);
            auto* metadata = data.getDynamicObject();
            metadata->setProperty("source", clip ? "isolated audio clip before track effects, auditioned even if muted" : "source file");
            metadata->setProperty("offsetSeconds", offset);
            metadata->setProperty("name", file.getFileName());
            if (session && clip && clip->loop.enabled) metadata->setProperty("looping", true);
            else metadata->setProperty("totalSeconds", duration);
            out->setProperty("data", data);
            out->setProperty("status", "observed");
        }
        catch (const std::exception& error)
        {
            out->setProperty("ok", false);
            out->setProperty("status", "failed");
            out->setProperty("error", object({{"code", "audio_unavailable"}, {"message", juce::String::fromUTF8(error.what())}}));
        }
        return receipt;
    };
}
juce::var previewSummary(const juce::var& result)
{
    auto data = result["data"];
    if (! data.hasProperty("wav")) return result;
    auto summary = object({});
    for (const auto& field : data.getDynamicObject()->getProperties())
        if (field.name != juce::Identifier("wav") && field.name != juce::Identifier("spectrumPng"))
            summary.getDynamicObject()->setProperty(field.name, field.value);
    auto copy = object({});
    for (const auto& field : result.getDynamicObject()->getProperties())
        copy.getDynamicObject()->setProperty(field.name, field.name == juce::Identifier("data") ? summary : field.value);
    return copy;
}
}
