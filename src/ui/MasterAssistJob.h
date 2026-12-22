#pragma once
// MAS-12: the one-click assistant of Sonora Master as the UI runs it (Master View and the device's face, app and
// VST3): pick a target, the device listens to 8 s of its input, the analysis runs on a worker thread, and the owner
// receives the settings on the message thread.

#include "devices/native/SonoraMasterAssist.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace sonora::ui
{
class MasterAssistJob
{
public:
    // The menu of targets; the pick starts listening. While a pass runs, the call cancels it instead.
    void showMenu(devices::SonoraMaster& device, std::function<devices::SonoraMaster*()> current);
    void start(devices::SonoraMaster& device, int target);
    void cancel(devices::SonoraMaster* device);
    // From the owner's tick, with the device as it is now (null: gone). True when the status changed.
    bool poll(devices::SonoraMaster* device);
    bool active() const { return state_ != State::Idle; }
    const std::string& status() const { return status_; }
    // Editors for the same processor share the recording and review on the message thread.
    static std::shared_ptr<MasterAssistJob> forDevice(devices::SonoraMaster&);
    bool ready() const { return pending_ != nullptr; }
    float progress() const { return state_ == State::Analysing ? 1.f : .01f * (float) std::max(0, shown_); }
    void decide(devices::SonoraMaster&, bool apply);

private:
    enum class State { Idle, Listening, Analysing };
    State state_ = State::Idle;
    int target_ = 0, shown_ = -1;
    std::string status_, genre_;
    std::shared_ptr<devices::MasterAssistResult> pending_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};
} // namespace sonora::ui
