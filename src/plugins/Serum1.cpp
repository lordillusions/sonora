// UI-28k. Serum instrument FXP, load thread only. Layout notes in docs/PRISM.md.
// Keep the original for project recall and apply Prism edits over it, as for Serum 2.
#include "plugins/Serum1.h"
#include "plugins/SerumLibrary.h"
#include "devices/DeviceFactory.h"
#include "devices/native/WavetableSynth.h"
#include "dsp/LadderFilter.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <map>

namespace sonora::plugins
{
namespace
{
using W = devices::WavetableSynth;
using E = devices::WavetableEffects;
using Domain = W::ImportedModulationDomain;
using Bytes = std::span<const uint8_t>;

uint32_t le(const uint8_t* p) { return juce::ByteOrder::littleEndianInt(p); }
uint32_t be(const uint8_t* p) { return juce::ByteOrder::bigEndianInt(p); }

std::vector<uint8_t> expand(Bytes data, size_t limit)
{
    juce::MemoryInputStream stream(data.data(), data.size(), false);
    juce::GZIPDecompressorInputStream zip(stream);
    juce::MemoryOutputStream out;
    out.writeFromInputStream(zip, static_cast<int64_t>(limit + 1));
    if (out.getDataSize() > limit || out.getDataSize() == 0) return {};
    const auto* first = static_cast<const uint8_t*>(out.getData());
    return {first, first + out.getDataSize()};
}

struct Patch
{
    std::vector<uint8_t> state;
    Bytes payload;
    size_t switches = 0;

    bool read(Bytes file)
    {
        if (file.size() < 72 || file.size() > model::NativeContent::maxBytes
            || std::memcmp(file.data(), "CcnK", 4) || std::memcmp(file.data() + 8, "FPCh", 4)
            || std::memcmp(file.data() + 16, "XfsX", 4) || be(file.data() + 12) != 1
            || (be(file.data() + 4) != file.size() && be(file.data() + 4) != file.size() - 8)
            || be(file.data() + 56) != file.size() - 60) return false;
        const auto size = le(file.data() + file.size() - 4);
        if (size < 8 || size > file.size() - 64) return false;
        state = expand(file.subspan(60, size), 256 * 1024);
        if (state.size() < 0x4ae0) return false;
        // JUCE's stream API reports an early end and a checksum error alike.
        uint32_t a = 1, b = 0;
        for (auto byte : state) { a = (a + byte) % 65521; b = (b + a) % 65521; }
        if (be(file.data() + 60 + size - 4) != (b << 16 | a)) return false;
        payload = file.subspan(60 + size, file.size() - 64 - size);
        for (size_t pos : {0x4c48u, 0x4c44u, 0x4b9cu})
            if (pos + 0x48 <= state.size() && std::abs(number(pos + 0x30) - 1) < 1e-6f && number(pos + 0x2c) >= 0 && number(pos + 0x2c) <= 1
                && number(pos) > 0 && number(pos) <= 1) { switches = pos; break; }
        return true;
    }
    float number(size_t offset) const
    {
        return offset <= state.size() - 4 ? std::bit_cast<float>(le(state.data() + offset)) : 0;
    }
    float option(size_t offset, float fallback = 0) const
    {
        const float n = switches ? number(switches + offset) : fallback;
        return n >= 0 && n <= 1 ? n : fallback;
    }
    float operator()(int index) const
    {
        if (index >= 260 && state.size() < 28000) return .5f;
        const float n = number(static_cast<size_t>(index < 228 ? 0x3460 + index * 4 : 0x4ae0 + (index - 228) * 4));
        return std::isfinite(n) ? std::clamp(n, 0.0f, 1.0f) : 0;
    }
    std::string path(int index) const
    {
        const auto* start = reinterpret_cast<const char*>(state.data() + 0x3c08 + index * 512);
        const auto* end = std::find(start, start + 512, '\0');
        if (end == start + 512 || ! juce::CharPointer_UTF8::isValidString(start, static_cast<int>(end - start))) return {};
        auto value = juce::String::fromUTF8(start, static_cast<int>(end - start)).replaceCharacter('\\', '/');
        while (value.startsWithChar('/')) value = value.substring(1);
        if (value.contains("../") || value.containsChar(':')) return {};
        return value.toStdString();
    }

