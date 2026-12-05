#include "RunProtocol.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace inlay::emulator;
using namespace juce;

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

var object(std::initializer_list<std::pair<const char*, var>> properties = {})
{
    var value(new DynamicObject());
    for (const auto& property : properties)
        value.getDynamicObject()->setProperty(property.first, property.second);
    return value;
}

var read(const File& file)
{
    var value;
    require(JSON::parse(file.loadFileAsString(), value).wasOk() && value.isObject(),
            "expected a published JSON object");
    return value;
}

void write(const File& file, const var& value)
{
    require(file.getParentDirectory().createDirectory().wasOk(), "fixture directory creation failed");
    require(file.replaceWithText(JSON::toString(value)), "fixture file write failed");
}

struct Fixture
{
    Fixture()
    {
        require(run.createDirectory().wasOk(), "could not create fixture run");
        config.getDynamicObject()->setProperty("unlocker", unlocker);
        saveConfig();
    }

    void saveConfig() const { write(run.getChildFile("config.json"), config); }

    void start(RunProtocol& protocol)
    {
        require(protocol.prepare().wasOk(), "could not prepare valid run");
        require(protocol.ready("HISE-test", 42).wasOk(), "could not publish ready");
    }

    void poll(RunProtocol& protocol)
    {
        bool processingWasRecorded = true;
        const auto result = protocol.poll([&](const String& id, const String& method) -> InvocationResult
        {
            processingWasRecorded = false;
            for (const auto& file : run.getChildFile("state/commands").findChildFiles(File::findFiles, false, "*.json"))
            {
                const auto journal = read(file);
                if (journal["commandId"].toString() == id && journal["phase"].toString() == "processing")
                    processingWasRecorded = method == "isLocked";
            }
            calls.push_back(id);
            return { "completed", object({{ "locked", true }}), {}, {} };
        });
        require(result.wasOk(), "protocol poll failed");
        require(processingWasRecorded, "invocation was not preceded by a processing record");
    }

    File commandFile(int sequence) const
    {
        return run.getChildFile("commands/" + String(sequence).paddedLeft('0', 12) + ".json");
    }

    var envelope(int sequence, String id = {}) const
    {
        return object({ { "protocolVersion", 1 }, { "runId", "test-run" },
                        { "commandId", id.isEmpty() ? "command-" + String(sequence) : id },
                        { "sequence", sequence }, { "target", "unlocker" }, { "method", "isLocked" },
                        { "arguments", object() }, { "issuedAt", "2026-08-06T10:30:00.123456789Z" } });
    }

    void command(int sequence, String id = {}) const { write(commandFile(sequence), envelope(sequence, id)); }

    var event(int id) const
    {
        return read(run.getChildFile("events/" + String(id).paddedLeft('0', 12) + ".json"));
    }

    int eventCount() const { return run.getChildFile("events").getNumberOfChildFiles(File::findFiles, "*.json"); }

    File cursorFile() const { return run.getChildFile("state/cursor.json"); }

    int cursor() const { return static_cast<int>(read(cursorFile())["nextSequence"]); }

    void journal(String phase, const var& outcome = {}) const
    {
        auto record = object({ { "commandId", "command-1" }, { "phase", phase } });
        if (!outcome.isVoid())
            record.getDynamicObject()->setProperty("outcome", outcome);
        write(run.getChildFile("state/commands/000000000001.json"), record);
    }

    const File root = File(std::filesystem::temp_directory_path().string().c_str())
                          .getChildFile("hise-emulator-protocol-" + Uuid().toString());
    const File run = root.getChildFile("run");
    var config = object({ { "protocolVersion", 1 }, { "runId", "test-run" }, { "module", "hise" } });
    var unlocker = object({ { "apiUrl", "http://127.0.0.1:51873" }, { "productId", "test-product" },
                            { "publicKey", "10001,abcdef" },
                            { "storageDir", run.getChildFile("module-state").getFullPathName() },
                            { "deviceIDToUse", "emulator-device" }, { "offlineActivationEnabled", true } });
    std::vector<String> calls;

