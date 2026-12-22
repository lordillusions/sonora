#include "engine/MasterReference.h"
#include "engine/MasterSections.h"
#include "dsp/Dsp.h"

namespace sonora::engine
{
void MasterSpectrum::prepare(double rate)
{
    rate_ = rate;
    fill_ = 0;
    profile_ = {};
    sums_ = {};
    energies_ = {};
    image_ = {};
    points_ = {};
    for (int k = 0; k < size / 2; ++k) pointAt_[(size_t) k] = model::masterPointAt(k * rate / size);
    for (int i = 0; i < size; ++i)
        window_[(size_t) i] = .5f - .5f * std::cos(2.f * (float) M_PI * (float) i / size);
}

void MasterSpectrum::push(const float* l, const float* r, int count)
{
    for (int i = 0; i < count; ++i)
    {
        input_[(size_t) fill_++] = {l[i], r[i]};
        if (fill_ == size)
        {
            analyse();
            std::copy(input_.begin() + size / 2, input_.end(), input_.begin());
            fill_ = size / 2;
        }
    }
}

void MasterSpectrum::analyse()
{
    for (size_t i = 0; i < size; ++i) work_[i] = input_[i] * window_[i];
    fft_.transform(work_);
    // L + iR packs both real transforms. The conjugate pair cancels the cross terms.
    std::array<float, size / 2 + 1> power{};
    std::array<double, 3> bands{};
    std::array<double, 2> image{};
    std::array<double, model::masterCentres.size()> points{};
    for (size_t k = 1; k < size / 2; ++k)
    {
        power[k] = (std::norm(work_[k]) + std::norm(work_[size - k])) * (4.f / (size * size));
        const double hz = (double) k * rate_ / size;
        if (pointAt_[k] < 0) continue;
        bands[hz < 160 ? 0 : hz < 4000 ? 1 : 2] += power[k];
        points[(size_t) pointAt_[k]] += power[k];
        if (hz >= 320 && hz <= 16000)
        {
            // X[k] = L + iR. For real channels Im(X[k] X[-k]) = 2 Re(L R*).
            // The sum and difference powers retain phase, even for hard pans.
            const float cross = std::imag(work_[k] * work_[size - k]) * (8.f / (size * size));
            image[0] += .5 * std::max(0.f, power[k] + cross);
            image[1] += .5 * std::max(0.f, power[k] - cross);
        }
    }
    ++profile_.frames;
    const bool audible = bands[0] + bands[1] + bands[2] > 1.e-7;
    if (audible)
    {
        ++profile_.audible;
        for (size_t j = 0; j < image.size(); ++j)
        {
            image_[j] += image[j];
            profile_.image[j] = (float) (image_[j] / (double) profile_.audible);
        }
        for (size_t j = 0; j < points.size(); ++j)
        {
            points_[j] += points[j];
            profile_.points[j] = (float) (points_[j] / (double) profile_.audible);
        }
        for (size_t j = 0; j < 3; ++j)
        {
            energies_[j] += bands[j];
            profile_.energy[j] = (float) (energies_[j] / (double) profile_.audible);
        }
    }
    for (size_t j = 0; j < sums_.size(); ++j)
    {
        const double bin = 20 * std::pow(1000., (double) j / (double) (sums_.size() - 1)) * size / rate_;
        const auto a = (size_t) std::min(bin, (double) size / 2 - 1);
        float peak = bin >= size / 2 ? 0.f : std::lerp(power[a], power[a + 1], (float) (bin - (double) a));
        for (auto k = (size_t) std::ceil(bin * .982); k < size / 2 && (double) k <= bin * 1.018; ++k)
            peak = std::max(peak, power[k]);
        profile_.current[j] = peak;
        if (audible)
        {
            sums_[j] += peak;
            profile_.mean[j] = (float) (sums_[j] / (double) profile_.audible);
        }
    }
}

std::unique_ptr<MasterReference> MasterReference::read(const juce::File& path, std::atomic<bool>& cancelled)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(path));
    if (! reader || reader->numChannels == 0 || reader->numChannels > 2 || reader->sampleRate < 8000
        || reader->lengthInSamples < 4096 || reader->lengthInSamples > 48000000) return {};
    auto ref = std::make_unique<MasterReference>();
    ref->rate = reader->sampleRate;
    ref->name = path.getFileNameWithoutExtension().toStdString();
    ref->audio.setSize(2, (int) reader->lengthInSamples);
    MasterSpectrum spectrum;
    spectrum.prepare(ref->rate);
    dsp::LoudnessMeter meter(ref->rate);
    MasterSections sections(ref->rate);
    // Peak-only overviews of loud masters are nearly solid. Use the stereo RMS
    // of each time slice for the outline, normalized only for the drawing.
    constexpr auto columns = std::tuple_size_v<decltype(ref->waveform)>;
    std::array<double, columns> power{};
    std::array<int, columns> counts{};
    for (int i = 0; i < ref->audio.getNumSamples(); i += 16384)
    {
        const int n = std::min(16384, ref->audio.getNumSamples() - i);
        if (cancelled.load() || ! reader->read(&ref->audio, i, n, i, true, true)) return {};
        if (reader->numChannels == 1) ref->audio.copyFrom(1, i, ref->audio, 0, i, n);
        for (int j = 0; j < n; ++j)
        {
            const auto index = (size_t) (i + j) * ref->waveform.size() / (size_t) ref->audio.getNumSamples();
            const double left = ref->audio.getSample(0, i + j), right = ref->audio.getSample(1, i + j);
            if (! std::isfinite(left) || ! std::isfinite(right)) return {};
            power[index] += left * left + right * right;
            ++counts[index];
        }
        const auto* l = ref->audio.getReadPointer(0, i);
        const auto* r = ref->audio.getReadPointer(1, i);
        sections.push(spectrum, meter, l, r, n);
    }
    double highest = 1.e-18;
    for (size_t i = 0; i < power.size(); ++i)
    {
        power[i] /= std::max(1, counts[i]);
        highest = std::max(highest, power[i]);
    }
    for (size_t i = 0; i < power.size(); ++i) ref->waveform[i] = (float) std::sqrt(power[i] / highest);
    ref->profile = spectrum.profile();
    ref->focus = sections.focus(sections.select().dense);
    ref->lufs = meter.integrated();
    ref->peak = meter.truePeakDb();
    return ref;
}

