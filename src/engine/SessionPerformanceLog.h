#pragma once
// What the Session view plays while the Arrangement is being recorded (Live records it there, armed or not). The audio
// thread notes each stretch a clip plays; the message thread turns them into clips when the recording ends.
#include "core/Edit.h"

#include <juce_audio_basics/juce_audio_basics.h>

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
        last_.assign(tracks, -1);
        state_.store(Running, std::memory_order_release);
    }
    // Returns what was played and stops logging.
    std::vector<model::SessionSpan> take()
    {
        const juce::SpinLock::ScopedLockType lock(lock_);
        state_.store(Off, std::memory_order_release);
        return std::vector<model::SessionSpan>(spans_.begin(), spans_.end()); // a copy: the reserve stays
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
    }

private:
    static constexpr size_t capacity = 32768;
    enum State { Off, Running, Ended };
    std::atomic<int> state_{Off};
    juce::SpinLock lock_;
    std::vector<model::SessionSpan> spans_;
    std::vector<int> last_; // per track: its newest span
};

} // namespace sonora::engine
