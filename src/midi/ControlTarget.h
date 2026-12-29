#pragma once
// What a MIDI message can control and how its value is interpreted. No JUCE dependency, so the
// router and the persistence code are unit-testable (ROADMAP MIDI-2..4).

#include <string>

namespace sonora::midi
{

// DJ-3. Stored as ControlTarget::index. Keep the wire values stable across releases.
enum class DjControl
{
    Trim = 0, Low, Mid, High, Filter, Echo, Reverb, Flanger, Crossfade,
    Play = 32, Cue, Auto, Mix, Roll, Stop
};

struct ControlTarget
{
    enum class Kind
    {
        TrackVolume,
        TrackPan,
        TrackSend,
        TrackActivator, // button: on/off
        TrackSolo,      // button
        TrackArm,       // button
        DeviceParameter,
        DeviceOn, // button: device enabled
        TransportPlay,
        TransportStop,
        TransportToggle,
        Tempo,
        SessionClip,
        Dj,
        // Actions for a remote control surface (saved by name; keep new ones at the end)
        TransportRecord, // button: the Arrangement record button
        SessionRecord,   // button: Session recording into the selected scene
        SceneLaunch,     // button: index = scene
        SceneRecord,     // button: index = scene; records the armed tracks into it, or stops
        StopAllClips,    // button
        NewClipRecord,   // button: records a new clip into the first scene free on every armed track, or stops
        SlotLaunch,      // button: track + index = scene, by position: the clip there, else record (armed) or stop
    };
    Kind kind = Kind::TrackVolume;
    int track = 0;  // ControlBank index (tracks..., returns..., main)
    int device = 0; // index in the track's top-level device chain
    int index = 0;  // send index
    std::string param; // DeviceParameter: ParameterInfo::id (the .als parameter path)
    int clipUid = -1; // SessionClip: runtime identity, never resolve a replacement in the same slot
    int trackId = -1; // saved track ID; index is the saved Session slot when rebinding a sidecar
    int boundTrackId = -1, boundReturnId = -1; // runtime-only identities across structure edits/history
    bool trackBound = false, returnBound = false;

