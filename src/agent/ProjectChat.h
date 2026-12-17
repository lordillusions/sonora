#pragma once
#include <juce_core/juce_core.h>

namespace sonora::agent
{
// One instance per agent, replaced when the active document changes.
// Store only text and provider session IDs. Never restore handles, revisions or tool receipts.
class ProjectChat
{
public:
    void open(juce::File);
    void select(int index); // -1 starts a new conversation
    bool remember(const juce::String& text);
    juce::StringArray titles() const;
    juce::String session;
    juce::Array<juce::var> messages;
private:
    juce::File file_;
    juce::Array<juce::var> recent_;
    int active_ = -1;
};
}
