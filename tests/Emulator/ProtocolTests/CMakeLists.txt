cmake_minimum_required(VERSION 3.16)
project(HiseEmulatorProtocolTests LANGUAGES CXX)
enable_testing()

set(HISE_SDK "$ENV{HISE_SDK}" CACHE PATH "Path to the HISE SDK")
set(juce_modules "${HISE_SDK}/JUCE/modules")
if(APPLE)
    enable_language(OBJCXX)
    set(juce_core "${juce_modules}/juce_core/juce_core.mm")
else()
    set(juce_core "${juce_modules}/juce_core/juce_core.cpp")
endif()

add_executable(hise_emulator_protocol_tests
    RunProtocolTests.cpp
    ../AdditionalSourceCode/RunProtocol.cpp
    "${juce_core}")
target_compile_features(hise_emulator_protocol_tests PRIVATE cxx_std_17)
target_compile_definitions(hise_emulator_protocol_tests PRIVATE
    JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0
    $<$<CONFIG:Debug>:DEBUG=1> $<$<NOT:$<CONFIG:Debug>>:NDEBUG=1>)
target_include_directories(hise_emulator_protocol_tests PRIVATE
    ../AdditionalSourceCode "${juce_modules}")
if(APPLE)
    target_link_libraries(hise_emulator_protocol_tests PRIVATE
        "-framework Cocoa" "-framework Foundation" "-framework IOKit")
else()
    find_package(Threads REQUIRED)
    target_link_libraries(hise_emulator_protocol_tests PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()

foreach(scenario IN ITEMS configValidation storageSymlinkEscape storagePathCase ordering
        rejectsInvalidEnvelope malformedCommand resumesProcessing resumesUnpublishedOutcome
        resumesPublishedOutcome duplicateId appendOnlyEvents corruptJournal corruptEvent cursorAheadOfJournal)
    add_test(NAME ${scenario} COMMAND hise_emulator_protocol_tests ${scenario})
endforeach()
