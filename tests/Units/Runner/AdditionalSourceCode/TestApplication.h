#pragma once

#include <JuceHeader.h>

namespace hise
{
class InlayTestApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "InlayHiseTests"; }
    const juce::String getApplicationVersion() override { return FrontendHandler::getVersionString(); }
    void initialise(const juce::String&) override;
    void shutdown() override;

private:
    void finish(int exitCode, const juce::String& error = {});

    std::unique_ptr<FrontendProcessor> processor;
    juce::File fixtureDirectory;
};
}