    // Classic files group four LFOs by field. New files store one 480-point record per LFO.
    struct Lfo
    {
        dsp::CurveGraph curve{};
        bool anchor = true, hz = false, dotted = false, triplets = false;
        int mode = W::Global;
    };
    Lfo lfo(int index) const
    {
        Lfo result;
        const size_t i = static_cast<size_t>(index), block = 0x84d8 + i * 0x2d28;
        const bool modern = state.size() >= 0x84d8 + 8 * 0x2d28 && le(state.data() + 0x1ae0) == 0;
        const size_t flags = modern ? block + 0x2d08 : (i < 4 ? 0x1ae0u : 0x6db8u) + 0x14 + i % 4;
        if (flags + 20 >= state.size()) return result;
        const auto flag = [&](size_t n) { return state[flags + n * (modern ? 1 : 4)] == 1; };
        result.anchor = flag(0); result.hz = flag(1); result.dotted = flag(2); result.triplets = flag(3);
        result.mode = ! flag(4) ? W::Global : flag(5) ? W::OneShot : W::Retrigger;
        const size_t start = modern ? block + 8 : (i < 4 ? 0x280u : 0x1b70u) + i % 4 * 520;
        const size_t stride = modern ? 480 * 8 : 4 * 520;
        auto& curve = result.curve;
        curve.count = 0;
        // UI-50d. Both layouts store a real point count. A point at x=1
        // can be the end of a ramp. Closing it in place makes the LFO flat.
        const size_t countOffset = modern ? flags + 8 : (i < 4 ? 0x1ae0u : 0x6db8u) + i % 4;
        const int count = modern ? (int) juce::ByteOrder::littleEndianShort(state.data() + countOffset) : state[countOffset];
        if (count < 1 || count >= dsp::CurveGraph::kMaxPoints) return result;
        for (int n = 0; n < count; ++n)
        {
            const auto readPoint = [&](size_t field) {
                return static_cast<float>(std::bit_cast<double>(juce::ByteOrder::littleEndianInt64(
                    state.data() + start + field * stride + static_cast<size_t>(n) * 8)));
            };
            const float x = readPoint(1), y = readPoint(2), tension = readPoint(0);
            if (! (x >= 0 && x <= 1 && y >= 0 && y <= 1 && tension >= 0 && tension <= 1)
                || (n == 0 ? x > 1e-6f : x < curve.x[n - 1])) return result;
            curve.x[n] = x; curve.y[n] = 1 - y; curve.curve[n] = 2 * tension - 1;
        }
        curve.x[count] = 1;
        curve.y[count] = curve.y[0];
        curve.count = count + 1;
        return result;
    }
};

int filterMode(float value)
{
    int index = 0;
    float best = 1;
    for (const float divisor : {95.f, 89.f, 88.f})
    {
        const float n = value * divisor, error = std::abs(n - std::round(n));
        if (error < best) { best = error; index = static_cast<int>(std::round(n)); }
    }
    if (index < 14) return W::MgLow6 + index;
    if (index < 16) return W::SerumPeak12 + index - 14;
    if (index < 18) return W::SerumNotch12 + index - 16;
    if (index < 39) return W::SerumLH6 + index - 18;
    if (index < 71) return W::SerumCombP + index - 39;
    return W::FilterThrough;
}

int source(int id)
{
    if (id >= 2 && id <= 4) return W::Env1 + id - 2;
    if (id >= 5 && id <= 12) return W::Lfo1 + id - 5;
    if (id >= 24 && id <= 27) return W::Macro1 + id - 24;
    switch (id)
    {
        case 1: return W::ModWheel;
        case 13: return W::Velocity;
        case 14: return W::Keytrack;
        case 15: case 16: return W::Pressure;
        case 17: return W::Lfo9;
        case 18: return W::Lfo10;
        case 20: return W::NoteRandom;
        case 21: return W::NoteRandom2;
        case 22: return W::NoteAlternate;
        case 23: return W::NoteAlternate2;
        case 33: return W::Fixed;
        default: return W::SourceOff;
    }
}
struct Target
{
    int id;
    Domain domain = Domain::Unit;
    int effectParameter = -1;
};
Target target(int id)
{
    if (id >= 1 && id <= 26)
    {
        const int osc = (id - 1) / 13;
        switch ((id - 1) % 13)
        {
            case 0: return {W::Osc1Level + osc, Domain::SquaredLevel};
            case 1: return {W::Osc1Pan + osc, Domain::Pan2};
            case 2: return {W::Osc1Octave + osc, Domain::OctaveSteps};
            case 3: return {W::Osc1Semi + osc};
            case 4: return {W::Osc1Fine + osc, Domain::FineCents200};
            case 6: return {W::Osc1Detune + osc, Domain::DetuneCurve};
            case 7: return {W::Osc1Blend + osc};
            case 8: return {W::Osc1Warp1 + osc};
            case 9: return {W::Osc1Pitch + osc, Domain::CoarsePitch128};
            case 10: return {W::Osc1Position + osc};
        }
    }
    if (id >= 61 && id <= 64) return {W::Lfo1Rate + id - 61};
    if (id >= 260 && id <= 263) return {W::Lfo5Rate + id - 260};
    if (id >= 218 && id <= 221) return {W::Macro1Value + id - 218};
    for (int e = 0; e < 3; ++e)
    {
        const int stage = id - (e == 0 ? 35 : 46 + e * 5);
        if (stage >= 0 && stage < 5 && stage != 1)
            return {W::Env1Attack + e * 4 + (stage ? stage - 1 : 0), stage == 3 ? Domain::Unit : Domain::EnvelopeTime};
    }
    switch (id)
    {
        case 27: return {W::NoiseAmplitude, Domain::SquaredLevel};
        case 30: return {W::NoisePanDest, Domain::Pan2};
        case 33: return {W::SubAmplitude, Domain::SquaredLevel};
        case 34: return {W::SubPanDest, Domain::Pan2};
        case 45: return {W::Filter1Cutoff, Domain::FilterFrequency};
        case 46: return {W::Filter1Resonance};
        case 47: return {W::Filter1Drive};
        case 48: return {W::Filter1Var};
        case 49: return {W::Filter1Mix};
        case 80: return {W::MasterTuning, Domain::CoarsePitch128};
        case 81: case 96: case 97: case 98: case 100: case 101:
        case 124: case 132: case 141: case 143: case 144: case 145:
            return {W::FxParameter, Domain::Unit, id};
        case 172: case 173: return {W::Osc1Width + id - 172};
        case 222: return {W::VoiceAmp};
        default: return {W::DestOff};
    }
}

template<class Visitor>
void routes(const Patch& patch, Visitor visit)
{
    for (int slot = 0; slot < 32; ++slot)
    {
        const size_t offset = static_cast<size_t>(slot < 16 ? slot * 40 : 0x50e0 + (slot - 16) * 40);
        if (offset + 40 > patch.state.size()) break;
        const auto* row = patch.state.data() + offset;
        if (row[33] != 0x80 || row[34] != slot || row[35] != 0xff || ! row[20]) continue;
        const auto amount = patch.number(offset + 4), output = patch.number(offset + 8);
        if (! (std::abs(amount) <= 1 && output >= 0 && output <= 1)) continue;
        visit(slot, source(row[20]), source(row[22]), target(juce::ByteOrder::littleEndianShort(row + 26)),
              amount, output, row[12] == 1);
    }
}

void controls(const Patch& p, SerumPatchResult& result)
{
    const auto set = [&](int id, double value) { result.device.parameters[static_cast<size_t>(id)].value = value; };
    const auto step = [&](int id, float steps) { return static_cast<int>(std::round(p(id) * steps)); };
    const auto level = [&](int id) { return W::observedLevel(p(id)); };
    set(W::Volume, 20 * std::log10(std::max(.001, level(0) * std::sqrt(2.0))));
    set(W::BendUp, step(166, 48) - 24); set(W::BendDown, 24 - step(167, 48));
    set(W::PolyphonyParam, 1 + std::round(31 * p.option(0x2c, 7.f / 31)));
    set(W::voiceModeParam(W::MonoOn), p.option(0x10)); set(W::voiceModeParam(W::LegatoOn), p.option(0x14));
    set(W::voiceModeParam(W::PortaAlways), p.option(0x18)); set(W::voiceModeParam(W::PortaScaled), p.option(0x1c));
    set(W::voiceModeParam(W::PortaTime), 8 * level(65) * level(65));
    set(W::voiceModeParam(W::PortaCurve), 200 * p(66) - 100);
    set(W::SourceRoutingOn, 1);
    for (int i = 0; i < 4; ++i)
        set(W::sourceRoutingParam(i < 2 ? i : i + 1, W::SourceDestination), p(40 + i) >= .5f ? W::RouteToFilters : W::RouteToMain);
    for (int i = 0; i < 2; ++i)
    {
        const auto osc = [&](W::OscParam param, double v) { set(W::oscParam(i, param), v); };
        const int n = 13 * i;
        osc(W::On, p(212 + i)); osc(W::Table, W::Custom);
        osc(W::Level, level(n + 1)); osc(W::OscPan, 2 * p(n + 2) - 1);
        osc(W::Octave, step(n + 3, 8) - 4); osc(W::Semi, step(n + 4, 24) - 12);
        osc(W::Fine, 200 * p(n + 5) - 100); osc(W::Unison, 1 + step(n + 6, 15));
        osc(W::Detune, 200 * std::pow(p(n + 7), 2.5f)); osc(W::Blend, p(n + 8)); osc(W::Width, 2 * p(172 + i) - 1);
        set(W::coarseParam(i), 128 * p(n + 10) - 64);
        osc(W::Position, p(n + 11)); osc(W::Random, p(n + 12)); osc(W::Phase, p(n + 13));
        const int warp = step(168 + i, 23);
        int mode = W::WarpOff;
        float amount = p(n + 9);
        if (warp >= 1 && warp <= 3) mode = W::Sync;
        if (warp >= 4 && warp <= 6) { mode = W::Bend; if (warp == 5) amount = -amount; if (warp == 6) amount = 2 * amount - 1; }
        if (warp == 7) mode = W::Pulse;
        if (warp == 12) mode = W::Mirror;
        if (warp == 18) mode = W::FmOsc1;
        if (warp == 19) mode = W::RmOsc1;
        if (warp == 20) mode = W::AmOsc1;
        if (warp == 22) mode = W::FmSub;
        if (warp && ! mode && p(212 + i) >= .5f) result.warnings.push_back("Unsupported Serum 1 warp " + std::to_string(warp));
        osc(W::Warp1Mode, mode); osc(W::Warp1Amount, amount);
    }
    set(W::NoiseOn, p(214)); set(W::NoiseLevel, level(27)); set(W::NoisePan, 2 * p(30) - 1);
    set(W::NoisePitch, (p(28) - .5f) * (p(28) < .5f ? 384 : 96)); set(W::NoiseFine, 200 * p(29) - 100);
    set(W::NoiseRandom, p(31)); set(W::NoisePhase, p(32)); set(W::NoiseKeytrack, p.option(0x28));
    constexpr int shapes[]{0, 0, 1, 2, 3, 3};
    set(W::SubOn, p(215)); set(W::SubWave, shapes[step(170, 5)]); set(W::SubOctave, step(171, 8) - 4);
    set(W::SubLevel, level(33)); set(W::SubPan, 2 * p(34) - 1);
    for (int e = 0; e < 3; ++e)
    {
        const int first = e == 0 ? 35 : 46 + 5 * e;
        for (int k = 0; k < 5; ++k)
            set(W::envParam(e, static_cast<W::EnvParam>(W::Attack + k)), k == 3 ? p(first + k) : W::observedEnvelopeSeconds(p(first + k)));
        for (int k = 0; k < 3; ++k)
            set(W::envParam(e, static_cast<W::EnvParam>(W::AttackCurve + k)), 2 * p(71 + e * 3 + k) - 1);
    }
    const int filter = filterMode(p(44));
    if (filter == W::FilterThrough && p(216) >= .5f) result.warnings.push_back("Unsupported Serum 1 filter bypassed");
    set(W::filterParam(0, W::FilterOn), p(216)); set(W::filterParam(0, W::FilterMode), filter);
    set(W::filterParam(0, W::Cutoff), std::clamp(W::observedFilterHertz(p(45)), 20.f, 20000.f));
    set(W::filterParam(0, W::Resonance), p(46)); set(W::filterParam(0, W::Drive), std::min(24.f, 20 * std::log10(dsp::ladderDriveGain(p(47)))));
    set(W::filterParam(0, W::FilterMorph), p(48)); set(W::filterParam(0, W::FilterMix), p(49));
    set(W::filterParam(0, W::FilterKeytrack), p.option(0x34));
    for (int l = 0; l < 8; ++l)
    {
        const auto lfo = p.lfo(l);
        const float rate = W::observedLfoHertz(p(l < 4 ? 61 + l : 256 + l));
        set(W::lfoParam(l, W::Rate), std::max(.01f, rate));
        set(W::lfoParam(l, W::Division), dsp::LfoTempoDivisions::fromStoredRate(rate, lfo.dotted, lfo.triplets));
        set(W::lfoParam(l, W::SyncOn), ! lfo.hz); set(W::lfoAnchorParam(l), lfo.anchor);
        set(W::lfoParam(l, W::Bipolar), 0); set(W::lfoParam(l, W::Mode), lfo.mode);
        set(W::lfoParam(l, W::Shape), lfo.curve.count >= 2 ? W::CustomLfoShape : 2);
    }
    for (int i = 0; i < 2; ++i)
    {
        set(W::lfoTypeParam(8 + i), i == 0 ? W::LfoLorenz : W::LfoRossler);
        set(W::lfoParam(8 + i, W::Bipolar), 0);
        set(W::lfoParam(8 + i, W::Rate), W::observedLfoHertz(p(69 + i)));
        set(W::lfoParam(8 + i, W::SyncOn), p(67 + i));
        set(W::lfoParam(8 + i, W::Mode), p.option(0x40 + 4 * static_cast<size_t>(i)) >= .5f ? W::Global : W::Retrigger);
    }
    for (int m = 0; m < 4; ++m) set(W::macroParam(m), p(218 + m));
    int skipped = 0;
    routes(p, [&](int slot, int src, int aux, Target dest, float amount, float output, bool bipolar) {
        if (! src || ! dest.id) { ++skipped; return; }
        set(W::modParam(slot, W::ModSource), src); set(W::modParam(slot, W::AuxSource), aux);
        set(W::modParam(slot, W::ModDestination), dest.id); set(W::modParam(slot, W::ModAmount), amount);
        set(W::modParam(slot, W::ModBipolar), bipolar); set(W::outParam(slot), output);
    });
    if (skipped) result.warnings.push_back(std::to_string(skipped) + " unsupported Serum 1 modulation routes retained in source only");
}

void effects(const Patch& p, W& synth, std::vector<std::string>& warnings)
{
    E::Configuration config;
    config.mixLaw = E::MixLaw::Shaped;
    auto& chain = config.buses[0];
    for (int i = 0; i < 10; ++i)
    {
        if (p(154 + i) < .5f) continue;
        E::Module module;
        module.type = static_cast<E::Type>(i);
        module.id = static_cast<unsigned>(i + 1);
        const auto descriptors = E::parameterDescriptors(module.type);
        const auto put = [&](size_t index, float value) {
            if (index < descriptors.size())
                module.values[index] = std::clamp(value, descriptors[index].minimum, descriptors[index].maximum);
        };
        for (const auto& descriptor : descriptors) module.values.push_back(descriptor.initial);
        const auto hz = [&](int id) { return W::observedFilterHertz(p(id)); };
        switch (module.type)
        {
            case E::Type::Distortion:
                put(0, p(96)); put(9, 1); put(10, std::round(15 * p(99))); put(11, 100 * p(97));
                put(12, std::round(2 * p(102))); put(13, p(100)); put(14, .1f + 7.4f * p(101) * p(101)); put(15, 100 * p(98)); break;
            case E::Type::Flanger:
                put(0, p(103)); put(2, 20 * std::pow(p(105), 4.f)); put(3, 10 * p(106)); put(5, p(107)); put(6, p(108)); break;
            case E::Type::Phaser:
                put(0, p(109)); put(2, 20 * std::pow(p(111), 4.f)); put(3, hz(113)); put(4, 4 * p(112));
                put(5, p(114)); put(7, p(115)); break;
            case E::Type::Chorus:
                put(0, p(116)); put(2, 10 * std::pow(p(118), 4.f)); put(3, 12 * p(121)); put(4, 40 * p(119)); put(5, p(122)); break;
            case E::Type::Delay:
                put(0, p(124)); put(2, std::pow(p(129), 5.f)); put(3, std::pow(p(130), 5.f)); put(4, p(132)); put(8, std::round(p(127)));
                put(9, std::exp2(8 * p(129) - 5)); put(10, std::exp2(8 * p(130) - 5));
                put(12, 1); put(13, std::round(2 * p(131))); put(14, hz(125)); put(15, 9 * p(126));
                put(16, .5f + p(133)); put(17, .5f + p(134)); put(18, std::round(p(128))); break;
            case E::Type::Compressor:
                // The threshold knob travels down from 0 dB. At .142 the
                // hosted control reads -4 dB.
                put(2, std::max(-113.5f, 60 * std::log10(std::max(.00001f, 1 - p(135)))));
                put(3, 1 / std::max(.01f, 1 - p(136)));
                put(4, p(137) * p(137)); put(5, p(138) * p(138));
                put(7, 20 * std::log10(1 + 30 * p(139) * p(139)));
                put(8, std::round(p(140))); break;
            case E::Type::Reverb:
                put(0, p(81)); put(9, p.state[0x3b04] == 1 ? 1.f : 2.f);
                for (int j = 0; j < 6; ++j) put(static_cast<size_t>(10 + j), p(82 + j));
                break;
            case E::Type::Eq:
                for (int j = 0; j < 2; ++j)
                {
                    const size_t band = static_cast<size_t>(2 + 4 * j);
                    put(band, std::round(p(94 + j) * 2)); put(band + 1, hz(88 + j));
                    put(band + 2, 48 * p(92 + j) - 24); put(band + 3, .1f * std::exp2(7 * p(90 + j)));
                }
                break;
            case E::Type::Filter:
            {
                // FX filters have their own type. In particular an infrasonic
                // high-pass must never silently become a low-pass at 20 Hz.
                const int mode = filterMode(p(142));
                put(0, p(141)); put(3, hz(143)); put(4, p(144)); put(5, 24 * p(145));
                if (mode >= W::MgLow6 && mode <= W::MgLow24)
                    put(2, static_cast<float>(4 + mode - W::MgLow6));
                else if (W::isMeasuredSvfFilter(mode))
                {
                    put(2, mode < W::SerumHigh6 ? 0.f : mode < W::SerumBand12 ? 1.f : mode < W::SerumNotch12 ? 2.f : 3.f);
                    const bool steep = mode == W::SerumLow24 || mode == W::SerumHigh24
                        || mode == W::SerumBand24 || mode == W::SerumNotch24;
                    put(6, steep ? 1.f : 0.f);
                }
                else
                {
                    module.enabled = false;
                    warnings.push_back("Unsupported Serum 1 FX filter bypassed");
                }
                break;
            }
            case E::Type::HyperDimension:
                put(0, p(147)); put(9, 1); put(10, std::round(7 * p(150)));
                put(11, p(148)); put(12, p(149)); put(13, p(152)); put(14, p(153)); break;
            case E::Type::FrequencyShift: case E::Type::Convolution: case E::Type::Utility:
            case E::Type::Unknown: case E::Type::Split3: continue;
        }
        chain.push_back(std::move(module));
    }
    if (chain.empty()) return;
    const auto order = [&](const E::Module& module) { return le(p.state.data() + 0x3be0 + 4 * (module.id - 1)); };
    std::stable_sort(chain.begin(), chain.end(), [&](const auto& a, const auto& b) { return order(a) < order(b); });
    std::string error;
    if (! synth.setEffectsConfiguration(config, error)) warnings.push_back("Serum 1 effects: " + error);
}
} // namespace

SerumPatchResult importSerum1(Bytes bytes, const std::string& directory)
{
    SerumPatchResult result;
    Patch p;
    if (! p.read(bytes)) { result.error = "Invalid or unsupported Serum 1 instrument FXP"; return result; }
    auto content = std::make_shared<model::NativeContent>();
    content->format = "serum1-fxp";
    content->sourceDirectory = directory;
    content->data.assign(bytes.begin(), bytes.end());
    static const auto initial = devices::nativeDeviceModel("SonoraWavetable");
    result.device = initial;
    result.device.nativeContent = std::move(content);
    result.device.nativeContentEdited = true;
    const auto* name = reinterpret_cast<const char*>(bytes.data() + 28);
    const int length = static_cast<int>(std::find(name, name + 28, '\0') - name);
    if (length > 0 && juce::CharPointer_UTF8::isValidString(name, length))
        result.device.displayName = juce::String::fromUTF8(name, length).toStdString();
    controls(p, result);
    result.warnings.push_back("Serum 1 import approximates warps, voicing, curves and effects. Custom tuning and remaps are not applied.");
    return result;
}

void prepareSerum1(W& synth, const model::NativeContent& content, std::vector<std::string>& warnings)
{
    Patch p;
    if (! p.read(content.data)) { warnings.push_back("Invalid Serum 1 preset"); return; }
    synth.setImportedEnvelopeProfile(true); synth.setImportedLfoProfile(true);
    synth.setImportedVoiceProfile(true); synth.setImportedSubProfile(true); synth.setImportedNoiseProfile(true);
    synth.setImportedMasterLevel(W::observedLevel(p(0))); synth.setImportedModWheel(100 * p(217));
    synth.setImportedVoiceAmp(p(222)); synth.setImportedFilterCutoffPosition(0, p(45));
    synth.setVoiceRateFactor(p.option(0x20, .5f) < .25f ? 1 : 2);
    for (int l = 0; l < 8; ++l)
    {
        const auto lfo = p.lfo(l);
        synth.setImportedLfoSyncDivisions(l, lfo.dotted, lfo.triplets);
        if (lfo.curve.count >= 2) synth.setLfoCurve(l, lfo.curve);
    }
    // Multiple routes to one effect knob sum before the nonlinear conversion.
    std::map<int, int> targets;
    routes(p, [&](int slot, int src, int, Target dest, float, float, bool) {
        if (! src || ! dest.id) return;
        synth.setImportedModulationDomain(dest.id, dest.domain);
        const int id = dest.effectParameter;
        if (id < 0) return;
        if (! targets.contains(id))
        {
            const unsigned module = id == 81 ? 7u : id <= 101 ? 1u : id <= 132 ? 5u : 9u;
            W::FxModulationCurve curve;
            curve.parameter = id == 97 ? 11 : id == 98 ? 15 : id == 100 ? 13 : id == 101 ? 14
                : id == 143 ? 3 : id == 144 || id == 132 ? 4 : id == 145 ? 5 : 0;
            for (int step = 0; step <= 256; ++step)
            {
                const float position = static_cast<float>(step) / 256;
                curve.values.push_back(id == 97 || id == 98 ? 100 * position
                    : id == 101 ? .1f + 7.4f * position * position : id == 145 ? 24 * position : id == 143
                    ? std::clamp(W::observedFilterHertz(position), 20.f, 20000.f) : position);
            }
            targets[id] = synth.addImportedFxTarget(module, p(id), {curve});
        }
        synth.setImportedFxSlot(slot, targets.at(id));
    });
    // The second stream contains A and B float PCM in sequence, optionally followed by tuning data.
    const size_t a = le(p.state.data() + 0x4968), b = le(p.state.data() + 0x496c);
    using Table = devices::WavetableData;
    constexpr size_t limit = Table::maxFrames * Table::nativeFrameLength * sizeof(float);
    std::vector<uint8_t> pcm;
    if (a <= limit && b <= limit && a + b > 0 && ! p.payload.empty()) pcm = expand(p.payload, 2 * limit + 4 * 1024 * 1024);
    for (int i = 0; i < 2; ++i)
    {
        synth.setImportedDetuneScale(i, 24 * p.option(i == 0 ? 0x38 : 0x3c, 1.f / 24));
        const auto path = p.path(i);
        const size_t offset = i == 0 ? 0 : a, length = i == 0 ? a : b;
        devices::WavetableLoadResult table;
        if (length > 0 && length <= limit && length % 8192 == 0 && offset <= pcm.size() && length <= pcm.size() - offset)
        {
            std::vector<float> samples(length / 4);
            for (size_t k = 0; k < samples.size(); ++k) samples[k] = std::bit_cast<float>(le(pcm.data() + offset + k * 4));
            const auto name = path.empty() ? "Embedded" : juce::String(path).fromLastOccurrenceOf("/", false, false).upToLastOccurrenceOf(".", false, true).toStdString();
            table = Table::fromSamples(samples, 1, 2048, 44100, name, Table::PlaybackProfile::Octave16Approx,
                                       {devices::WavetableFrameLayout::Steps, serumTableGain, false});
        }
        if (! table && ! path.empty())
        {
            const auto file = serumAsset(content.sourceDirectory, path, "Tables");
            if (file.existsAsFile()) table = serumOscillatorTable(file);
        }
        if (! table && (length || ! path.empty())) warnings.push_back("Unavailable Serum 1 wavetable: " + path);
        synth.setCustomTable(i, table ? table.data : W::defaultShapesTable());
    }
    auto noise = p.path(2);
    if (noise.empty()) noise = "Organics/AC hum1.wav";
    const auto file = serumAsset(content.sourceDirectory, noise, "Noises");
    if (file.existsAsFile())
    {
        const auto sample = devices::OscillatorSample::fromFile(file);
        if (sample) synth.setNoiseSample(sample.data);
        else warnings.push_back(sample.error);
    }
    else if (p(214) >= .5f)
    {
        synth.setNoiseSampleExpected(true);
        warnings.push_back("Serum 1 noise not found: " + noise);
    }
    effects(p, synth, warnings);
}
} // namespace sonora::plugins
