#include "control/ProductionVoices.h"

#include "core/Harmony.h"
#include "core/Scales.h"
#include "devices/DeviceFactory.h"

#include <algorithm>

namespace sonora::control
{
namespace
{
using namespace model;
using prodRole = model::production::Role;
using Kind = model::production::SectionKind;

enum class Phrase { Squelch, Acid, GlassHook, Anthem, Stepper, Dotted, Triplets, Crystal, Drone, Air, Shimmer, Gated };

// Native Operator waves and filter type indices. The FM voices use B as A's modulator.
// Parallel voices use B as a second audible oscillator.
enum Wave { Sine = 0, Saw8 = 6, Saw16 = 7, Saw32 = 8, Square6 = 13, Triangle = 19 };
enum Filter { Lowpass = 0, Bandpass = 2 };
struct Sound
{
    Wave carrier, second;
    bool parallel;
    int coarse, fine;
    double secondLevel;
    Filter filter;
    double cutoff, resonance, envelope;
    double attack, decay, sustain, release, spread, gain;
    double delay, reverb, tail;
};

constexpr VoicePreset voices[] = {
    {"fm_squelch", "FM Squelch", prodRole::Lead},
    {"acid_call", "Acid Call", prodRole::Lead},
    {"glass_hook", "Glass Hook", prodRole::Lead},
    {"wide_anthem", "Wide Anthem", prodRole::Lead},
    {"psy_stepper", "Psy Stepper", prodRole::Arpeggio},
    {"dotted_pluck", "Dotted Pluck", prodRole::Arpeggio},
    {"triplet_spiral", "Triplet Spiral", prodRole::Arpeggio},
    {"crystal_up_down", "Crystal Up / Down", prodRole::Arpeggio},
    {"dark_fifth_drone", "Dark Fifth Drone", prodRole::Atmosphere},
    {"air_pad", "Air Pad", prodRole::Atmosphere},
    {"glass_shimmer", "Glass Shimmer", prodRole::Atmosphere},
    {"gated_nebula", "Gated Nebula", prodRole::Atmosphere}
};

struct Recipe { Phrase phrase; Sound sound; };
constexpr Recipe recipes[] = {
    {Phrase::Squelch, {Sine, Sine, false, 3, 63, .49, Bandpass, 1800, .68, 42, 2, 155, .39, 78, 13, .09, .24, .14, 1690}},
    {Phrase::Acid, {Saw32, Square6, true, 1, 4, .22, Lowpass, 570, .72, 68, 1, 154, .49, 65, 7, .08, .18, .12, 1350}},
    {Phrase::GlassHook, {Sine, Triangle, false, 2, 0, .41, Lowpass, 3700, .25, 18, 4, 450, .52, 185, 27, .28, .25, .20, 2470}},
    {Phrase::Anthem, {Saw16, Saw8, true, 1, 14, .50, Lowpass, 2950, .38, 36, 14, 500, .74, 235, 49, .25, .18, .22, 2420}},
    {Phrase::Stepper, {Square6, Sine, false, 2, 35, .22, Bandpass, 1900, .53, 32, 1.4, 103, .21, 48, 18, .33, .19, .12, 1250}},
    {Phrase::Dotted, {Triangle, Saw8, true, 1, 8, .31, Lowpass, 1850, .41, 52, 2, 195, .18, 101, 31, .31, .29, .16, 1890}},
    {Phrase::Triplets, {Sine, Sine, false, 4, 0, .38, Lowpass, 3200, .35, 23, 1.8, 119, .28, 72, 24, .29, .21, .13, 1680}},
    {Phrase::Crystal, {Triangle, Sine, false, 5, 0, .31, Lowpass, 4650, .29, 9, 2, 232, .19, 119, 40, .31, .24, .18, 2720}},
    {Phrase::Drone, {Triangle, Sine, true, 2, 0, .22, Lowpass, 1480, .31, 11, 610, 2100, .79, 1090, 28, .32, .10, .44, 5300}},
    {Phrase::Air, {Saw8, Triangle, true, 1, 6, .52, Lowpass, 1760, .37, 15, 570, 2200, .71, 1600, 57, .23, .10, .43, 4400}},
    {Phrase::Shimmer, {Sine, Sine, false, 3, 4, .18, Lowpass, 5100, .22, 13, 345, 1430, .61, 1340, 54, .25, .14, .53, 5600}},
    {Phrase::Gated, {Saw8, Sine, false, 2, 26, .17, Bandpass, 1600, .53, 24, 44, 340, .50, 190, 46, .30, .23, .40, 3700}}
};
static_assert(std::size(recipes) == std::size(voices));

const Recipe& recipe(const VoicePreset& voice)
{
    for (size_t i = 0; i < std::size(voices); ++i)
        if (voices[i].id == voice.id) return recipes[i];
    return recipes[0];
}

void set(Device& device, const std::string& path, double value)
{
    if (auto plain = device.plain.find(path); plain != device.plain.end()) plain->second = value;
    else
        for (auto& parameter : device.parameters)
            if (parameter.path == path) { parameter.value = value; return; }
}

void add(std::vector<MidiNote>& notes, double start, double gate, int pitch, int velocity)
{
    MidiNote note;
    note.start = start;
    note.duration = gate;
    note.pitch = pitch;
    note.velocity = static_cast<float>(velocity);
    notes.push_back(note);
}

bool breakdown(Kind kind) { return kind == Kind::Break || kind == Kind::Intro || kind == Kind::Outro; }

struct Hit { double beat, gate; int degree, velocity; };

void leadBar(std::vector<MidiNote>& notes, Phrase phrase, Kind kind, int root, int scale, int chord, int bar)
{
    const bool reply = bar % 2 == 1;
    const bool last = bar == 3;
    const double start = bar * 4.0;
    const auto note = [&](const Hit& hit) {
        const int degree = last && hit.beat >= 2.9 ? 0 : chord + production::changeScaleDegree(hit.degree, 1, scale);
        add(notes, start + hit.beat, hit.gate, scaleDegreePitch(root, scale, degree, 4), hit.velocity);
    };
    if (breakdown(kind))
    {
        note({reply ? .75 : .25, reply ? 1.6 : 1.2, phrase == Phrase::Anthem ? 4 : 2, 92});
        if (reply) note({3.0, .72, 0, 84});
        else note({2.5, .65, phrase == Phrase::Squelch ? 1 : 4, 88});
        return;
    }
    switch (phrase)
    {
        case Phrase::Squelch:
        {
            constexpr Hit question[] = {{.25,.12,0,116},{.75,.14,7,94},{1.5,.24,1,107},{2.75,.12,4,98}};
            constexpr Hit answer[] = {{.50,.16,2,107},{1.25,.12,9,105},{1.75,.17,1,89},{3.0,.40,0,112}};
            for (const auto& hit : reply ? answer : question) note(hit);
            break;
        }
        case Phrase::Acid:
        {
            constexpr Hit question[] = {{.25,.18,0,115},{.75,.19,1,84},{1.25,.24,4,106},{2.0,.24,7,96},{2.25,.18,4,95},{3.50,.19,1,109}};
            constexpr Hit answer[] = {{.50,.17,7,114},{1.0,.16,2,92},{1.75,.22,4,102},{2.5,.24,1,89},{2.75,.25,2,85},{3.0,.66,0,107}};
            for (const auto& hit : reply ? answer : question) note(hit);
            break;
        }
        case Phrase::GlassHook:
        {
            constexpr Hit question[] = {{.5,.48,4,104},{1.25,.22,2,91},{2.0,.61,1,100},{3.25,.37,4,101}};
            constexpr Hit answer[] = {{.25,.60,5,104},{1.5,.30,4,90},{2.25,.35,2,94},{3.0,.75,0,106}};
            for (const auto& hit : reply ? answer : question) note(hit);
            break;
        }
        case Phrase::Anthem:
        {
            constexpr Hit question[] = {{.0,1.20,4,106},{1.5,.39,7,109},{2.25,.39,5,96},{3.0,.68,4,102}};
            constexpr Hit answer[] = {{.0,.73,2,106},{1.0,.47,4,94},{1.75,.43,5,102},{3.0,.83,2,108}};
            for (const auto& hit : reply ? answer : question) note(hit);
            break;
        }
        case Phrase::Stepper: case Phrase::Dotted: case Phrase::Triplets: case Phrase::Crystal:
        case Phrase::Drone: case Phrase::Air: case Phrase::Shimmer: case Phrase::Gated: break;
    }
}

void arpBar(std::vector<MidiNote>& notes, Phrase phrase, Kind kind, int root, int scale, int chord, int bar)
{
    const bool open = kind == Kind::Drop || kind == Kind::Climax;
    const double start = bar * 4.0;
    constexpr int upDown[] = {0, 2, 4, 7, 9, 7, 4, 2};
    constexpr int pedal[] = {0, 0, 4, 0, 2, 0, 7, 1};
    constexpr int spiral[] = {0, 4, 7, 2, 9, 4, 2, 5};
    if (phrase == Phrase::Dotted)
    {
        constexpr double onsets[] = {.25, 1.0, 1.75, 2.50, 3.25};
        for (size_t i = 0; i < std::size(onsets); ++i)
            add(notes, start + onsets[i], open ? .23 : .17, scaleDegreePitch(root, scale, chord + production::changeScaleDegree(upDown[(i + static_cast<size_t>(bar)) % 8], 1, scale), 4),
                i % 3 == 0 ? 94 : 76);
        return;
    }
    const int count = phrase == Phrase::Triplets ? 12 : phrase == Phrase::Crystal ? 8 : 16;
    const auto& notesByStep = phrase == Phrase::Triplets ? spiral : phrase == Phrase::Crystal ? upDown : pedal;
    for (int i = 0; i < count; ++i)
    {
        if ((phrase == Phrase::Stepper && (i % 4 == 0 || (bar == 3 && i == 15)))
            || (! open && phrase != Phrase::Crystal && (i % 4 == 2))) continue;
        const double step = 4.0 / count;
        const int degree = chord + production::changeScaleDegree(notesByStep[(i + (bar % 2 == 0 ? 0 : 2)) % 8], 1, scale);
        const int velocity = (i + bar) % 3 == 0 ? 97 : i % 2 == 0 ? 81 : 65;
        add(notes, start + i * step, step * (open ? .61 : .48), scaleDegreePitch(root, scale, degree, 4), velocity);
    }
}

void padBar(std::vector<MidiNote>& notes, Phrase phrase, Kind kind, int root, int scale, int chord, int bar, Voicing& previous)
{
    const double start = bar * 4.0;
    if (phrase == Phrase::Drone)
    {
        if (bar % 2 == 0)
        {
            add(notes, start, 7.82, scaleDegreePitch(root, scale, chord, 3), 71);
            add(notes, start + 1.25, 6.55, scaleDegreePitch(root, scale, chord + production::changeScaleDegree(4, 1, scale), 3), 59);
            add(notes, start + 3.0, 4.70, scaleDegreePitch(root, scale, chord + model::scaleAt(scale).size, 3), 50);
        }
        return;
    }
    const int centre = phrase == Phrase::Shimmer ? 74 : 62;
    const auto tones = chordTones(Chord::degree(chord, ChordQuality::Auto,
        phrase == Phrase::Air ? ChordExtension::Add9 : ChordExtension::Seventh), root, scale);
    VoicingRequest request;
    request.style = VoicingStyle::Open;
    request.voices = phrase == Phrase::Shimmer ? 3 : 4;
    request.centre = centre;
    request.lowLimit = phrase == Phrase::Shimmer ? 59 : 48;
    request.highLimit = phrase == Phrase::Shimmer ? 87 : 77;
    const auto voicing = voice(tones, request, bar == 0 ? nullptr : &previous);
    previous = voicing;
    for (int i = 0; i < voicing.count; ++i)
    {
        const int pitch = production::changeScalePitch(voicing.pitches[static_cast<size_t>(i)], root, scale, root, scale);
        if (phrase == Phrase::Gated)
        {
            add(notes, start + .25, .59, pitch, 76 - i * 4);
            add(notes, start + 1.5, .35, pitch, 69 - i * 4);
            add(notes, start + 2.5, .71, pitch, 74 - i * 4);
        }
        else
        {
            const double stagger = phrase == Phrase::Shimmer ? i * .34 : i * .08;
            const double length = (breakdown(kind) ? 3.86 : 3.62) - stagger;
            add(notes, start + stagger, length, pitch, 77 - i * 5);
        }
    }
}

} // namespace

std::span<const VoicePreset> productionVoices() { return voices; }

const VoicePreset* findProductionVoice(std::string_view id)
{
    const auto it = std::ranges::find(voices, id, &VoicePreset::id);
    return it == std::end(voices) ? nullptr : &*it;
}

const VoicePreset& defaultProductionVoice(prodRole role, production::Family family)
{
    using F = production::Family;
    if (role == prodRole::Lead) return voices[family == F::FullOn ? 0 : family == F::ProgressivePsy ? 2 : 3];
    if (role == prodRole::Arpeggio) return voices[family == F::FullOn ? 4 : family == F::ProgressivePsy ? 5 : 7];
    return voices[family == F::FullOn ? 8 : family == F::ProgressivePsy ? 9 : 10];
}

Device productionInstrument(const VoicePreset& preset, bool withSpace)
{
    const auto& sound = recipe(preset).sound;
    auto synth = devices::nativeDeviceModel("Operator");
    const bool pad = preset.role == prodRole::Atmosphere;
    const auto oscillator = [&](const std::string& op, Wave wave, int coarse, int fine, double gain, double sustain, double decay) {
        set(synth, op + "/WaveForm", wave);
        set(synth, op + "/Tune/Coarse", coarse);
        set(synth, op + "/Tune/Fine", fine);
        set(synth, op + "/Volume", gain);
        set(synth, op + "/VelScale", pad ? 24 : 61);
        if (pad) set(synth, op + "/LfoOn", 0);
        set(synth, op + "/Envelope/AttackTime", sound.attack);
        set(synth, op + "/Envelope/DecayTime", decay);
        set(synth, op + "/Envelope/SustainLevel", sustain);
        set(synth, op + "/Envelope/ReleaseTime", sound.release);
    };
    oscillator("Operator.0", sound.carrier, 1, 0, .88, sound.sustain, sound.decay);
    oscillator("Operator.1", sound.second, sound.coarse, sound.fine, sound.secondLevel,
               sound.parallel ? sound.sustain : sound.sustain * .41, sound.decay * (sound.parallel ? 1.0 : .53));
    if (sound.parallel) set(synth, "Globals/Algorithm", 10);
    set(synth, "Globals/NumVoices", pad ? 7 : preset.role == prodRole::Lead ? 2 : 4);
    set(synth, "Globals/SpreadAmount", sound.spread);
    set(synth, "Globals/Volume", sound.gain);
    set(synth, "Filter/Type", sound.filter);
    set(synth, "Filter/Frequency", sound.cutoff);
    set(synth, "Filter/FrequencyKeyScale", pad ? 19 : 48);
    set(synth, "Filter/Resonance", sound.resonance);
    set(synth, "Filter/EnvelopeAmount", sound.envelope);
    set(synth, "Filter/Envelope/DecayTime", sound.decay * .73);
    if (pad)
    {
        set(synth, "Lfo/LfoOn", 1);
        set(synth, "Lfo/LfoRetrigger", 0);
        set(synth, "Lfo/LfoRate", 36);
        set(synth, "Lfo/LfoAmount", .12);
        set(synth, "Lfo/LfoAmountA", 24);
        set(synth, "Filter/LfoOn", 1);
    }

    auto rack = devices::nativeDeviceModel("InstrumentGroupDevice");
    rack.displayName = std::string(preset.name);
    rack.chainsEdited = true;
    rack.macrosVisible = false;
    rack.chainListVisible = rack.chainDevicesVisible = true;
    Device::Chain chain;
    chain.name = std::string(preset.name);
    chain.devices.push_back(std::move(synth));
    if (withSpace)
    {
        auto delay = devices::nativeDeviceModel("Delay");
        set(delay, "DryWet", sound.delay);
        set(delay, "Feedback", pad ? .33 : .27);
        set(delay, "DelayLine_PingPong", 1);
        set(delay, "DelayLine_Link", 0);
        set(delay, "DelayLine_SyncedSixteenthL", 2); // 3/16
        set(delay, "DelayLine_SyncedSixteenthR", 3); // 1/4
        set(delay, "Filter_Frequency", pad ? 2400 : 2850);
        set(delay, "Filter_Bandwidth", 4.0);
        chain.devices.push_back(std::move(delay));

        auto reverb = devices::nativeDeviceModel("Reverb");
        set(reverb, "MixDirect", sound.reverb);
        set(reverb, "DecayTime", sound.tail);
        set(reverb, "PreDelay", pad ? 34 : 19);
        set(reverb, "BandHighOn", 1);
        set(reverb, "BandFreq", pad ? 1190 : 1430);
        set(reverb, "BandWidth", 3.6);
        chain.devices.push_back(std::move(reverb));
    }
    rack.chains.push_back(std::move(chain));
    return rack;
}

std::vector<MidiNote> productionPhrase(const VoicePreset& voicePreset, Kind kind,
                                      int root, int scale, const std::array<int, 4>& harmony)
{
    std::vector<MidiNote> notes;
    const auto phrase = recipe(voicePreset).phrase;
    Voicing previous;
    for (int bar = 0; bar < 4; ++bar)
    {
        const int degree = harmony[static_cast<size_t>(bar)];
        switch (voicePreset.role)
        {
            case prodRole::Lead: leadBar(notes, phrase, kind, root, scale, degree, bar); break;
            case prodRole::Arpeggio: arpBar(notes, phrase, kind, root, scale, degree, bar); break;
            case prodRole::Atmosphere: padBar(notes, phrase, kind, root, scale, degree, bar, previous); break;
            case prodRole::None: case prodRole::Bass: break;
        }
    }
    return notes;
}

} // namespace sonora::control
