#include "RunProtocol.h"

// HISE bundles RapidJSON alongside JUCE. JUCE 6 accepts trailing input and
// trailing commas, so validate the whole document before decoding into vars.
#include <../../hi_rlottie/src/lottie/rapidjson/memorystream.h>
#include <../../hi_rlottie/src/lottie/rapidjson/reader.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <regex>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace inlay::emulator
{
namespace
{
using namespace juce;
namespace fs = std::filesystem;

constexpr int protocolVersion = 1;
constexpr int64 largestSequence = 999999999999LL;

const StringArray publicMethods {
    "startup", "startActivation", "retryUnlocking", "logout", "isLocked",
    "getCurrentUser", "getAppUpdate", "skipCurrentAppUpdateVersion"
};

var object(std::initializer_list<std::pair<const char*, var>> fields = {})
{
    var value(new DynamicObject());
    for (const auto& field : fields)
        value.getDynamicObject()->setProperty(field.first, field.second);
    return value;
}

String readString(const var& value)
{
    return value.isString() ? value.toString() : String();
}

bool nonemptyString(const var& value)
{
    return readString(value).trim().isNotEmpty();
}

bool isInteger(const var& value, int64 expected)
{
    return (value.isInt() || value.isInt64()) && static_cast<int64>(value) == expected;
}

String sequenceName(int64 id)
{
    return String(id).paddedLeft('0', 12) + ".json";
}

int64 sequenceFromFilename(const File& file)
{
    const auto name = file.getFileName();
    if (name.length() != 17 || !name.endsWith(".json"))
        return 0;
    const auto digits = name.substring(0, 12);
    return digits.containsOnly("0123456789") ? digits.getLargeIntValue() : 0;
}

bool readJson(const File& file, var& value)
{
    if (!file.existsAsFile() || file.isSymbolicLink())
        return false;
    MemoryBlock content;
    if (!file.loadFileAsData(content) || content.isEmpty())
        return false;

    const auto* bytes = static_cast<const char*>(content.getData());
    rapidjson::MemoryStream source(bytes, content.getSize());
    rapidjson::Reader reader;
    rapidjson::BaseReaderHandler<rapidjson::UTF8<>> handler;
    if (!reader.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag>(source, handler)
        || source.Tell() != content.getSize())
        return false;
    return JSON::parse(String::fromUTF8(bytes, static_cast<int>(content.getSize())), value).wasOk() && value.isObject();
}

fs::path nativePath(const String& path)
{
    return fs::u8path(path.toRawUTF8());
}

File fileAt(const fs::path& path)
{
    return File(String::fromUTF8(path.string().c_str()));
}

Result syncDirectory(const File& directory)
{
    const auto path = directory.getFullPathName();
    const auto fd = ::open(path.toRawUTF8(), O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        return Result::fail("protocol_write_failed");

    int syncResult;
    do
    {
        syncResult = ::fsync(fd);
    }
    while (syncResult != 0 && errno == EINTR);

    const bool closed = ::close(fd) == 0;
    return syncResult == 0 && closed ? Result::ok() : Result::fail("protocol_write_failed");
}

bool makeRunDirectory(const File& directory)
{
    return !directory.isSymbolicLink() && directory.createDirectory().wasOk()
        && syncDirectory(directory.getParentDirectory()).wasOk();
}

bool isChildPath(const fs::path& path, const fs::path& parent)
{
    const auto differences = std::mismatch(parent.begin(), parent.end(), path.begin(), path.end());
    return differences.first == parent.end() && differences.second != path.end();
}

bool directoriesOverlap(const fs::path& first, const fs::path& second)
{
    return first == second || isChildPath(first, second) || isChildPath(second, first);
}

bool validApiUrl(const String& url)
{
    static const std::regex httpUrl(
        R"(^https?://(?:[a-z0-9._~-]+|\[[0-9a-f:.]+\])(?::([0-9]{1,5}))?(?:[/?#][^\s\x00-\x1f\x7f\\]*)?$)",
        std::regex::icase);
    const auto text = url.toStdString();
    std::smatch match;
    return std::regex_match(text, match, httpUrl)
        && (!match[1].matched || (std::stoi(match[1]) > 0 && std::stoi(match[1]) <= 65535));
}

bool validPublicKey(const String& key)
{
    const auto comma = key.indexOfChar(',');
    const auto exponent = key.substring(0, comma);
    const auto modulus = key.substring(comma + 1);
    constexpr auto hexDigits = "0123456789abcdefABCDEF";
    return comma > 0 && exponent.containsOnly(hexDigits) && modulus.containsOnly(hexDigits)
        && !exponent.containsOnly("0") && !modulus.containsOnly("0");
}

bool validTimestamp(const String& issuedAt)
{
    static const std::regex rfc3339(
        R"(^([0-9]{4})-(0[1-9]|1[0-2])-(0[1-9]|[12][0-9]|3[01])[Tt](?:[01][0-9]|2[0-3]):[0-5][0-9]:(?:[0-5][0-9]|60)(?:\.[0-9]{1,9})?(?:[Zz]|[+-](?:[01][0-9]|2[0-3]):[0-5][0-9])$)");
    const auto text = issuedAt.toStdString();
    std::smatch match;
    if (!std::regex_match(text, match, rfc3339))
        return false;

    const auto year = std::stoi(match[1]);
    const auto month = std::stoi(match[2]);
    const auto day = std::stoi(match[3]);
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    constexpr int daysPerMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return day <= daysPerMonth[month - 1] + (month == 2 && leap ? 1 : 0);
}

String utcNow()
{
    const auto now = std::time(nullptr);
    std::tm utc {};
    gmtime_r(&now, &utc);
    char formatted[32] {};
    std::strftime(formatted, sizeof(formatted), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return formatted;
}

Result writeAtomically(const File& file, const var& value, bool appendOnly = false)
{
    const auto failure = Result::fail("protocol_write_failed");
    const auto json = JSON::toString(value) + "\n";
    auto tempName = file.getSiblingFile(".inlay-emulator-XXXXXX").getFullPathName().toStdString();
    const auto target = file.getFullPathName();
    const auto fd = ::mkstemp(tempName.data());
    if (fd < 0)
        return failure;

    const char* bytes = json.toRawUTF8();
    size_t remaining = json.getNumBytesAsUTF8();
    while (remaining != 0)
    {
        const auto written = ::write(fd, bytes, remaining);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            break;
        bytes += written;
        remaining -= static_cast<size_t>(written);
    }
    const bool flushed = remaining == 0 && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    if (!flushed || !closed)
    {
        ::unlink(tempName.c_str());
        return failure;
    }

#if JUCE_MAC
    const auto renamed = appendOnly ? ::renamex_np(tempName.c_str(), target.toRawUTF8(), RENAME_EXCL)
                                    : ::rename(tempName.c_str(), target.toRawUTF8());
#else
    const auto renamed = appendOnly && file.exists() ? -1 : ::rename(tempName.c_str(), target.toRawUTF8());
#endif
    if (renamed != 0)
    {
        ::unlink(tempName.c_str());
        return failure;
    }

    return Result::ok();
}

InvocationResult rejected(const char* code, const char* message)
{
    return { "rejected", object(), code, message };
}

InvocationResult failed(const char* code, const char* message)
{
    return { "failed", object(), code, message };
}

var completion(const InvocationResult& result)
{
    auto value = object({ { "outcome", result.outcome }, { "output", result.output.isVoid() ? object() : result.output } });
    if (result.outcome != "completed")
        value.getDynamicObject()->setProperty("error", object({ { "code", result.code }, { "message", result.message } }));
    return value;
}

bool validCompletion(const var& value)
{
    const auto* payload = value.getDynamicObject();
    if (payload == nullptr || !payload->hasProperty("output"))
        return false;
    const auto outcome = readString(value["outcome"]);
    if (outcome == "completed")
        return true;
    const auto error = value["error"];
    return (outcome == "failed" || outcome == "rejected")
        && nonemptyString(error["code"]) && nonemptyString(error["message"]);
}

InvocationResult dispatch(const var& command, const String& id, const String& runId,
                          int64 sequence, const RunProtocol::Invoke& invoke)
{
    if (!command.isObject())
        return rejected("malformed_command", "The command file is not a JSON object.");
    if (!nonemptyString(command["commandId"]))
        return rejected("invalid_command_id", "A command ID is required.");
    if (!isInteger(command["protocolVersion"], protocolVersion))
        return rejected("invalid_protocol_version", "The protocol version is unsupported.");
    if (readString(command["runId"]) != runId)
        return rejected("invalid_run_id", "The command belongs to another run.");
    if (!isInteger(command["sequence"], sequence))
        return rejected("invalid_sequence", "The sequence does not match the filename.");
    if (readString(command["target"]) != "unlocker")
        return rejected("invalid_target", "The target must be unlocker.");
    if (!validTimestamp(readString(command["issuedAt"])))
        return rejected("invalid_issued_at", "The command timestamp must be RFC 3339.");
    const auto method = readString(command["method"]);
    if (!publicMethods.contains(method))
        return rejected("unsupported_public_method", "The requested public method is unsupported.");
    const auto arguments = command["arguments"];
    if (arguments.getDynamicObject() == nullptr || arguments.getDynamicObject()->getProperties().size() != 0)
        return rejected("invalid_arguments", "This public method requires an empty arguments object.");

    try
    {
        auto result = invoke(id, method);
        if (validCompletion(completion(result)))
            return result;
    }
    catch (...)
    {
        // Adapter exceptions may carry details from the unlocker.
    }
    return failed("invocation_failed", "The public method could not be invoked.");
}
}

RunProtocol::RunProtocol(juce::File runDir) : run(std::move(runDir)) {}

juce::Result RunProtocol::prepare()
{
    const auto invalidConfiguration = Result::fail("invalid_configuration");
    const auto invalidJournal = Result::fail("invalid_command_journal");
    std::error_code error;
    const auto resolvedRun = fs::canonical(nativePath(run.getFullPathName()), error);
    if (error || prepared || eventStorageReady)
        return invalidConfiguration;

    run = fileAt(resolvedRun);
    var root;
    if (!readJson(run.getChildFile("config.json"), root) || !nonemptyString(root["runId"]))
        return invalidConfiguration;
    runId = readString(root["runId"]);
    commands = run.getChildFile("commands");
    events = run.getChildFile("events");
    const auto state = run.getChildFile("state");
    journal = state.getChildFile("commands");
    cursor = state.getChildFile("cursor.json");

    // Initialize event numbering even for an invalid config with a known run ID.
    if (const auto result = loadEvents(); result.failed())
        return result;

    const auto settings = root["unlocker"];
    const auto* fields = settings.getDynamicObject();
    const auto apiUrl = readString(settings["apiUrl"]);
    const auto productId = readString(settings["productId"]);
    const auto publicKey = readString(settings["publicKey"]);
    const auto storagePath = readString(settings["storageDir"]);
    if (!isInteger(root["protocolVersion"], protocolVersion) || readString(root["module"]) != "hise"
        || fields == nullptr || !validApiUrl(apiUrl) || productId.trim().isEmpty() || !validPublicKey(publicKey)
        || !nativePath(storagePath).is_absolute()
        || (fields->hasProperty("deviceIDToUse") && !settings["deviceIDToUse"].isString())
        || (fields->hasProperty("offlineActivationEnabled") && !settings["offlineActivationEnabled"].isBool()))
        return invalidConfiguration;

    if (!makeRunDirectory(commands) || !makeRunDirectory(state) || !makeRunDirectory(journal))
        return invalidJournal;

    auto resolvedStorage = fs::weakly_canonical(nativePath(storagePath), error);
    if (resolvedStorage.has_relative_path() && !resolvedStorage.has_filename())
        resolvedStorage = resolvedStorage.parent_path();
    if (error || !isChildPath(resolvedStorage, resolvedRun))
        return invalidConfiguration;
    for (const auto& reserved : { commands, events, state })
    {
        const auto resolvedReserved = fs::canonical(nativePath(reserved.getFullPathName()), error);
        if (error || directoriesOverlap(resolvedStorage, resolvedReserved))
            return invalidConfiguration;
    }

    const auto storage = fileAt(resolvedStorage);
    if (!storage.createDirectory())
        return invalidConfiguration;

    const auto probe = storage.getChildFile(".inlay-emulator-probe-" + Uuid().toString());
    if (!probe.create() || !probe.deleteFile())
        return invalidConfiguration;

    if (const auto result = loadJournal(); result.failed())
        return result;
    // A previous process may have exited after rename and before directory sync.
    if (const auto result = syncDirectory(journal); result.failed())
        return result;
    if (const auto result = reconcileCursor(); result.failed())
        return result;

    config = object({ { "apiUrl", apiUrl }, { "productId", productId }, { "publicKey", publicKey },
                      { "storageDir", storage.getFullPathName() } });
    if (fields->hasProperty("deviceIDToUse"))
        config.getDynamicObject()->setProperty("deviceIDToUse", settings["deviceIDToUse"]);
    prepared = true;
    return Result::ok();
}

juce::Result RunProtocol::loadEvents()
{
    const auto invalid = Result::fail("invalid_event_storage");
    if (!makeRunDirectory(events) || !syncDirectory(events))
        return invalid;

    bool valid = true;
    for (const auto& file : events.findChildFiles(File::findFilesAndDirectories, false, "*.json"))
    {
        const auto id = sequenceFromFilename(file);
        if (id == 0)
            continue;

        // Reserve every final filename, even when its contents are corrupt.
        nextEvent = jmax(nextEvent, id + 1);
        var event;
        if (!readJson(file, event) || !isInteger(event["eventId"], id)
            || !isInteger(event["protocolVersion"], protocolVersion)
            || readString(event["runId"]) != runId || !nonemptyString(event["type"]))
        {
            valid = false;
            continue;
        }
        if (readString(event["type"]) == "command_completed")
        {
            const auto commandId = readString(event["commandId"]);
            if (commandId.trim().isEmpty() || !validCompletion(event["payload"]) || !completed.insert(commandId).second)
                valid = false;
        }
    }
    eventStorageReady = true;
    return valid ? Result::ok() : invalid;
}

juce::Result RunProtocol::loadJournal()
{
    const auto invalid = Result::fail("invalid_command_journal");
    for (const auto& file : journal.findChildFiles(File::findFilesAndDirectories, false, "*.json"))
    {
        const auto sequence = sequenceFromFilename(file);
        var value;
        if (sequence == 0 || !readJson(file, value) || !nonemptyString(value["commandId"]))
            return invalid;
        CommandRecord record { readString(value["commandId"]), readString(value["phase"]), value["outcome"] };
        if (record.phase == "completed" ? !validCompletion(record.outcome)
                                        : ((record.phase != "processing" && record.phase != "duplicate") || !record.outcome.isVoid()))
            return invalid;
        pending.emplace(sequence, std::move(record));
    }

    std::set<String> originalIds;
    int64 expectedSequence = 1;
    for (const auto& entry : pending)
    {
        const auto& record = entry.second;
        if (entry.first != expectedSequence++)
            return invalid;

        if (record.phase == "duplicate")
        {
            if (completed.count(record.commandId) == 0)
                return invalid;
        }
        else if (!originalIds.insert(record.commandId).second)
        {
            return invalid;
        }
        if (record.phase == "processing" && completed.count(record.commandId) != 0)
            return invalid;
    }

    // Skip the prefix that already reached its final event before shutdown.
    while (!pending.empty())
    {
        const auto first = pending.begin();
        if (first->second.phase == "processing" || completed.count(first->second.commandId) == 0)
            break;
        nextSequence = first->first + 1;
        pending.erase(first);
    }
    return Result::ok();
}

juce::Result RunProtocol::reconcileCursor()
{
    auto durableNext = nextSequence;
    for (const auto& entry : pending)
    {
        if (entry.second.phase == "processing")
            break;
        durableNext = entry.first + 1;
    }

    if (cursor.exists() || cursor.isSymbolicLink())
    {
        var value;
        if (!readJson(cursor, value))
            return Result::fail("invalid_command_journal");

        const auto stored = value["nextSequence"];
        const auto sequence = static_cast<int64>(stored);
        if (!isInteger(stored, sequence) || sequence < 1 || sequence > durableNext)
            return Result::fail("invalid_command_journal");
        cursorSequence = sequence;
    }
    return saveCursor(durableNext);
}

juce::Result RunProtocol::saveCursor(juce::int64 sequence)
{
    if (sequence <= cursorSequence)
        return Result::ok();
    if (const auto result = writeAtomically(cursor, object({ { "nextSequence", sequence } })); result.failed())
        return result;
    if (const auto result = syncDirectory(cursor.getParentDirectory()); result.failed())
        return result;
    cursorSequence = sequence;
    return Result::ok();
}

juce::var RunProtocol::unlockerConfig() const
{
    return config.clone();
}

juce::Result RunProtocol::ready(juce::String moduleVersion, juce::int64 pid)
{
    if (!prepared)
        return Result::fail("protocol_not_prepared");

    Array<var> methods;
    for (const auto& method : publicMethods)
        methods.add(method);
    return emit("ready", object({ { "module", "hise" }, { "moduleVersion", moduleVersion },
                                  { "protocolVersion", protocolVersion }, { "pid", pid },
                                  { "supportedPublicMethods", var(methods) } }));
}

juce::Result RunProtocol::emit(juce::String type, juce::var payload, juce::String commandId)
{
    if (!eventStorageReady || nextEvent > largestSequence)
        return Result::fail("invalid_event_storage");
    auto event = object({ { "protocolVersion", protocolVersion }, { "runId", runId }, { "eventId", nextEvent },
                          { "type", type }, { "occurredAt", utcNow() }, { "payload", payload } });
    if (commandId.isNotEmpty())
        event.getDynamicObject()->setProperty("commandId", commandId);
    if (const auto result = writeAtomically(events.getChildFile(sequenceName(nextEvent)), event, true); result.failed())
        return result;
    ++nextEvent;
    if (type == "command_completed")
        completed.insert(std::move(commandId));
    return syncDirectory(events);
}

juce::Result RunProtocol::saveRecord(const CommandRecord& record) const
{
    auto value = object({ { "commandId", record.commandId }, { "phase", record.phase } });
    if (record.phase == "completed")
        value.getDynamicObject()->setProperty("outcome", record.outcome);
    if (const auto result = writeAtomically(journal.getChildFile(sequenceName(nextSequence)), value); result.failed())
        return result;
    return syncDirectory(journal);
}

juce::Result RunProtocol::poll(const Invoke& invoke)
{
    if (!prepared || polling)
        return Result::fail("protocol_not_available");
    const ScopedValueSetter<bool> guard(polling, true);
    const auto result = processNext(invoke);
    if (result.failed())
        prepared = false;
    return result;
}

juce::Result RunProtocol::processNext(const Invoke& invoke)
{
    if (nextSequence > largestSequence)
        return Result::fail("command_sequence_exhausted");

    const auto name = sequenceName(nextSequence);
    const auto recovered = pending.find(nextSequence);
    CommandRecord record;
    if (recovered != pending.end())
    {
        record = recovered->second;
        if (record.phase == "processing")
        {
            record.phase = "completed";
            record.outcome = completion(failed("interrupted_before_completion",
                                               "The command was interrupted before completion."));
            if (const auto result = saveRecord(record); result.failed())
                return result;
        }
    }
    else
    {
        const auto file = commands.getChildFile(name);
        if (!file.exists() && !file.isSymbolicLink())
            return Result::ok();

        var command;
        if (!readJson(file, command))
            command = var();
        record.commandId = nonemptyString(command["commandId"]) ? readString(command["commandId"])
                                                              : "invalid-command-" + name.dropLastCharacters(5);
        record.phase = completed.count(record.commandId) == 0 ? "processing" : "duplicate";
        if (const auto result = saveRecord(record); result.failed())
            return result;

        if (record.phase == "processing")
        {
            record.phase = "completed";
            record.outcome = completion(dispatch(command, record.commandId, runId, nextSequence, invoke));
            if (const auto result = saveRecord(record); result.failed())
                return result;
        }
    }

    // The Go runner may reopen the run immediately after seeing completion.
    if (const auto result = saveCursor(nextSequence + 1); result.failed())
        return result;
    if (record.phase == "completed" && completed.count(record.commandId) == 0)
        if (const auto result = emit("command_completed", record.outcome, record.commandId); result.failed())
            return result;

    pending.erase(nextSequence);
    ++nextSequence;
    return Result::ok();
}
}
