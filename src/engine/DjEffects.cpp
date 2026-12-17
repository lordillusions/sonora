#include "DjMixer.h"
#include <numbers>

namespace sonora::engine
{
using Control = midi::DjControl;

float DjMixer::value(const State& state, int d, Control id)
{
    if (d < 0 || d > 1) return 0;
    const auto& deck = state.decks[d];
    switch (id)
    {
        case Control::Trim: return deck.gain / 1.25f;
        case Control::Low: return .5f + .5f * deck.low;
        case Control::Mid: return .5f + .5f * deck.mid;
        case Control::High: return .5f + .5f * deck.high;
        case Control::Filter: return .5f + .5f * deck.filter;
        case Control::Echo: return deck.echo;
        case Control::Reverb: return deck.reverb;
        case Control::Flanger: return deck.flanger;
        case Control::Crossfade: return static_cast<float>(state.crossfade);
        case Control::Roll: return deck.roll;
        case Control::Play: return deck.playing;
        case Control::Auto: return state.automatic;
        case Control::Mix: return state.fading || state.mixQueued;
        case Control::Cue: case Control::Stop: return 0;
    }
    return 0;
}

void DjMixer::control(int d, Control id, const midi::ControlChange& change)
{
    if (d < 0 || d > 1 || change.released || ! std::isfinite(change.value)) return;
    const juce::ScopedLock guard(lock_);
    auto& deck = state_.decks[d];
    const float v = std::clamp(change.relative ? value(state_, d, id) + static_cast<float>(change.ticks) / 127.f : change.value, 0.f, 1.f);
    const float bipolar = std::abs(v - .5f) < .004f ? 0 : 2 * v - 1;
    if (id >= Control::Play && ! change.trigger && v < .5f) return;
    switch (id)
    {
        case Control::Trim: trim(d, v * 1.25f); break;
        case Control::Low: deck.low = bipolar; break;
        case Control::Mid: deck.mid = bipolar; break;
        case Control::High: deck.high = bipolar; break;
        case Control::Filter: deck.filter = bipolar; break;
        case Control::Echo: deck.echo = v; break;
        case Control::Reverb: deck.reverb = v; break;
        case Control::Flanger: deck.flanger = v; break;
        case Control::Crossfade: crossfade(v); break;
        case Control::Roll: deck.roll = ! deck.roll; break;
        case Control::Play: play(d); break;
        case Control::Cue: cue(d); break;
        case Control::Stop: stop(); break;
        case Control::Auto:
            automatic(! state_.automatic);
            if (state_.automatic && ! state_.decks[0].playing && ! state_.decks[1].playing)
            {
                if (audio_[state_.lead]) play(state_.lead);
                else if (audio_[1 - state_.lead]) play(1 - state_.lead);
                else state_.startPending = true;
            }
            break;
        case Control::Mix: mixNow(); break;
    }
}

namespace
{
constexpr int capacity = 1 << 18;
constexpr int mask = capacity - 1;
}

DjMixer::Effects::Effects()
{
    for (auto& c : channels)
        for (auto* buffer : {&c.delay, &c.feedback, &c.room, &c.loop}) buffer->resize(capacity);
}

void DjMixer::Effects::reset()
{
    head = valid = 0;
    rollStart = -1;
    smooth = {};
    for (auto& c : channels) c.bass = c.treble = c.filter = c.damp = 0;
}

void DjMixer::Effects::process(float* x, const Deck& deck, double rate, double bpm, Bands bands)
{
    const auto glide = [step = static_cast<float>(std::min(1., 260. / rate))](float& current, float target)
    {
        current = std::abs(current - target) < .00001f ? target : current + step * (target - current);
    };
    if (valid == 0) smooth = deck;
    glide(smooth.low, deck.low);
    glide(smooth.mid, deck.mid);
    glide(smooth.high, deck.high);
    glide(smooth.filter, deck.filter);
    glide(smooth.echo, deck.echo);
    glide(smooth.reverb, deck.reverb);
    glide(smooth.flanger, deck.flanger);
    const double beat = 60. / (bpm > 0 ? bpm : 120.);
    const int halfBeat = std::clamp(static_cast<int>(.5 * beat * rate + .5), 1, mask);
    if (! deck.roll) rollStart = -1;
    if (deck.roll && rollStart < 0 && valid >= halfBeat)
    {
        rollFrames = halfBeat;
        rollStart = (head - halfBeat) & mask;
        rollOffset = 0;
    }
    const auto pole = [rate](float hz) { return static_cast<float>(1. - std::exp(-6.2831853 * hz / rate)); };
    const float low = pole(160), high = pole(2600);
    const float f = smooth.filter;
    const float cutoff = f < 0 ? pole(18000.f * std::exp(5.6f * f)) : pole(25.f * std::exp(5.6f * f));
    phase += 1. / (beat * 8 * rate);
    if (phase >= 1.) phase -= 1.;
    const double flange = smooth.flanger > 0 ? rate * (.003 + .0026 * std::sin(2 * std::numbers::pi * phase)) : 1;
    for (int ch = 0; ch < 2; ++ch)
    {
        auto& c = channels[ch];
        auto read = [&](const std::vector<float>& line, int delay)
        {
            return delay > valid ? 0.f : line[static_cast<size_t>((head - delay) & mask)];
        };
        const auto index = static_cast<size_t>(head);
        // Freeze the roll region while the source keeps running under it.
        if (rollStart >= 0) x[ch] = c.loop[static_cast<size_t>((rollStart + rollOffset) & mask)];
        else c.loop[index] = x[ch];
        float v = x[ch];
        c.bass += low * (v - c.bass);
        c.treble += high * (v - c.treble);
        v += c.bass * ((1 + smooth.low) * bands.low - 1)
            + (c.treble - c.bass) * ((1 + smooth.mid) * bands.mid - 1)
            + (v - c.treble) * ((1 + smooth.high) * bands.high - 1);
        c.filter += cutoff * (v - c.filter);
        v += std::min(1.f, std::abs(f) * 12) * (f < 0 ? c.filter - v : -c.filter);
        const int tap = static_cast<int>(flange);
        const float delayed = std::lerp(read(c.feedback, tap), read(c.feedback, tap + 1), static_cast<float>(flange - tap));
        c.feedback[index] = v + delayed * .42f * smooth.flanger;
        v = std::lerp(v, delayed, smooth.flanger * .46f);
        const float echo = read(c.delay, halfBeat);
        c.delay[index] = (v + .58f * echo) * smooth.echo;
        v += .65f * echo;
        // Decorrelated feedback taps and a damped return, scaled in seconds.
        const auto room = [&](double seconds) { return read(c.room, static_cast<int>(rate * seconds)); };
        const float wet = room(ch ? .0411 : .0377) + room(ch ? .0573 : .0617) - room(ch ? .0731 : .0791);
        c.damp += .42f * (wet - c.damp);
        c.room[index] = v * smooth.reverb + c.damp * .31f;
        x[ch] = v + .31f * c.damp;
    }
    if (rollStart >= 0) rollOffset = (rollOffset + 1) % rollFrames;
    head = (head + 1) & mask;
    valid = std::min(mask, valid + 1);
}

// Overlap-add at native pitch. At each splice, match a short strip of the outgoing
// waveform to the nearest similar strip around the beat clock. Stereo shares the lag.
void DjMixer::Grain::read(const DjTrack& track, double pos, double rate, double speed, float* x)
{
    const int last = track.audio.getNumSamples() - 1;
    auto sample = [&](int channel, double at)
    {
        at = std::clamp(at, 0., static_cast<double>(last));
        const int i = std::min(last - 1, static_cast<int>(at));
        const auto* data = track.audio.getReadPointer(channel);
        return std::lerp(data[i], data[i + 1], static_cast<float>(at - i));
    };
    const double step = track.rate / rate;
    const int window = std::max(1, static_cast<int>(rate * .01));
    const bool straight = std::abs(speed - 1.) <= 1.e-8;
    if (straight && std::abs(offset) > 1.e-8)
    {
        previous = offset;
        offset = 0;
        overlap = window;
        remaining = 0;
    }
    if (! straight && remaining <= 0)
    {
        previous = offset;
        offset = 0;
        if (std::abs(previous) > 1.e-8)
        {
            const int radius = static_cast<int>(track.rate * .004);
            const int stride = std::max(1, static_cast<int>(track.rate / 16000));
            double best = 1.e30;
            auto compare = [&](int lag)
            {
                double cost = .0000001 * std::abs(lag);
                for (int i = 0; i < 40; ++i)
                {
                    const double at = pos + i * track.rate / 4000.;
                    const double left = sample(0, at + previous) - sample(0, at + lag);
                    const double right = sample(1, at + previous) - sample(1, at + lag);
                    cost += left * left + right * right;
                    if (cost >= best) return;
                }
                best = cost;
                offset = lag;
            };
            compare(0);
            for (int k = -radius; k <= radius; k += stride) compare(k);
            const int centre = static_cast<int>(offset);
            for (int k = centre - stride + 1; k < centre + stride; ++k) compare(k);
            overlap = window;
        }
        remaining = static_cast<int>(rate * .032);
        if (const auto& hits = track.analysis.kicks; hits && ! hits->empty())
        {
            // Pin a grain across each attack. An ordinary correlation search
            // can smear the transient or move it by several milliseconds.
            const double now = pos / track.rate;
            auto hit = std::lower_bound(hits->begin(), hits->end(), now);
            if (hit != hits->end())
            {
                const double frames = (*hit - now) * rate / speed;
                if (frames >= window && frames < remaining + 2 * window)
                {
                    if (frames > 3 * window)
                        remaining = static_cast<int>(frames) - 2 * window;
                    else
                    {
                        offset = -frames * step * (1. - speed);
                        remaining = static_cast<int>(frames) + 2 * window;
                    }
                }
            }
        }
    }
    for (int ch = 0; ch < 2; ++ch)
    {
        x[ch] = sample(ch, pos + offset);
        if (overlap > 0) x[ch] = std::lerp(x[ch], sample(ch, pos + previous), static_cast<float>(overlap) / static_cast<float>(window));
    }
    if (overlap > 0) --overlap;
    if (straight) return;
    --remaining;
    offset += step * (1 - speed);
    previous += step * (1 - speed);
}
}
