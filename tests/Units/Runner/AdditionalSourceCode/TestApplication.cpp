#include "TestApplication.h"

#include <cstdlib>
#include <iostream>
#include <unistd.h>

namespace hise
{
using namespace juce;

void InlayTestApplication::initialise(const String&)
{
    Process::setDockIconVisible(false);

    if (!getCommandLineParameterArray().isEmpty())
    {
        finish(2, "Usage: InlayHiseTests");
        return;
    }

    auto* tempRoot = std::getenv("TMPDIR");
    const auto tempParent = tempRoot != nullptr && File::isAbsolutePath(tempRoot) ? File(tempRoot) : File("/tmp");
    auto pattern = tempParent.getChildFile("inlay-hise-tests.XXXXXX").getFullPathName().toStdString();

    if (::mkdtemp(pattern.data()) == nullptr)
    {
        finish(2, "Could not create the test fixture directory.");
        return;
    }

    fixtureDirectory = File(pattern);
    // JUCE resolves HISE's AppData from NSHomeDirectory on macOS.
    if (::setenv("CFFIXED_USER_HOME", pattern.c_str(), 1) != 0
        || !File::getSpecialLocation(File::userApplicationDataDirectory).isAChildOf(fixtureDirectory))
    {
        finish(2, "Could not isolate HISE AppData for this test run.");
        return;
    }

    try
    {
        processor.reset(FrontendFactory::createPluginWithAudioFiles(nullptr, nullptr));
    }
    catch (...)
    {
        finish(2, "Could not create the HISE test processor.");
        return;
    }
    auto* script = processor != nullptr
        ? dynamic_cast<JavascriptProcessor*>(ProcessorHelpers::getFirstProcessorWithName(
            processor->getMainSynthChain(), "Interface"))
        : nullptr;

    if (script == nullptr)
    {
        finish(2, "Could not load the HISE test interface.");
        return;
    }

    if (const auto result = script->getLastErrorMessage(); result.failed())
    {
        finish(2, result.getErrorMessage());
        return;
    }

    processor->getJavascriptThreadPool().addJob(
        JavascriptThreadPool::Task::LowPriorityCallbackExecution, script,
        [this](JavascriptProcessor* testScript)
        {
            const var::NativeFunctionArgs args({}, nullptr, 0);
            auto result = Result::ok();
            const auto passed = testScript->getScriptEngine()->callFunction("runInlayTests", args, &result);

            if (result.failed())
                finish(2, result.getErrorMessage());
            else if (!passed.isBool())
                finish(2, "The HISE test suite did not return a result.");
            else
                finish(static_cast<bool>(passed) ? 0 : 1);

            return Result::ok();
        });
}

void InlayTestApplication::finish(int exitCode, const String& error)
{
    if (error.isNotEmpty())
        std::cerr << error << '\n';

    MessageManager::callAsync([this, exitCode]
    {
        setApplicationReturnValue(exitCode);
        quit();
    });
}

void InlayTestApplication::shutdown()
{
    if (processor != nullptr)
    {
        auto& scripts = processor->getJavascriptThreadPool();
        scripts.getGlobalServer()->stop();
        scripts.signalThreadShouldExit();
        scripts.notify();
        scripts.waitForThreadToExit(-1);
        processor.reset();
    }

    if (fixtureDirectory.isDirectory())
        fixtureDirectory.deleteRecursively();
}
}
