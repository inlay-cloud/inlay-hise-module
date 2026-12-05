#!/usr/bin/env bash
set -euo pipefail

scripts_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo_dir=$(cd -- "$scripts_dir/.." && pwd -P)
source "$scripts_dir/hise-build-mac-common.sh"
project_dir="$repo_dir/tests/Units/Runner"
hise_build_init "$@"

# Scripting checks preserve Console calls in the exported parser.
hise_export TestProject.xml -D:ENABLE_SCRIPTING_SAFE_CHECKS=1 -D:JUCE_CHECK_MEMORY_LEAKS=0
python3 "$project_dir/enable_script_errors.py" "$sdk" "$binaries/JuceLibraryCode"
# Debug keeps JUCE DBG enabled for Console.print.
hise_compile InlayHiseTests Debug "InlayHiseTests Debug" GCC_OPTIMIZATION_LEVEL=2
