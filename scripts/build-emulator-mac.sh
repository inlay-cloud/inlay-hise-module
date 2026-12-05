#!/usr/bin/env bash
set -euo pipefail

scripts_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo_dir=$(cd -- "$scripts_dir/.." && pwd -P)
source "$scripts_dir/hise-build-mac-common.sh"
project_dir="$repo_dir/tests/Emulator"
hise_build_init "$@"

hise_export InlayHiseEmulator.xml
hise_compile InlayHiseEmulator Release InlayHiseEmulator
