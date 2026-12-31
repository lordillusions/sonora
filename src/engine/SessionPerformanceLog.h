#pragma once
// What the Session view plays while the Arrangement is being recorded (Live records it there, armed or not). The audio
// thread notes each stretch a clip plays; the message thread turns them into clips when the recording ends. It also
// notes what armed tracks capture, only so that the take can be drawn while it records.
#include "core/Edit.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace sonora::engine
{

class SessionPerformanceLog
{
public:
    // ---- message thread
    void start(size_t tracks)
    {
        const juce::SpinLock::ScopedLockType lock(lock_);
        spans_.clear();
        spans_.reserve(capacity); // the audio thread never allocates
        clipCount_ = 0; inputCount_ = 0; noteCount_ = 0;
        last_.assign(tracks, -1);
        inputs_.clear();
        inputs_.reserve(capacity);
        notes_.clear();
        notes_.reserve(capacity);
        lastInput_.assign(tracks, -1);
        std::array<int, 128> none;
        none.fill(-1);
        held_.assign(tracks, none);
        state_.store(Running, std::memory_order_release);
    }
    // Returns what was played and stops logging.
    std::vector<model::SessionSpan> take()
    {
        const juce::SpinLock::ScopedLockType lock(lock_);
        state_.store(Off, std::memory_order_release);
        return std::vector<model::SessionSpan>(spans_.begin(), spans_.end()); // a copy: the reserve stays
    }

    struct Preview
    {
        std::vector<model::SessionSpan> clips, inputs;
        std::vector<model::TakeNote> notes;
    };
    // A copy of what has been logged so far; logging goes on.
    Preview preview()
    {
        Preview copy;
        copy.clips.reserve(clipCount_.load(std::memory_order_relaxed) + 16); // so that the lock is held only to copy
        copy.inputs.reserve(inputCount_.load(std::memory_order_relaxed) + 16);
        copy.notes.reserve(noteCount_.load(std::memory_order_relaxed) + 64);
        const juce::SpinLock::ScopedLockType lock(lock_);
        copy.clips.assign(spans_.begin(), spans_.end());
        copy.inputs.assign(inputs_.begin(), inputs_.end());
        copy.notes.assign(notes_.begin(), notes_.end());
        return copy;
    }

    // ---- any thread: nothing more is added (the transport stopped, or Record was pressed again)
    void end()
    {
        int running = Running;
        state_.compare_exchange_strong(running, Ended, std::memory_order_acq_rel);
    }
    bool ended() const { return state_.load(std::memory_order_acquire) == Ended; }

    // ---- audio thread: clip `uid` of `track`, launched at `launch`, sounded from `from` to `to` (all in timeline beats)
    void add(int track, int uid, double launch, double from, double to)
    {
        if (state_.load(std::memory_order_acquire) != Running) return;
        const juce::SpinLock::ScopedLockType lock(lock_);
        if (track < 0 || (size_t) track >= last_.size()) return;
        int& last = last_[(size_t) track];
        if (last >= 0)
        {
            auto& span = spans_[(size_t) last];
            // The same launch carries on; a relaunch, another clip or a loop wrap of the Arrangement does not.
            if (span.clip == uid && std::abs(span.launch - launch) < 1e-3 && from < span.to + 1e-3) { span.to = to; return; }
        }
        if (spans_.size() >= capacity) return;
        last = (int) spans_.size();
        spans_.push_back({track, uid, launch, from, to});
        clipCount_.store(spans_.size(), std::memory_order_relaxed);
    }
    // ---- audio thread: armed `track` captured its input from `from` to `to`
    void input(int track, double from, double to)
    {
        if (state_.load(std::memory_order_acquire) != Running) return;
        const juce::SpinLock::ScopedLockType lock(lock_);
        if (track < 0 || (size_t) track >= lastInput_.size()) return;
        int& last = lastInput_[(size_t) track];
        if (last >= 0 && from < inputs_[(size_t) last].to + 1e-3 && from > inputs_[(size_t) last].from - 1e-3)
        { inputs_[(size_t) last].to = to; return; }
        if (inputs_.size() >= capacity) return;
        last = (int) inputs_.size();
        inputs_.push_back({track, -1, from, from, to});
        inputCount_.store(inputs_.size(), std::memory_order_relaxed);
    }
    // ---- audio thread: a note on (velocity > 0) or off on armed `track`
    void note(int track, int pitch, int velocity, double beat)
    {
        if (state_.load(std::memory_order_acquire) != Running) return;
        const juce::SpinLock::ScopedLockType lock(lock_);
        if (track < 0 || (size_t) track >= held_.size() || pitch < 0 || pitch > 127) return;
        int& held = held_[(size_t) track][(size_t) pitch];
        if (held >= 0) { notes_[(size_t) held].end = beat; held = -1; }
        if (velocity <= 0 || notes_.size() >= capacity) return;
        held = (int) notes_.size();
        notes_.push_back({track, pitch, velocity, beat, -1.0});
        noteCount_.store(notes_.size(), std::memory_order_relaxed);
    }

private:
    static constexpr size_t capacity = 32768;
    enum State { Off, Running, Ended };
    std::atomic<int> state_{Off};
    juce::SpinLock lock_;
    std::vector<model::SessionSpan> spans_;
    std::vector<int> last_; // per track: its newest span
    std::vector<model::SessionSpan> inputs_;
    std::vector<model::TakeNote> notes_;
    std::vector<int> lastInput_;               // per track: its newest input span
    std::vector<std::array<int, 128>> held_;   // per track and pitch: the note still held
    std::atomic<size_t> clipCount_{0}, inputCount_{0}, noteCount_{0};
};

} // namespace sonora::engine
