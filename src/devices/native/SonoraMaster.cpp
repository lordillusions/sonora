#include "devices/native/SonoraMaster.h"

namespace sonora::devices
{
namespace m = dsp::master;

struct SonoraMaster::Builder
{
    SonoraMaster& d;
    std::vector<ParameterInfo> infos;
    std::vector<Binding> bindings;
    std::vector<UiGroup> groups;
    std::string prefix;

    void group(const std::string& title, int columns = 0) { groups.push_back({title, {}, columns}); }
    void add(ParameterInfo info, Binding::Kind kind, void* target)
    {
        info.id = prefix + info.id;
        groups.back().params.push_back((int) infos.size());
        infos.push_back(std::move(info));
        bindings.push_back({kind, target});
    }
    void value(const char* id, const char* label, float lo, float hi, float init, const char* unit, float& target)
    {
        if (std::string_view(unit) == "%") add(makeParam(id, label, lo * .01f, hi * .01f, init * .01f, unit), Binding::Percent, &target);
        else add(makeParam(id, label, lo, hi, init, unit), Binding::Float, &target);
    }
    void toggle(const char* id, const char* label, bool init, bool& target)
    {
        add(makeParam(id, label, 0, 1, init ? 1.f : 0.f, "", true), Binding::Bool, &target);
    }
    void choice(const char* id, const char* label, std::vector<std::string> names, int init, int& target)
    {
        const float top = (float) names.size() - 1;
        add(makeParam(id, label, 0, top, (float) init, "", false, std::move(names)), Binding::Int, &target);
    }
    void count(const char* id, const char* label, int lo, int hi, int init, int& target)
    {
        add(makeParam(id, label, (float) lo, (float) hi, (float) init), Binding::Int, &target);
    }
};

const char* SonoraMaster::moduleName(int module)
{
    static constexpr const char* names[]{"Equalizer", "Dynamics", "Stabilizer", "Clarity", "Impact", "Low End Focus",
                                         "Exciter", "Imager", "Maximizer"};
    return module >= 0 && module < moduleCount ? names[module] : "";
}

namespace
{
std::string numbered(const char* stem, int i, const char* tail) { return stem + std::to_string(i + 1) + tail; }
}

SonoraMaster::SonoraMaster() : NativeDevice([this] {
    Builder b{*this, {}, {}, {}, {}};
    const auto begin = [&](int module, const char* prefix, bool init) {
        b.prefix = prefix;
        b.group(moduleName(module));
        first_[module] = enable_[module] = (int) b.infos.size();
        b.toggle("On", "On", init, on_[module]);
    };
    const std::vector<std::string> shapes{"Bell", "Low Shelf", "High Shelf", "Resonant LP", "Resonant HP", "Flat LP", "Flat HP",
        "Brickwall LP", "Brickwall HP", "Vintage Low Shelf", "Vintage High Shelf", "Baxandall Bass", "Baxandall Treble",
        "Resonant Low Shelf", "Resonant High Shelf", "Proportional Q", "Band Shelf"};

    begin(Eq, "Eq", false);
    b.choice("Mode", "Channels", {"Stereo", "Mid/Side", "Left/Right"}, 0, eqMode_);
    b.value("Scale", "Gain scale", 0, 200, 100, "%", equalizer_.p.gainScale);
    constexpr float eqHz[]{40, 100, 250, 600, 1500, 4000, 9000, 16000};
    for (int i = 0; i < m::Equalizer::numBands; ++i)
    {
        auto& band = equalizer_.p.bands[i];
        const auto id = [&](const char* tail) { return numbered("", i, tail); };
        b.toggle(id("On").c_str(), id(" On").c_str(), false, band.enabled);
        b.choice(id("Shape").c_str(), id(" Shape").c_str(), shapes, i == 0 ? 1 : i == 7 ? 2 : 0, eqShapes_[i]);
        b.value(id("Hz").c_str(), id(" Freq").c_str(), 20, 20000, eqHz[i], "Hz", band.freq);
        b.value(id("Gain").c_str(), id(" Gain").c_str(), -30, 15, 0, "dB", band.gain);
        b.value(id("Q").c_str(), id(" Q").c_str(), .2f, 12, .707f, "", band.q);
        b.choice(id("Ch").c_str(), id(" Channel").c_str(), {"Both", "Mid / Left", "Side / Right"}, 0, band.channel);
    }

    begin(Dyn, "Dyn", false);
    auto& dyn = dynamics_.p;
    b.count("Bands", "Bands", 1, 4, 1, dyn.bands);
    b.value("X1", "Split 1", 20, 20000, 140, "Hz", dyn.crossover[0]);
    b.value("X2", "Split 2", 20, 20000, 2000, "Hz", dyn.crossover[1]);
    b.value("X3", "Split 3", 20, 20000, 10000, "Hz", dyn.crossover[2]);
    b.choice("Detector", "Detector", {"Peak", "RMS", "Envelope"}, 0, dynDetector_);
    b.value("Look", "Look-ahead", 0, 10, 1, "ms", dyn.lookahead);
    b.choice("Filter", "Detection", {"Off", "High-pass", "Tilt"}, 0, dynFilter_);
    b.value("FilterHz", "Filter", 20, 2000, 200, "Hz", dyn.filterHz);
    b.count("Slope", "Slope", 0, 3, 1, dyn.filterSlope);
    b.value("Thrust", "Thrust", 0, 100, 0, "%", dyn.thrust);
    b.value("Gain", "Gain", -20, 20, 0, "dB", dyn.gain);
    b.value("Mix", "Mix", 0, 100, 100, "%", dyn.mix);
    b.toggle("Auto", "Auto gain", false, dyn.autoGain);
    b.toggle("Link", "Stereo link", true, dyn.stereoLink);
    for (int i = 0; i < m::Dynamics::maxBands; ++i)
    {
        auto& band = dyn.band[i];
        const auto id = [&](const char* tail) { return numbered("", i, tail); };
        b.value(id("Thresh").c_str(), id(" Threshold").c_str(), -60, 0, -12, "dB", band.threshold);
        b.value(id("Ratio").c_str(), id(" Ratio").c_str(), .1f, 30, 2, "", band.ratio);
        b.value(id("LimThresh").c_str(), id(" Limiter").c_str(), -60, 0, 0, "dB", band.limThreshold);
        b.value(id("LimRatio").c_str(), id(" Lim ratio").c_str(), 1, 30, 10, "", band.limRatio);
        b.value(id("Knee").c_str(), id(" Knee").c_str(), 0, 10, 10, "", band.knee);
        b.value(id("Attack").c_str(), id(" Attack").c_str(), .1f, 500, 20, "ms", band.attack);
        b.value(id("Release").c_str(), id(" Release").c_str(), 1, 5000, 60, "ms", band.release);
        b.value(id("Gain").c_str(), id(" Gain").c_str(), -20, 20, 0, "dB", band.gain);
        b.value(id("Mix").c_str(), id(" Mix").c_str(), 0, 100, 100, "%", band.mix);
        b.toggle(id("Bypass").c_str(), id(" Bypass").c_str(), false, band.bypass);
    }

    begin(Stab, "Stab", false);
    auto& st = stabilizer_.p;
    b.choice("Mode", "Mode", {"Shape", "Cut"}, 0, st.mode);
    b.choice("Target", "Target", {"Balanced", "Brighter", "Warmer", "Flat mids", "Modern"}, 0, st.target);
    b.value("Amount", "Amount", 0, 100, 50, "%", st.amount);
    b.value("Speed", "Speed", 0, 100, 50, "%", st.speed);
    b.value("Smoothing", "Smoothing", 0, 100, 50, "%", st.smoothing);
    b.value("Flattening", "Flattening", 0, 100, 70, "%", st.flattening);
    b.value("Sensitivity", "Sensitivity", 0, 100, 30, "%", st.sensitivity);
    b.value("CutSpeed", "Cut speed", 0, 100, 100, "%", st.cutSpeed);
    b.value("Low", "Low", 0, 100, 100, "%", st.lowAmount);
    b.value("Mid", "Mid", 0, 100, 100, "%", st.midAmount);
    b.value("High", "High", 0, 100, 100, "%", st.highAmount);

    begin(Clar, "Clar", false);
    auto& cl = clarity_.p;
    b.value("Amount", "Amount", 0, 100, 50, "%", cl.amount);
    b.value("Tilt", "Tilt", -6, 6, 0, "dB", cl.tilt);
    b.value("Attack", "Attack", 0, 1000, 100, "ms", cl.attack);
    b.value("Release", "Release", 0, 1000, 100, "ms", cl.release);
    b.value("LowHz", "From", 20, 20000, 300, "Hz", cl.lowHz);
    b.value("HighHz", "To", 20, 20000, 20000, "Hz", cl.highHz);

    begin(Imp, "Imp", false);
    auto& im = impact_.p;
    for (int i = 0; i < m::Impact::bands; ++i)
        b.value(numbered("Amount", i, "").c_str(), numbered("Band ", i, "").c_str(), -100, 100, 0, "%", im.amount[i]);
    b.value("X1", "Split 1", 20, 20000, 160, "Hz", im.crossover[0]);
    b.value("X2", "Split 2", 20, 20000, 1000, "Hz", im.crossover[1]);
    b.value("X3", "Split 3", 20, 20000, 6000, "Hz", im.crossover[2]);
    b.value("Envelope", "Envelope", 10, 500, 80, "ms", im.envelopeMs);
    b.value("Attack", "Attack", 1, 50, 1, "ms", im.attackMs);
    b.value("Sens", "Sensitivity", -60, 0, -30, "dB", im.sensitivity);
    b.value("Global", "Amount", 0, 100, 100, "%", im.globalAmount);
    b.toggle("Link", "Link", false, im.link);

    begin(Lef, "Lef", false);
    auto& le = lowEnd_.p;
    b.choice("Mode", "Mode", {"Punchy", "Smooth"}, 0, lefMode_);
    b.value("Contrast", "Contrast", -100, 100, 0, "%", le.contrast);
    b.value("Gain", "Gain", -12, 12, 0, "dB", le.gain);
    b.value("LowHz", "From", 20, 300, 20, "Hz", le.lowHz);
    b.value("HighHz", "To", 20, 300, 250, "Hz", le.highHz);
    b.value("Mix", "Mix", 0, 100, 100, "%", le.mix);

    begin(Exc, "Exc", false);
    auto& ex = exciter_.p;
    b.count("Bands", "Bands", 1, 4, 1, ex.bands);
    b.value("X1", "Split 1", 20, 20000, 140, "Hz", ex.crossover[0]);
    b.value("X2", "Split 2", 20, 20000, 2000, "Hz", ex.crossover[1]);
    b.value("X3", "Split 3", 20, 20000, 10000, "Hz", ex.crossover[2]);
    b.toggle("Oversample", "Oversample", true, ex.oversample);
    b.value("PostHz", "Post filter", 1000, 20000, 5000, "Hz", ex.postFreq);
    b.value("PostGain", "Post gain", -12, 0, 0, "dB", ex.postGain);
    for (int i = 0; i < 4; ++i)
    {
        b.value(numbered("Amount", i, "").c_str(), numbered("Amount ", i, "").c_str(), 0, 15, 0, "", ex.amount[i]);
        b.value(numbered("Mix", i, "").c_str(), numbered("Mix ", i, "").c_str(), 0, 100, 100, "%", ex.mix[i]);
        b.choice(numbered("Mode", i, "").c_str(), numbered("Mode ", i, "").c_str(),
                 {"Analog", "Retro", "Tape", "Tube", "Warm", "Triode", "Dual Triode"}, 5, exciterModes_[i]);
    }

    begin(Img, "Img", false);
    auto& ig = imager_.p;
    b.count("Bands", "Bands", 1, 4, 4, ig.bands);
    b.value("X1", "Split 1", 20, 20000, 140, "Hz", ig.crossover[0]);
    b.value("X2", "Split 2", 20, 20000, 2000, "Hz", ig.crossover[1]);
    b.value("X3", "Split 3", 20, 20000, 10000, "Hz", ig.crossover[2]);
    for (int i = 0; i < 4; ++i)
        b.value(numbered("Width", i, "").c_str(), numbered("Width ", i, "").c_str(), -100, 100, 0, "%", ig.width[i]);
    b.value("Amount", "Amount", 0, 100, 100, "%", ig.amount);
    b.toggle("Stereoizer", "Stereoizer", false, ig.stereoizer);
    b.choice("StereoMode", "Stereoizer mode", {"I", "II"}, 0, ig.stereoizerMode);
    b.value("Delay", "Delay", 1, 20, 6, "ms", ig.delayMs);
    b.toggle("Antiphase", "Prevent antiphase", false, ig.preventAntiphase);

    begin(Max, "Max", true);
    auto& mx = maximizer_.p;
    b.choice("Mode", "Mode", {"IRC I", "IRC II", "IRC III", "IRC IV", "IRC 5", "Low latency"}, 0, mx.mode);
    b.value("Gain", "Gain", -12, 48, 0, "dB", mx.gain);
    b.value("Ceiling", "Ceiling", -20, 0, -1, "dB", mx.ceiling);
    b.value("Character", "Character", 0, 10, 2, "", mx.character);
    b.toggle("TruePeak", "True peak", true, mx.truePeak);
    b.toggle("SoftClip", "Soft clip", false, mx.softClip);
    b.value("SoftClipMix", "Soft clip mix", 0, 100, 0, "%", mx.softClipMix);
    b.choice("SoftClipMode", "Soft clip mode", {"Light", "Moderate", "Heavy"}, 1, mx.softClipMode);
    b.value("Link", "Stereo link", 0, 100, 100, "%", mx.stereoLink);
    b.value("Upward", "Upward", 0, 10, 0, "dB", mx.upward);
    b.choice("Style", "Style", {"Pumping / Classic", "Balanced / Modern", "Crisp / Transient", "Clipping"}, 1, mx.style);

    // MAS-10h: where each module sits in the chain.
    b.prefix = "Pos";
    b.group("Chain");
    chain_ = (int) b.infos.size();
    constexpr const char* tags[]{"Eq", "Dyn", "Stab", "Clar", "Imp", "Lef", "Exc", "Img", "Max"};
    for (int i = 0; i < moduleCount; ++i)
        b.count(tags[i], (std::string(moduleName(i)) + " position").c_str(), 1, moduleCount, i + 1, position_[i]);

    bindings_ = std::move(b.bindings);
    groups_ = std::move(b.groups);
    return std::move(b.infos);
}()) {}

int SonoraMaster::find(const std::string& id) const
{
    const auto& infos = parameters();
    for (size_t i = 0; i < infos.size(); ++i)
        if (infos[i].id == id) return (int) i;
    return -1;
}

void SonoraMaster::sync()
{
    for (size_t i = 0; i < bindings_.size(); ++i)
    {
        const float v = value((int) i);
        const auto& b = bindings_[i];
        if (b.kind == Binding::Float) *static_cast<float*>(b.target) = v;
        else if (b.kind == Binding::Percent) *static_cast<float*>(b.target) = v * 100.f;
        else if (b.kind == Binding::Int) *static_cast<int*>(b.target) = (int) std::lround(v);
        else *static_cast<bool*>(b.target) = v >= .5f;
    }
    for (int i = 0; i < m::Equalizer::numBands; ++i) equalizer_.p.bands[i].shape = (m::Equalizer::Shape) eqShapes_[i];
    equalizer_.p.mode = (m::Equalizer::Mode) eqMode_;
    dynamics_.p.detector = (m::Dynamics::Detector) dynDetector_;
    dynamics_.p.filter = (m::Dynamics::DetectionFilter) dynFilter_;
    lowEnd_.p.mode = (m::LowEndFocus::Mode) lefMode_;
    for (int i = 0; i < 4; ++i) exciter_.p.mode[i] = (m::Exciter::Mode) exciterModes_[i];
    // Stable insertion sort by position: always a permutation, whatever the nine values are.
    for (int i = 0; i < moduleCount; ++i) order_[i] = i;
    for (int i = 1; i < moduleCount; ++i)
        for (int k = i; k > 0 && position_[order_[k]] < position_[order_[k - 1]]; --k) std::swap(order_[k], order_[k - 1]);
}

void SonoraMaster::order(int modules[moduleCount]) const
{
    for (int i = 0; i < moduleCount; ++i) modules[i] = i;
    for (int i = 1; i < moduleCount; ++i)
        for (int k = i; k > 0 && getParameter(chain_ + modules[k]) < getParameter(chain_ + modules[k - 1]); --k)
            std::swap(modules[k], modules[k - 1]);
}

void SonoraMaster::setOrder(const int modules[moduleCount])
{
    for (int i = 0; i < moduleCount; ++i)
        if (modules[i] >= 0 && modules[i] < moduleCount) setParameter(chain_ + modules[i], (float) (i + 1));
}

int SonoraMaster::moduleLatency(int module) const
{
    switch (module)
    {
        case Eq: return equalizer_.latency();
        case Dyn: return dynamics_.latency();
        case Stab: return stabilizer_.latency();
        case Clar: return clarity_.latency();
        case Imp: return impact_.latency();
        case Lef: return lowEnd_.latency();
        case Exc: return exciter_.latency();
        case Img: return imager_.latency();
        default: return maximizer_.latency();
    }
}

void SonoraMaster::prepare(double rate, int maxBlock)
{
    rate_ = rate;
    scratch_.assign((size_t) std::max(16, maxBlock), 0.f);
    int ring = 1 << 16;
    while (ring < rate * 1.5) ring <<= 1;        // above the longest latency of all modules together
    for (auto& b : bypass_) b.assign((size_t) ring, 0.f);
    bypassPos_ = 0;
    learnState_.store(0, std::memory_order_release);
    learnFill_.store(0, std::memory_order_relaxed);
    for (auto& channel : learn_) channel.assign((size_t) (rate * learnSeconds), 0.f);
    sync();
    equalizer_.prepare(rate);
    dynamics_.prepare(rate);
    stabilizer_.prepare(rate);
    clarity_.prepare(rate);
    impact_.prepare(rate);
    lowEnd_.prepare(rate);
    exciter_.prepare(rate);
    imager_.prepare(rate);
    maximizer_.prepare(rate);
    outputTap.prepare(rate);
    eqView_.prepare(rate);
    reset();
    // Known before the first block: hosts and the offline scan read it right after prepare().
    int latency = 0;
    for (int i = 0; i < moduleCount; ++i)
        if (on_[i]) latency += moduleLatency(i);
    latency_.store(latency, std::memory_order_relaxed);
}

void SonoraMaster::reset()
{
    outputTap.reset();
    equalizer_.reset();
    dynamics_.reset();
    stabilizer_.reset();
    clarity_.reset();
    impact_.reset();
    lowEnd_.reset();
    exciter_.reset();
    imager_.reset();
    maximizer_.reset();
    for (auto& w : was_) w = false;
    for (auto& b : bypass_) std::fill(b.begin(), b.end(), 0.f);
}

void SonoraMaster::startLearn()
{
    if (learn_[0].empty()) return;
    learnState_.store(0, std::memory_order_release);
    learnFill_.store(0, std::memory_order_relaxed);
    learnState_.store(1, std::memory_order_release);
}

void SonoraMaster::cancelLearn() { learnState_.store(0, std::memory_order_release); }

float SonoraMaster::learnProgress() const
{
    const int state = learnState_.load(std::memory_order_acquire);
    if (state == 0 || learn_[0].empty()) return -1.f;
    return state == 2 ? 1.f : std::min(.999f, (float) learnFill_.load(std::memory_order_relaxed) / (float) learn_[0].size());
}

bool SonoraMaster::takeLearned(std::vector<float>& left, std::vector<float>& right, double& rate)
{
    if (learnState_.load(std::memory_order_acquire) != 2) return false;
    left = learn_[0];       // the audio thread leaves a full recording alone
    right = learn_[1];
    rate = rate_;
    learnState_.store(0, std::memory_order_release);
    return true;
}

void SonoraMaster::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    if (parametersChanged.exchange(false, std::memory_order_acquire)) sync();
    const int n = audio.getNumSamples();
    if (n <= 0 || audio.getNumChannels() <= 0) return;
    float* l = audio.getWritePointer(0);
    float* r = audio.getNumChannels() > 1 ? audio.getWritePointer(1) : scratch_.data();
    if (audio.getNumChannels() == 1)
    {
        if ((size_t) n > scratch_.size()) return; // a host block above the prepared size: leave the audio alone
        std::copy(l, l + n, r);
    }
    if (learnState_.load(std::memory_order_acquire) == 1)
    {
        const int size = (int) learn_[0].size();
        int fill = learnFill_.load(std::memory_order_relaxed);
        bool sound = fill > 0;
        for (int i = 0; i < n && ! sound; ++i) sound = std::abs(l[i]) > 1.e-5f || std::abs(r[i]) > 1.e-5f;
        if (sound)
        {
            const int count = std::min(n, size - fill);
            std::copy(l, l + count, learn_[0].begin() + fill);
            std::copy(r, r + count, learn_[1].begin() + fill);
            fill += count;
            learnFill_.store(fill, std::memory_order_relaxed);
            if (fill >= size) learnState_.store(2, std::memory_order_release);
        }
    }
    if (isBypassed())
    {
        // Aligned bypass: the dry signal leaves with the latency the host already compensates.
        const int mask = (int) bypass_[0].size() - 1, delay = std::min(latency_.load(std::memory_order_relaxed), mask);
        for (int i = 0; i < n; ++i)
        {
            bypass_[0][(size_t) bypassPos_] = l[i];
            bypass_[1][(size_t) bypassPos_] = r[i];
            l[i] = bypass_[0][(size_t) ((bypassPos_ - delay) & mask)];
            r[i] = bypass_[1][(size_t) ((bypassPos_ - delay) & mask)];
            bypassPos_ = (bypassPos_ + 1) & mask;
        }
        outputTap.push(l, r, n);
        for (auto& w : was_) w = false;          // modules start clean when the device comes back
        return;
    }
    int latency = 0;
    const auto run = [&](int module, auto& processor) {
        const bool on = on_[module];
        if (on && ! was_[module]) processor.reset();
        was_[module] = on;
        if (! on) return;
        processor.process(l, r, n);
        latency += processor.latency();
    };
    for (const int module : order_)
        switch (module)
        {
            case Eq: run(Eq, equalizer_); break;
            case Dyn: run(Dyn, dynamics_); break;
            case Stab: run(Stab, stabilizer_); break;
            case Clar: run(Clar, clarity_); break;
            case Imp: run(Imp, impact_); break;
            case Lef: run(Lef, lowEnd_); break;
            case Exc: run(Exc, exciter_); break;
            case Img: run(Img, imager_); break;
            default: run(Max, maximizer_); break;
        }
    latency_.store(latency, std::memory_order_relaxed);
    outputTap.push(l, r, n);
}

double SonoraMaster::eqMagnitudeDb(double hz)
{
    auto& p = eqView_.p;
    const int base = first_[Eq] + 1;
    p.mode = (m::Equalizer::Mode) (int) std::lround(getParameter(base));
    p.gainScale = 100 * getParameter(base + 1); // UI copy uses percent, as in sync()
    for (int i = 0; i < m::Equalizer::numBands; ++i)
    {
        const int k = base + 2 + i * 6;
        auto& band = p.bands[i];
        band.enabled = getParameter(k) >= .5f;
        band.shape = (m::Equalizer::Shape) (int) std::lround(getParameter(k + 1));
        band.freq = getParameter(k + 2);
        band.gain = getParameter(k + 3);
        band.q = getParameter(k + 4);
        band.channel = (int) std::lround(getParameter(k + 5));
    }
    return eqView_.magnitudeDb(hz);
}
} // namespace sonora::devices
