#pragma once

#include <JuceHeader.h>
#include "RunProtocol.h"

#include <atomic>
#include <memory>

namespace hise
{
class InlayEmulatorApplication final : public juce::JUCEApplication, private juce::Timer
{
public:
    const juce::String getApplicationName() override;
    const juce::String getApplicationVersion() override;
    bool moreThanOneInstanceAllowed() override;
    void initialise(const juce::String&) override;
    void shutdown() override;
    void systemRequestedQuit() override;
    void anotherInstanceStarted(const juce::String&) override;

private:
    void timerCallback() override;
    void runScriptJob(JavascriptProcessor&);
    void startUnlocker(JavascriptProcessor&);
    juce::var makeEventBridge();
    inlay::emulator::InvocationResult invoke(JavascriptProcessor&, const juce::String& commandId,
                                             const juce::String& method);
    void publish(const juce::String& type, juce::var payload, const juce::String& commandId = {});
    void stop(const juce::String& reason);
    void fail(const juce::String& code, const juce::String& message);
    void requestExit(int exitCode);

    std::unique_ptr<inlay::emulator::RunProtocol> protocol;
    std::unique_ptr<FrontendProcessor> processor;
    JavascriptProcessor* scriptProcessor = nullptr;
    std::atomic<bool> jobPending { false };
    std::atomic<bool> closing { false };
    juce::String activeCommand;
    juce::String activationEndpoint;
    juce::String stopReason;
    bool ready = false;
};
}
