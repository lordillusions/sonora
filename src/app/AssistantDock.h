#pragma once
// AGT-11: Codex, Claude Code and optional native LLM chat on macOS (ADR 0008).
#include "agent/AgentConfig.h"
#include "control/LocalEndpoint.h"
#include <juce_gui_extra/juce_gui_extra.h>

namespace sonora::app
{
class AssistantDock final : public juce::Component, private juce::Timer
{
public:
    explicit AssistantDock(bool loadSettings = true);
    ~AssistantDock() override;
    void resized() override;
    void focusEditor();
    void setControlService(control::ControlService&);
    void submit();
    void suggest(int index);
    std::function<juce::String()> projectSummary;
#if JUCE_MAC
    std::function<juce::String()> projectPath;
    std::function<juce::var()> selection;
    void selectAgent(int chat = -2);
    void visibilityChanged() override;
    void chooseModel();
    void setApprovalMode(int index);
    void chooseAudio();
    void attachAudio(const juce::File&);
    void attachClip();
    void clearAudio();
#if defined(SONORA_PROBE_UI)
    void probeModels(bool claude);
    int probeModelSelection();
    void probeAgent(bool claude, const juce::String& prompt, const juce::File& audio = {});
    juce::var probeState() const;
#endif
    void approve(bool allow);
#endif
    void undo();
    void stop();
    void setAutomation(bool enabled);
    void refreshAutomation(bool enabled);
    void append(const juce::String& text);
    void showResult(const juce::String& source, const juce::String& operation, const juce::var&);
    void configure();
    void chooseProvider();
    void saveConfiguration();
    void disableNative();
    void removeKey();
    void closeConfiguration();
    void details();
    bool writeSnapshot(const juce::File& file);
    bool writeConfigurationSnapshot(const juce::File& file);
    bool verifyNativeInput();
    bool verifyPanelModes();
    void previewNativeConfiguration(bool enabled); // developer snapshots; never writes settings or credentials
    std::function<juce::var(const juce::String&)> onSubmit; // input-probe injection only; normal runs use Runner
    std::function<juce::String(bool)> onAutomation;
    std::function<control::LocalEndpoint::Activity()> onActivity;
    std::function<void()> onFocus, onClose;
private:
    void timerCallback() override;
    void refreshNative();
#if JUCE_MAC
    void loadModels(bool force = false);
    void displayModels();
    void refreshShortcuts();
    void handleAgent(const juce::var&);
    void remember(const juce::String&);
    void prepareAudio(control::AudioWork, const juce::String& prompt, int requestId);
    void sendMessage(const juce::String& prompt, const juce::var& preview);
#endif
    struct Impl;
    std::unique_ptr<Impl> impl_;
#if JUCE_MAC
    juce::NSViewComponent holder_; // AppKit composer (AssistantDock.mm); AssistantDockPortable.cpp elsewhere (COM-7)
#endif
};
}