    ~Fixture() { root.deleteRecursively(); }
};

void configValidation()
{
    for (const auto& field : { "module", "protocolVersion", "storageDir", "storageDirAtRunRoot",
                               "apiUrl", "publicKey", "deviceIDToUse" })
    {
        Fixture f;
        const String key(field);
        if (key == "module")
            f.config.getDynamicObject()->setProperty(field, "juce");
        else if (key == "protocolVersion")
            f.config.getDynamicObject()->setProperty(field, 2);
        else if (key == "storageDir")
            f.unlocker.getDynamicObject()->setProperty(field, f.root.getChildFile("outside").getFullPathName());
        else if (key == "storageDirAtRunRoot")
            f.unlocker.getDynamicObject()->setProperty("storageDir", f.run.getFullPathName() + "/missing/..");
        else if (key == "apiUrl")
            f.unlocker.getDynamicObject()->setProperty(field, "http:///invalid");
        else if (key == "publicKey")
            f.unlocker.getDynamicObject()->setProperty(field, "10001,xyz");
        else
            f.unlocker.getDynamicObject()->setProperty(field, 7);
        f.saveConfig();
        RunProtocol protocol(f.run);
        require(protocol.prepare().getErrorMessage() == "invalid_configuration", "accepted invalid config");
        require(protocol.emit("fatal", object({{ "code", "invalid_configuration" }})).wasOk(),
                "known run ID cannot publish fatal");
        require(f.event(1)["runId"].toString() == "test-run", "fatal lost configured run ID");
    }
}

void storageSymlinkEscape()
{
    Fixture f;
    const auto outside = f.root.getChildFile("outside");
    require(outside.createDirectory().wasOk(), "outside fixture creation failed");
    std::filesystem::create_directory_symlink(outside.getFullPathName().toStdString(),
                                              f.run.getChildFile("module-state").getFullPathName().toStdString());
    RunProtocol protocol(f.run);
    require(protocol.prepare().getErrorMessage() == "invalid_configuration", "followed storage escape");
    require(outside.getNumberOfChildFiles(File::findFilesAndDirectories) == 0, "wrote outside run");
}

void storagePathCase()
{
    Fixture f;
    const auto uppercaseRun = f.root.getChildFile("RUN");
    if (uppercaseRun.exists())
    {
        const auto reservedAlias = f.run.getChildFile("STATE/module-state");
        f.unlocker.getDynamicObject()->setProperty("storageDir", reservedAlias.getFullPathName());
        f.saveConfig();
        RunProtocol protocol(f.run);
        require(protocol.prepare().getErrorMessage() == "invalid_configuration", "accepted an alias of reserved storage");
        require(!reservedAlias.exists(), "wrote inside reserved storage");
    }
    else
    {
        require(uppercaseRun.createDirectory().wasOk(), "could not create case-variant sibling");
        f.unlocker.getDynamicObject()->setProperty("storageDir", uppercaseRun.getChildFile("module-state").getFullPathName());
        f.saveConfig();
        RunProtocol protocol(f.run);
        require(protocol.prepare().getErrorMessage() == "invalid_configuration", "accepted a case-variant sibling");
        require(uppercaseRun.getNumberOfChildFiles(File::findFilesAndDirectories) == 0, "wrote outside run");
    }
}

void ordering()
{
    Fixture f;
    f.command(2);
    const auto temporary = f.commandFile(1).withFileExtension(".tmp");
    write(temporary, f.envelope(1));
    RunProtocol protocol(f.run);
    f.start(protocol);
    require(f.event(1)["payload"]["module"].toString() == "hise", "wrong ready module");
    require(f.event(1)["payload"]["supportedPublicMethods"].size() == 8, "wrong method count");
    f.poll(protocol);
    require(f.calls.empty(), "out-of-order invocation");
    require(temporary.moveFileTo(f.commandFile(1)), "fixture rename failed");
    f.poll(protocol);
    require(f.calls == std::vector<String>{"command-1"}, "poll should process one command");
    f.poll(protocol);
    require(f.calls == std::vector<String>{"command-1", "command-2"}, "wrong command order");
    require(f.event(2)["payload"]["output"]["locked"].isBool(), "lost command output");
    require(f.cursor() == 3, "did not persist the next runner sequence");
}

