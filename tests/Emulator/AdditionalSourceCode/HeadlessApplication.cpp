#include "HeadlessApplication.h"

#include <csignal>
#include <initializer_list>
#include <iostream>
#include <utility>
#include <unistd.h>

namespace hise
{
namespace
{
using namespace juce;

volatile std::sig_atomic_t stopSignal = 0;

void handleSignal(int signal)
{
    stopSignal = signal;
}

var object(std::initializer_list<std::pair<Identifier, var>> properties = {})
{
    auto* value = new DynamicObject();
    for (const auto& property : properties)
        value->setProperty(property.first, property.second);
    return var(value);
}

bool hasSensitiveField(const String& text)
{
    const auto normalized = text.toLowerCase().removeCharacters("_- ");
    return normalized.contains("accesstoken") || normalized.contains("idtoken")
        || normalized.contains("identitytoken") || normalized.contains("authorization")
        || normalized.contains("privatekey") || normalized.contains("refreshtoken");
}

bool resemblesCredential(const String& text)
{
    const auto parts = StringArray::fromTokens(text, ".", "");
    const auto resemblesSignedToken = parts.size() >= 2 && parts.size() <= 3
        && parts[0].length() >= 24 && parts[1].length() >= 24
        && text.containsOnly("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.+=");
    return resemblesSignedToken || text.startsWithIgnoreCase("Bearer ")
        || text.contains("-----BEGIN ");
}

String safeText(const var& value)
{
    if (! value.isString())
        return {};
    const auto text = value.toString();
    return hasSensitiveField(text) || resemblesCredential(text) || text.containsAnyOf("\r\n")
        ? String() : text;
}

String publicUpdateUrl(const var& value)
{
    if (! value.isString())
        return {};

    const URL url(value.toString());
    const auto base = url.toString(false).upToFirstOccurrenceOf("#", false, false);
    const auto scheme = url.getScheme();
    const auto authority = base.fromFirstOccurrenceOf("://", false, false)
                               .upToFirstOccurrenceOf("/", false, false);
    if ((scheme != "http" && scheme != "https") || authority.isEmpty()
        || URL::removeEscapeChars(authority).containsChar('@')
        || safeText(URL::removeEscapeChars(base)).isEmpty())
        return {};

    for (const auto& segment : StringArray::fromTokens(URL::removeEscapeChars(url.getSubPath()), "/", ""))
        if (resemblesCredential(segment))
            return {};

    auto result = URL::createWithoutParsing(base);
    const auto channel = url.getParameterValues()[url.getParameterNames().indexOf("channel")];
    if (channel.isNotEmpty() && channel.length() <= 32
        && channel.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_"))
        result = result.withParameter("channel", channel);
    return result.toString(true);
}

var publicUpdate(const var& update)
{
    const auto version = safeText(update.getProperty("version", {}));
    const auto url = publicUpdateUrl(update.getProperty("url", {}));
    return version.isEmpty() || url.isEmpty() ? var() : object({ { "version", version }, { "url", url } });
}

var publicOutput(const String& method, const var& output)
{
    if (method == "getAppUpdate")
        return object({ { "appUpdate", publicUpdate(output.getProperty("appUpdate", {})) } });
    if (method == "getCurrentUser")
        return object({ { "currentUser", safeText(output.getProperty("currentUser", {})) } });
    if (method == "isLocked")
        return object({ { "locked", output.getProperty("locked", true) } });
    return object();
}

String activationUrl(const String& input, const String& endpoint)
{
    const URL url(input);
    if (url.toString(false) != endpoint)
        return {};

    const auto& names = url.getParameterNames();
    const auto& values = url.getParameterValues();
    const auto token = values[names.indexOf("activationToken")];
    if (token.isEmpty() || token.containsAnyOf("\r\n"))
        return {};

    auto result = URL(endpoint).withParameter("activationToken", token);
    const auto redirect = publicUpdateUrl(values[names.indexOf("redirectURL")]);
    if (redirect.isNotEmpty())
        result = result.withParameter("redirectURL", redirect);
    return result.toString(true);
}

var callScript(JavascriptProcessor& processor, const Identifier& name, const var* args,
               int count, Result& result)
{
    const var::NativeFunctionArgs call({}, args, count);
    return processor.getScriptEngine()->callFunction(name, call, &result);
}
}

const juce::String InlayEmulatorApplication::getApplicationName()
{
    return "InlayHiseEmulator";
}

const juce::String InlayEmulatorApplication::getApplicationVersion()
{
    return FrontendHandler::getVersionString();
}

bool InlayEmulatorApplication::moreThanOneInstanceAllowed()
{
    return true;
}

void InlayEmulatorApplication::initialise(const juce::String&)
{
    using namespace juce;
    const auto args = getCommandLineParameterArray();
    if (args.size() != 2 || args[0] != "--run-dir" || ! args[1].startsWithChar('/'))
    {
        std::cerr << "Usage: InlayHiseEmulator --run-dir <absolute-path>\n";
        setApplicationReturnValue(2);
        quit();
        return;
    }

    stopSignal = 0;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
#if JUCE_MAC
    Process::setDockIconVisible(false);
#endif

    protocol = std::make_unique<inlay::emulator::RunProtocol>(File(args[1]));
    if (const auto result = protocol->prepare(); result.failed())
    {
        const auto code = result.getErrorMessage();
        fail(code, code == "invalid_configuration" ? "The emulator configuration is invalid."
                                                   : "The emulator run files could not be opened.");
        return;
    }

    try
    {
        processor.reset(FrontendFactory::createPluginWithAudioFiles(nullptr, nullptr));
        if (processor != nullptr)
        {
            auto* script = ProcessorHelpers::getFirstProcessorWithName(processor->getMainSynthChain(), "Interface");
            scriptProcessor = dynamic_cast<JavascriptProcessor*>(script);
        }
        if (scriptProcessor == nullptr || scriptProcessor->getLastErrorMessage().failed())
        {
            fail("startup_failed", "The HISE emulator script could not be loaded.");
            return;
        }
    }
    catch (...)
    {
        fail("startup_failed", "The HISE processor could not be created.");
        return;
    }

    startTimer(25);
}

void InlayEmulatorApplication::shutdown()
{
    stopTimer();
    closing.store(true);
    if (processor != nullptr)
    {
        auto& scripts = processor->getJavascriptThreadPool();
        scripts.getGlobalServer()->stop();
        scripts.signalThreadShouldExit();
        scripts.notify();
        scripts.waitForThreadToExit(-1);
    }
    processor.reset();
    protocol.reset();
    std::signal(SIGINT, SIG_DFL);
    std::signal(SIGTERM, SIG_DFL);
}

void InlayEmulatorApplication::systemRequestedQuit()
{
    stopReason = "process_finished";
}

void InlayEmulatorApplication::anotherInstanceStarted(const juce::String&)
{
}

void InlayEmulatorApplication::timerCallback()
{
    if (closing.load() || jobPending.exchange(true))
        return;

    processor->getJavascriptThreadPool().addJob(JavascriptThreadPool::Task::LowPriorityCallbackExecution,
        scriptProcessor, [this, requestedReason = stopReason](JavascriptProcessor* script)
        {
            try
            {
                const auto signal = stopSignal;
                const auto reason = signal == SIGINT ? juce::String("interrupted")
                    : signal == SIGTERM ? juce::String("terminated") : requestedReason;
                if (reason.isNotEmpty())
                    stop(reason);
                else
                    runScriptJob(*script);
            }
            catch (...)
            {
                fail("runtime_failure", "The HISE emulator stopped after a runtime failure.");
            }

            jobPending.store(false);
            return juce::Result::ok();
        });
}

void InlayEmulatorApplication::runScriptJob(JavascriptProcessor& script)
{
    if (! ready)
    {
        startUnlocker(script);
        return;
    }

    const auto result = protocol->poll([this, &script](const juce::String& commandId, const juce::String& method)
    {
        return invoke(script, commandId, method);
    });
    if (result.failed())
        fail("runtime_failure", "The emulator could not process a command.");
}

void InlayEmulatorApplication::startUnlocker(JavascriptProcessor& script)
{
    const auto config = protocol->unlockerConfig();
    activationEndpoint = config.getProperty("apiUrl", {}).toString() + "/appweb/auth/continue";
    const juce::var arguments[] { config, makeEventBridge() };
    auto result = juce::Result::ok();
    const auto version = callScript(script, "initInlayEmulator", arguments, 2, result);
    if (result.failed() || ! version.isString() || ! version.toString().startsWith("HISE-"))
    {
        fail("startup_failed", "The HISE Unlocker could not be started.");
        return;
    }

    if (closing.load())
        return;
    if (protocol->ready(version.toString(), static_cast<juce::int64>(getpid())).failed())
    {
        fail("runtime_failure", "The emulator could not write the ready event.");
        return;
    }
    ready = true;
}

juce::var InlayEmulatorApplication::makeEventBridge()
{
    using namespace juce;
    auto* bridge = new DynamicObject();
    bridge->setMethod("changed", [this](const var::NativeFunctionArgs& args) -> var
    {
        if (args.numArguments == 1)
        {
            const auto& snapshot = args.arguments[0];
            const auto status = snapshot.getProperty("status", {}).toString();
            if (status == "activation_required" || status == "unlocking" || status == "unlocked")
                publish("unlocker_changed", object({
                    { "status", status },
                    { "locked", snapshot.getProperty("locked", true) },
                    { "currentUser", safeText(snapshot.getProperty("currentUser", {})) },
                    { "appUpdate", publicUpdate(snapshot.getProperty("appUpdate", {})) },
                }));
        }
        return {};
    });
    bridge->setMethod("error", [this](const var::NativeFunctionArgs& args) -> var
    {
        if (args.numArguments == 1)
        {
            const auto scope = args.arguments[0].toString();
            const auto message = scope == "activation" ? "The activation attempt failed."
                : scope == "unlock" ? "The unlock attempt failed."
                : scope == "refresh" ? "The access refresh failed." : nullptr;
            if (message != nullptr)
                publish("unlocker_error", object({
                    { "scope", scope }, { "code", scope + "_failed" }, { "message", message },
                }));
        }
        return {};
    });
    bridge->setMethod("browser", [this](const var::NativeFunctionArgs& args) -> var
    {
        if (args.numArguments == 2)
        {
            const auto url = activationUrl(args.arguments[0].toString(), activationEndpoint);
            if (url.isNotEmpty())
                publish("browser_open_requested", object({
                    { "requestId", "browser-" + Uuid().toString() }, { "url", url },
                }), args.arguments[1].toString());
            else
                fail("invalid_activation_url", "The Unlocker provided an invalid activation URL.");
        }
        return {};
    });

    return var(bridge);
}

inlay::emulator::InvocationResult InlayEmulatorApplication::invoke(JavascriptProcessor& script,
                                                                   const juce::String& commandId,
                                                                   const juce::String& method)
{
    juce::ScopedValueSetter<juce::String> context(activeCommand, commandId);
    const juce::var arguments[] { method, commandId };
    auto result = juce::Result::ok();
    const auto output = callScript(script, "invokeInlayEmulator", arguments, 2, result);
    if (result.failed() || output.getDynamicObject() == nullptr)
        return { "failed", object(), "invocation_failed", "The HISE method failed during invocation." };
    return { "completed", publicOutput(method, output), {}, {} };
}

void InlayEmulatorApplication::publish(const juce::String& type, juce::var payload, const juce::String& commandId)
{
    if (! closing.load()
        && protocol->emit(type, std::move(payload), commandId.isNotEmpty() ? commandId : activeCommand).failed())
        fail("runtime_failure", "The emulator could not write an event.");
}

void InlayEmulatorApplication::stop(const juce::String& reason)
{
    if (protocol->emit("stopped", object({ { "reason", reason } })).failed())
    {
        fail("runtime_failure", "The emulator could not write the stopped event.");
        return;
    }

    closing.store(true);
    requestExit(0);
}

void InlayEmulatorApplication::fail(const juce::String& code, const juce::String& message)
{
    if (closing.exchange(true))
        return;

    if (protocol != nullptr)
        protocol->emit("fatal", object({ { "code", code }, { "message", message } }));
    std::cerr << "InlayHiseEmulator: " << message << '\n';
    requestExit(1);
}

void InlayEmulatorApplication::requestExit(int exitCode)
{
    juce::MessageManager::callAsync([this, exitCode]
    {
        setApplicationReturnValue(exitCode);
        quit();
    });
}
}
