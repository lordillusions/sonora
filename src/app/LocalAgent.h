#pragma once
#include <juce_core/juce_core.h>

namespace sonora::app
{
// AGT-11. Owned by the AppKit dock on the message thread. One process per turn.
class LocalAgent
{
public:
    struct Availability { bool node = false, installed = false, running = false; };
    static Availability detect(int agent);
    LocalAgent();
    ~LocalAgent();
    bool running() const { return state_ != nullptr; }
    void stop();
    using Callback = std::function<void(const juce::var&)>;
    void listModels(int agent, Callback);
    void start(int agent, const juce::String& session, const juce::String& prompt, const juce::var& context,
               const juce::String& model, Callback);
    void reply(int id, const juce::var& result);
private:
    void send(const juce::var&);
    void launch(int agent, juce::var request, Callback);
    struct State;
    std::shared_ptr<State> state_;
};
}