void rejectsInvalidEnvelope()
{
    Fixture f;
    const std::pair<const char*, var> invalid[] = {
        { "runId", "another-run" }, { "sequence", 17 }, { "target", "internal" },
        { "arguments", var(Array<var>()) }, { "method", "internalMethod" }, { "protocolVersion", true },
        { "issuedAt", "2026-02-29T10:30:00.123Z" }, { "arguments", object({{ "extra", 3 }}) }
    };
    RunProtocol protocol(f.run);
    f.start(protocol);
    int sequence = 0;
    for (const auto& property : invalid)
    {
        auto command = f.envelope(++sequence);
        command.getDynamicObject()->setProperty(property.first, property.second);
        write(f.commandFile(sequence), command);
        f.poll(protocol);
        const auto event = f.event(sequence + 1);
        require(event["commandId"].toString() == "command-" + String(sequence), "lost command correlation");
        require(event["payload"]["outcome"].toString() == "rejected", "wrong invalid command outcome");
        const auto output = event["payload"]["output"];
        require(output.isObject() && output.getDynamicObject()->getProperties().size() == 0,
                "rejection did not return an empty object");
    }
    require(f.calls.empty(), "invalid envelope invoked the method");
}

void malformedCommand()
{
    Fixture f;
    f.command(1);
    require(f.commandFile(1).appendText("garbage"), "fixture write failed");
    RunProtocol protocol(f.run);
    f.start(protocol);
    f.poll(protocol);
    require(f.calls.empty(), "malformed command invoked the method");
    const auto event = f.event(2);
    require(event["commandId"].toString() == "invalid-command-000000000001", "wrong malformed command ID");
    require(event["payload"]["outcome"].toString() == "rejected", "wrong malformed command outcome");
}

void resumesProcessing()
{
    Fixture f;
    f.journal("processing");
    RunProtocol protocol(f.run);
    f.start(protocol);
    f.poll(protocol);
    require(f.calls.empty(), "reinvoked interrupted command");
    const auto payload = f.event(2)["payload"];
    require(payload["outcome"].toString() == "failed", "wrong interrupted outcome");
    require(payload["error"]["code"].toString() == "interrupted_before_completion", "wrong interrupted code");
    require(f.cursor() == 2, "did not advance the runner cursor after recording interrupted outcome");
}

void resumesUnpublishedOutcome()
{
    Fixture f;
    f.journal("completed", object({{ "outcome", "completed" }, { "output", object({{ "locked", true }}) }}));
    RunProtocol protocol(f.run);
    f.start(protocol);
    f.poll(protocol);
    f.poll(protocol);
    require(f.calls.empty() && f.eventCount() == 2, "wrong unpublished outcome replay count");
    require(static_cast<bool>(f.event(2)["payload"]["output"]["locked"]), "did not replay saved output");
    require(f.cursor() == 2, "did not advance the runner cursor after an unpublished outcome");
}

void resumesPublishedOutcome()
{
    Fixture f;
    f.command(1);
    {
        RunProtocol initial(f.run);
        f.start(initial);
        f.poll(initial);
    }
    write(f.cursorFile(), object({{ "nextSequence", 1 }}));
    RunProtocol resumed(f.run);
    f.start(resumed);
    require(f.cursor() == 2, "did not repair lagging cursor before ready");
    f.poll(resumed);
    require(f.calls.size() == 1 && f.eventCount() == 3, "repeated a published completion");
}

