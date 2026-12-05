# HISE Script API reference
- use context7
- For deeper understanding HISE, search examples in ${HISE_TUTORIALS} and in ${HISE_SDK}

# Local environment

Use environment variables for machine-specific paths: `HISE_SDK` points to a HISE source checkout with its bundled Projucer, `HISE_TUTORIALS` optionally points to HISE examples, and `HISE_BIN` optionally points to the HISE executable. Copy `.env.example` to `.env.local` and set the paths for your machine. `.env.local` is ignored by Git; do not commit machine-specific paths.

If a trusted `.env.local` exists in the repository root, source it before running commands that need these variables. Otherwise use variables already present in the environment. Shell commands may run in separate processes, so source the file in each command invocation that needs it:

```sh
if [ -f .env.local ]; then source .env.local; fi
```

# Running tests on macOS

Run commands from the repository root after loading the local environment as described above. Builds require Xcode, Python 3, an installed HISE application, and a compatible HISE source checkout. `HISE_SDK` is required; `HISE_BIN` defaults to `/Applications/HISE.app/Contents/MacOS/HISE`.

Build and run the HISE Script unit tests:

```sh
scripts/build-units-runner-mac.sh --output /tmp/inlay-hise-tests
/tmp/inlay-hise-tests
```

Rebuild after changing `src/Unlocker.js` or `tests/Units/Suite/Test.js`. The runner returns 0 for success, 1 for assertion failures, and 2 for startup or script errors. See `tests/Units/Runner/README.md` for details.

For emulator protocol and process tests, install CMake and OpenSSL as well, then run:

```sh
scripts/build-emulator-mac.sh --output tests/Emulator/Binaries/HISE-3.0.6
cmake -S tests/Emulator/ProtocolTests -B /tmp/inlay-hise-protocol -DHISE_SDK="$HISE_SDK"
cmake --build /tmp/inlay-hise-protocol
ctest --test-dir /tmp/inlay-hise-protocol --output-on-failure
python3 -B tests/Emulator/smoke_test.py tests/Emulator/Binaries/HISE-3.0.6
```

Do not run two builds of the same HISE project simultaneously. If an interrupted build leaves a stale `Binaries/.hise-build-lock` directory in that project, remove it before retrying. See `tests/Emulator/README.md` for details.
