# HISE command-line tests

Build on macOS with Xcode, Python 3, HISE, and a compatible HISE source
checkout with its bundled Projucer. Set `HISE_BIN` if HISE is installed outside
`/Applications/HISE.app`.

```sh
HISE_SDK=/path/to/HISE scripts/build-units-runner-mac.sh --output /tmp/inlay-hise-tests
/tmp/inlay-hise-tests
```

The build embeds `tests/Units/Suite/Test.js` and the current `src/Unlocker.js`
through the runner's symbolic links. The editor project at `tests/Units/Project`
uses the same sources through its own links. The runner and editor project have
independent presets and user settings. Rebuild after changing either source file. The resulting executable
runs directly from the terminal without HISE installed or an editor window.
The runner redirects HISE AppData to a temporary directory and removes it at
shutdown. The exported HISE frontend normally logs script errors and
continues. The build enables propagation of those errors in generated source
copies, so they reach the runner as failures. Generated files and build logs stay
in the runner's ignored `Binaries` directory. Do not run two builds of this
project at once; if a build is interrupted without cleanup, remove the stale
`Binaries/.hise-build-lock` directory before retrying.

HISE writes the suite's console output to stderr in this build. To save it,
run `/tmp/inlay-hise-tests >test.log 2>&1`. The process returns 0 when all
assertions pass, 1 when an assertion fails, and 2 for startup or script errors.