void ReferencePlayer::install(std::unique_ptr<MasterReference> reference)
{
    const juce::ScopedLock guard(lock_);
    file_.swap(reference);
    position_ = mix_ = 0;
    gain_ = 1;
    progress = 0;
    seek = -1;
    selected = false;
    trimDb = 0;
}

void ReferencePlayer::render(float* const* out, int channels, int n, double rate, bool playing)
{
    if (! file_ || (! active.load(std::memory_order_relaxed) && mix_ <= 0)) return;
    const int length = file_->audio.getNumSamples();
    const float start = seek.exchange(-1);
    if (start >= 0) position_ = std::min(1.f, start) * (length - 1.);
    if (! playing) { mix_ = 0; return; }
    const float target = selected.load() && active.load() ? 1.f : 0.f;
    const float gain = dsp::dbToGain(trimDb.load());
    const float step = (float) (1 / (.008 * rate));
    const double speed = file_->rate / rate;
    for (int i = 0; i < n; ++i)
    {
        const int a = (int) position_, b = (a + 1) % length;
        mix_ += std::clamp(target - mix_, -step, step);
        gain_ += step * (gain - gain_);
        if (mix_ > 0)
            for (int ch = 0; ch < std::min(2, channels); ++ch)
                if (out[ch])
                {
                    const auto* samples = file_->audio.getReadPointer(ch);
                    const float x = std::lerp(samples[a], samples[b], (float) (position_ - a));
                    out[ch][i] = std::lerp(out[ch][i], x * gain_, mix_);
                }
        position_ += speed;
        if (position_ >= length) position_ -= length;
    }
    progress.store((float) (position_ / length), std::memory_order_relaxed);
}
} // namespace sonora::engine
