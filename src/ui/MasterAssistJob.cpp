#include "ui/MasterAssistJob.h"

#include <thread>
#include <map>

namespace sonora::ui
{
std::shared_ptr<MasterAssistJob> MasterAssistJob::forDevice(devices::SonoraMaster& device)
{
    static std::map<devices::SonoraMaster*, std::weak_ptr<MasterAssistJob>> jobs;
    std::erase_if(jobs, [](const auto& entry) { return entry.second.expired(); });
    auto& slot = jobs[&device];
    if (auto running = slot.lock()) return running;
    auto job = std::make_shared<MasterAssistJob>();
    slot = job;
    return job;
}

void MasterAssistJob::decide(devices::SonoraMaster& device, bool apply)
{
    if (! pending_) return;
    if (apply) devices::applyMasterAssist(device, *pending_);
    status_ = apply ? "Applied   ·   " + pending_->summary() : "Discarded   ·   Settings unchanged";
    pending_.reset();
}

void MasterAssistJob::showMenu(devices::SonoraMaster& device, std::function<devices::SonoraMaster*()> current)
{
    if (active())
    {
        cancel(&device);
        return;
    }
    juce::PopupMenu menu;
    menu.addSectionHeader("Play the loudest part, then pick a target");
    const auto targets = devices::masterAssistTargets();
    for (size_t i = 0; i < targets.size(); ++i)
    {
        char text[64];
        std::snprintf(text, sizeof(text), "%s   %.1f LUFS", targets[i].name, (double) targets[i].lufs);
        menu.addItem((int) i + 1, text);
    }
    menu.showMenuAsync(juce::PopupMenu::Options(), [this, guard = std::weak_ptr<int>(alive_), find = std::move(current)](int id) {
        if (id < 1 || guard.expired()) return;
        if (auto* now = find ? find() : nullptr) start(*now, id - 1);
    });
}

void MasterAssistJob::start(devices::SonoraMaster& device, int target)
{
    if (active() || ready()) return;
    const auto targets = devices::masterAssistTargets();
    if (target < 0 || (size_t) target >= targets.size()) return;
    genre_ = std::string(targets[(size_t) target].name) + "   ·   ";
    target_ = target;
    shown_ = -1;
    device.startLearn();
    if (device.learnProgress() < 0)
    {
        status_ = "Assistant: the audio engine is not running";
        return;
    }
    state_ = State::Listening;
    status_ = genre_ + "Play the loudest part to start (8 s)";
}

void MasterAssistJob::cancel(devices::SonoraMaster* device)
{
    if (state_ == State::Listening && device != nullptr) device->cancelLearn();
    if (state_ == State::Analysing) alive_ = std::make_shared<int>(0); // the worker's result is dropped
    state_ = State::Idle;
    status_ = "Assistant cancelled";
}

bool MasterAssistJob::poll(devices::SonoraMaster* device)
{
    if (state_ != State::Listening) return false;
    const float progress = device != nullptr ? device->learnProgress() : -1.f;
    if (progress < 0)
    {
        state_ = State::Idle;
        status_ = "Assistant stopped: the audio restarted";
        return true;
    }
    if (progress < 1)
    {
        const int percent = (int) (progress * 100);
        if (percent == shown_) return false;
        shown_ = percent;
        status_ = genre_ + (percent == 0 ? "Waiting for audio   ·   Press Play (8 s)" :
            "Listening   " + std::to_string(percent) + "%   ·   8 s sample");
        return true;
    }
    auto left = std::make_shared<std::vector<float>>(), right = std::make_shared<std::vector<float>>();
    double rate = 0;
    if (! device->takeLearned(*left, *right, rate)) return false;
    state_ = State::Analysing;
    status_ = genre_ + "Analyzing loudness, tone and width…";
    std::thread([this, left, right, rate, target = target_, guard = std::weak_ptr<int>(alive_)] {
        auto result = std::make_shared<devices::MasterAssistResult>(
            devices::masterAssist(left->data(), right->data(), (int) left->size(), rate, target));
        juce::MessageManager::callAsync([this, guard, result] {
            if (guard.expired()) return;
            state_ = State::Idle;
            if (result->ok) pending_ = result;
            status_ = result->ok ? "Suggested   ·   " + result->summary() : result->error;
        });
    }).detach();
    return true;
}
} // namespace sonora::ui
