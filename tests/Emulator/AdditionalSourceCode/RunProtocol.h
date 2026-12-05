#pragma once

#if __has_include(<JuceHeader.h>)
#include <JuceHeader.h>
#else
#include <juce_core/juce_core.h>
#endif

#include <functional>
#include <map>
#include <set>

namespace inlay::emulator
{
struct InvocationResult
{
    juce::String outcome;
    juce::var output;
    juce::String code;
    juce::String message;
};

// The host serializes calls on the scripting thread after preparing the run.
class RunProtocol
{
public:
    using Invoke = std::function<InvocationResult(const juce::String& commandId, const juce::String& method)>;

    explicit RunProtocol(juce::File runDir);

    juce::Result prepare();
    juce::var unlockerConfig() const;
    juce::Result ready(juce::String moduleVersion, juce::int64 pid);
    juce::Result poll(const Invoke& invoke);
    juce::Result emit(juce::String type, juce::var payload, juce::String commandId = {});

private:
    struct CommandRecord
    {
        juce::String commandId;
        juce::String phase;
        juce::var outcome;
    };

    juce::Result loadEvents();
    juce::Result loadJournal();
    juce::Result reconcileCursor();
    juce::Result saveCursor(juce::int64 sequence);
    juce::Result processNext(const Invoke& invoke);
    juce::Result saveRecord(const CommandRecord& record) const;

    juce::File run;
    juce::File commands;
    juce::File events;
    juce::File journal;
    juce::File cursor;
    juce::String runId;
    juce::var config;
    std::map<juce::int64, CommandRecord> pending;
    std::set<juce::String> completed;
    juce::int64 nextSequence = 1;
    juce::int64 cursorSequence = 1;
    juce::int64 nextEvent = 1;
    bool eventStorageReady = false;
    bool prepared = false;
    bool polling = false;
};
}