void duplicateId()
{
    Fixture f;
    f.command(1);
    f.command(2, "command-1");
    f.command(3);
    {
        RunProtocol protocol(f.run);
        f.start(protocol);
        f.poll(protocol);
        f.poll(protocol);
        require(f.calls == std::vector<String>{"command-1"}, "duplicate invoked the method");
        require(f.eventCount() == 2, "duplicate completion published");
        require(f.cursor() == 3, "duplicate did not advance runner cursor");
    }

    require(f.commandFile(2).deleteFile(), "could not remove consumed command");
    RunProtocol resumed(f.run);
    f.start(resumed);
    f.poll(resumed);
    require(f.calls == std::vector<String>{"command-1", "command-3"}, "duplicate blocked progression after restart");
    require(f.eventCount() == 4, "duplicate completion replayed");
}

void appendOnlyEvents()
{
    Fixture f;
    {
        RunProtocol initial(f.run);
        f.start(initial);
        require(initial.emit("stopped", object()).wasOk(), "initial event failed");
    }
    auto temporary = f.run.getChildFile("events/999999999999.json.tmp");
    require(temporary.replaceWithText("invalid"), "fixture write failed");
    RunProtocol resumed(f.run);
    f.start(resumed);
    require(static_cast<int>(f.event(3)["eventId"]) == 3, "event sequence did not resume");
    require(f.event(2)["type"].toString() == "stopped", "rewrote existing event");
    require(f.event(3)["occurredAt"].toString().endsWithChar('Z'), "event time is not UTC");
}

void corruptJournal()
{
    Fixture f;
    f.journal("corrupt");
    RunProtocol protocol(f.run);
    require(protocol.prepare().getErrorMessage() == "invalid_command_journal", "accepted corrupt journal");
    require(protocol.emit("fatal", object({{ "code", "invalid_command_journal" }})).wasOk(),
            "could not report invalid journal");
    require(f.event(1)["type"].toString() == "fatal", "wrong event on corrupt journal");
}

void corruptEvent()
{
    Fixture f;
    const auto file = f.run.getChildFile("events/000000000003.json");
    require(file.getParentDirectory().createDirectory().wasOk() && file.replaceWithText("invalid"),
            "could not create corrupt event fixture");
    RunProtocol protocol(f.run);
    require(protocol.prepare().getErrorMessage() == "invalid_event_storage", "accepted corrupt event");
    require(protocol.emit("fatal", object({{ "code", "invalid_event_storage" }})).wasOk(),
            "could not report invalid event storage");
    require(file.loadFileAsString() == "invalid", "overwrote the prior event");
    require(f.event(4)["type"].toString() == "fatal", "wrong event on corrupt event storage");
}

void cursorAheadOfJournal()
{
    Fixture f;
    f.journal("processing");
    write(f.cursorFile(), object({{ "nextSequence", 2 }}));
    RunProtocol protocol(f.run);
    require(protocol.prepare().getErrorMessage() == "invalid_command_journal",
            "cursor skipped a command without a durable outcome");
}
}

int main(int argc, char** argv)
{
    const std::pair<const char*, void (*)()> tests[] = {
        { "configValidation", configValidation }, { "storageSymlinkEscape", storageSymlinkEscape },
        { "storagePathCase", storagePathCase }, { "ordering", ordering }, { "rejectsInvalidEnvelope", rejectsInvalidEnvelope },
        { "malformedCommand", malformedCommand }, { "resumesProcessing", resumesProcessing },
        { "resumesUnpublishedOutcome", resumesUnpublishedOutcome }, { "resumesPublishedOutcome", resumesPublishedOutcome },
        { "duplicateId", duplicateId }, { "appendOnlyEvents", appendOnlyEvents }, { "corruptJournal", corruptJournal },
        { "corruptEvent", corruptEvent }, { "cursorAheadOfJournal", cursorAheadOfJournal }
    };
    try
    {
        for (const auto& test : tests)
            if (argc == 2 && String(argv[1]) == test.first)
            {
                test.second();
                return 0;
            }
        throw std::runtime_error("unknown test");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