    bool operator==(const ControlTarget& other) const
    {
        if (kind != other.kind) return false;
        if (kind == Kind::SessionClip && clipUid >= 0 && other.clipUid >= 0) return clipUid == other.clipUid;
        return track == other.track && device == other.device && index == other.index && param == other.param
               && clipUid == other.clipUid && trackId == other.trackId;
    }
    bool isButton() const
    {
        if (kind == Kind::Dj) return index >= static_cast<int>(DjControl::Play);
        return kind != Kind::TrackVolume && kind != Kind::TrackPan && kind != Kind::TrackSend
               && kind != Kind::DeviceParameter && kind != Kind::Tempo;
    }
};

// How an encoder reports its value (Live's "ControllerMapMode").
enum class MapMode
{
    Absolute = 0,
    Relative2sComplement,
    RelativeBinaryOffset,
    RelativeSignedBit,
};

// Maps the numeric ControllerMapMode stored in .als files. Live's list (absolute, absolute
// 14 bit, signed bit, smooth signed bit, binary offset, smooth binary offset, two's complement,
// smooth two's complement) is recalled from the Live API documentation; the "smooth" variants
// only change the response curve. TODO(ALS-13): verify with a set that uses relative encoders.
inline MapMode mapModeFromLive(int v)
{
    switch (v)
    {
        case 2: case 3: return MapMode::RelativeSignedBit;
        case 4: case 5: return MapMode::RelativeBinaryOffset;
        case 6: case 7: return MapMode::Relative2sComplement;
        default: return MapMode::Absolute;
    }
}

// Signed tick count of a relative encoder CC value (0..127).
inline int decodeRelative(MapMode mode, int cc)
{
    switch (mode)
    {
        case MapMode::Relative2sComplement: return cc < 64 ? cc : cc - 128;
        case MapMode::RelativeBinaryOffset: return cc - 64;
        case MapMode::RelativeSignedBit: return (cc & 0x40) != 0 ? -(cc & 0x3f) : (cc & 0x3f);
        case MapMode::Absolute: break;
    }
    return 0;
}

// MIDI-11: endless encoders (Arturia MiniLab 3 and most current controllers) send relative steps, not positions. Read as
// absolute, a two's-complement knob jumps between the ends (1 = +1 click, 127 = -1 click). The reference asks the user to
// pick the mode in its mapping browser; Sonora learns it from the stream, as the knob turns: an absolute control only sends
// when its value changes, so three identical values in a row (other than a knob resting at its end) are relative clicks.
// The direction values then tell the encoding: 1..15 with 113..127 is two's complement, 1..15 with 65..79 signed bit,
// 49..63 with 65..79 binary offset. Until both directions were seen the guess is the encoding that reads the values seen
// as small steps (65..79 alone: binary offset, the common default).
class EncoderDetector
{
public:
    // Feeds one CC value; returns the mode the mapping should use now (Absolute until the stream looks relative).
    MapMode observe(int raw)
    {
        if (raw == last_) ++run_;
        else { before_ = last_; last_ = raw; run_ = 1; }
        const bool atEnd = raw == 0 || (raw == 127 && (before_ == 126 || before_ == 125)) || raw == 64;
        if (! relative_ && run_ >= 3 && ! atEnd) relative_ = true;
        if (! relative_) return MapMode::Absolute;
        const auto in = [raw](int lo, int hi) { return raw >= lo && raw <= hi; };
        if (in(1, 15)) small_ = true;
        if (in(113, 127)) high_ = true;
        if (in(65, 79)) aboveMid_ = true;
        if (in(49, 63)) belowMid_ = true;
        if (small_ && high_) return MapMode::Relative2sComplement;
        if (small_ && aboveMid_) return MapMode::RelativeSignedBit;
        if (aboveMid_ || belowMid_) return MapMode::RelativeBinaryOffset;
        return MapMode::Relative2sComplement;
    }
    bool relative() const { return relative_; }

private:
    int last_ = -1, before_ = -1, run_ = 0;
    bool relative_ = false, small_ = false, high_ = false, aboveMid_ = false, belowMid_ = false;
};

struct Mapping
{
    int channel = 1; // 1..16
    bool isNote = false; // MIDI note press (and release for clips), instead of a CC
    int number = 0;  // CC or note number, 0..127
    MapMode mode = MapMode::Absolute;
    ControlTarget target;
    int keyCode = 0; // > 0: computer key, instead of a MIDI source; only letters/digits for clip launching

    bool sameSource(const Mapping& other) const
    {
        if ((target.kind == ControlTarget::Kind::Dj) != (other.target.kind == ControlTarget::Kind::Dj)) return false;
        return keyCode > 0 || other.keyCode > 0 ? keyCode > 0 && keyCode == other.keyCode
                                              : channel == other.channel && isNote == other.isNote && number == other.number;
    }

    bool operator==(const Mapping&) const = default;
};

// MIDI channel 16 is the remote control surface (a phone app). Its mappings live in the global
// Mappings.json, so they apply to every set, and go by track position instead of following one set's tracks.
inline bool isSurfaceMapping(const Mapping& m)
{
    return m.channel == 16 && m.keyCode == 0 && m.target.kind != ControlTarget::Kind::Dj
           && m.target.kind != ControlTarget::Kind::SessionClip;
}

// A control moved: either an absolute 0..1 value or a relative step in "ticks" (±1 == one
// encoder click), or a button press (value 1).
struct ControlChange
{
    float value = 0.0f;
    bool relative = false;
    int ticks = 0;
    bool trigger = false; // note-on: buttons toggle instead of following `value`
    bool released = false; // SessionClip: note-off or computer-key release (legacy buttons ignore it)
};

inline int normaliseLaunchKey(int code)
{
    if (code >= 'a' && code <= 'z') code -= 'a' - 'A';
    return (code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9') ? code : 0;
}

} // namespace sonora::midi
