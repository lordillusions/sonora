#pragma once
#include "agent/AgentConfig.h"
#include <set>

namespace sonora::agent
{
struct ToolCall { juce::String id, name; juce::var arguments; };
struct Turn { juce::String text; std::vector<ToolCall> calls; };
// AGT-6a: provider framing only. Credentials/network/application mutation never enter this class.
class Conversation
{
public:
    Conversation(Config, juce::String prompt, const juce::var& audio = {});
    juce::var request() const;
    Turn receive(const juce::var& response); // throws on incomplete/malformed/unsupported responses
    void addResult(const ToolCall&, const juce::var&);
private:
    Config config_;
    bool attached_ = false;
    juce::Array<juce::var> messages_;
    std::set<std::string> seenCalls_;
};
juce::var tools();
juce::var audioMessage(const juce::String& prompt, const juce::String& wav);
// AGT-13. This preference belongs to the open project in the dock, never to a provider or the MCP grant.
enum class ApprovalMode { Ask, Edits, All };
bool requiresApproval(const juce::String& toolName, ApprovalMode mode = ApprovalMode::Ask);
juce::String operationForTool(const juce::String&);
// Binds tools to one launch/document. Does not upgrade stale revisions supplied by the model.
juce::var executeTool(control::ControlService&, const ToolCall&, const juce::String& document, const juce::String& operationKey, control::AudioWork* deferred = nullptr);
juce::String describeChange(const juce::String& operation, const juce::var& args);
juce::String describeResult(const juce::String& source, const juce::String& operation, const juce::var&);
juce::var parseJson(const juce::String&, int maxBytes = 4 * 1024 * 1024);
}
