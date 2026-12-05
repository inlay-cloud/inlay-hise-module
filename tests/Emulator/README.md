# Headless HISE Unlocker Emulator

The emulator runs the project's `InlayUnlocker` in an exported HISE processor. The test runner drives it through file protocol v1. The process runs without windows or an audio device.

## Build on macOS

Use an installed HISE application, its matching HISE source checkout with bundled Projucer, and Xcode. From the repository root:

```sh
HISE_SDK=/path/to/HiseSDK scripts/build-emulator-mac.sh \
  --output tests/Emulator/Binaries/HISE-3.0.6
```

Set `HISE_BIN` if the executable is outside `/Applications/HISE.app/Contents/MacOS/HISE`. The HISE project uses a symbolic link to the current `src/Unlocker.js`. The script exports this project with `export_ci`, then builds it with Projucer and Xcode. Generated files and build logs remain in the ignored `tests/Emulator/Binaries` directory. Do not run two builds of this project at once; if a build is interrupted without cleanup, remove the stale `Binaries/.hise-build-lock` directory before retrying.

For manual export, open `XmlPresetBackups/InlayHiseEmulator.xml` as a HISE project and export it as a Release standalone application. Use the executable at `InlayHiseEmulator.app/Contents/MacOS/InlayHiseEmulator` inside the build output.

## Run

```sh
tests/Emulator/Binaries/HISE-3.0.6 --run-dir /absolute/path/to/run
```

The runner prepares `config.json` with `module: "hise"` and publishes numbered command files. `unlocker.storageDir` must resolve to a directory inside the run directory, separate from `commands/`, `events/`, and `state/`. Both the network request and local token validator use the optional `deviceIDToUse`. The protocol uses the module version from `Unlocker.js`, regardless of the executable's filename.

| Method | `command_completed.payload.output` |
| --- | --- |
| `startup` | `{}` |
| `startActivation` | `{}` |
| `retryUnlocking` | `{}` |
| `logout` | `{}` |
| `isLocked` | `{"locked":true}` or `{"locked":false}` |
| `getCurrentUser` | `{"currentUser":"user@example.com"}` or `{"currentUser":""}` |
| `getAppUpdate` | `{"appUpdate":{"version":"1.0.1","url":"https://example.com/download"}}` or `{"appUpdate":null}` |
| `skipCurrentAppUpdateVersion` | `{}` |

Use an empty `arguments` object for these methods. Wait for state and error events to observe asynchronous results. The runner follows the URL in `browser_open_requested` to complete browser activation. Send `SIGINT` or `SIGTERM` to stop the process and wait for `stopped`. The runner owns cleanup of the run directory.

The update URL in protocol output includes the scheme, host, path, and optional release channel.

The adapter schedules the real refresh check after 250 ms so a stale-token test can run promptly. The emulator's HISE network timeout is three seconds to allow cleanup within the Go runner's shutdown window. The fixture has its own HISE AppData folder, where `create()` can initialise empty directories. The adapter binds all Unlocker state files to `storageDir` before startup.

The Go runner reads `state/cursor.json` before launching the emulator. If a crash happens before the cursor write, a runner created before journal recovery can hold a stale sequence. The journal still prevents a repeated invocation during recovery.

## Verify

```sh
cmake -S tests/Emulator/ProtocolTests -B /tmp/inlay-hise-protocol \
  -DHISE_SDK=/path/to/HiseSDK
cmake --build /tmp/inlay-hise-protocol
ctest --test-dir /tmp/inlay-hise-protocol --output-on-failure
python3 -B tests/Emulator/smoke_test.py tests/Emulator/Binaries/HISE-3.0.6
```

The process test uses Python 3, OpenSSL and localhost. It preserves the run files after a failure. When using the Go runner, set `INLAY_EMULATOR_BIN_DIR` to the emulator output directory if needed.
