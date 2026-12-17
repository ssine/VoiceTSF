# Isolated regressions

Configure with `-DVOICE_TSF_BUILD_UNIT_TESTS=ON`, build, then run CTest on Windows:

```powershell
ctest --test-dir out/x64 --output-on-failure
```

The MSVC suite covers text history, pen input, fullscreen window ordering, overlay geometry, learning,
core control, settings, TSF edit contract, coordinator, ASR protocol,
real WinHTTP abort, vocabulary payload, watchdog, stable loader, DLL reconnect, host compatibility and the upgrade transaction.
The fake WinHTTP transport harness is MinGW-only. CMake uses 30-second deadlines for original tests, 60 seconds for loader/reconnect, and 180 seconds for upgrade transactions. Shared named IPC fixtures use CTest resource locks, including with `ctest -j`. Keep `VoiceTsfWatchdogFixture.exe` beside the watchdog test;
it uses an isolated mutex and a fake core in a temporary directory. The
watchdog regression takes about 20 seconds because it verifies real backoff.

Tests use temporary stores and hidden isolated windows. They do not register
TSF, open the microphone, modify startup entries or use remote ASR. The real
WinHTTP test only contacts a loopback TCP sink that never completes TLS.
Production configuration and credentials are not loaded by these tests.

The upgrade suite exercises immutable package validation, busy-session protection,
health success/failure, a silent candidate, automatic and explicit rollback,
prepared/stopped/starting and terminal recovery, and watchdog recovery after
later journal replacement. Fixed legacy v2 sources and provenance are retained
under `fixtures/legacy_v2`; that fixture rejects non-isolated builds.

Text-history coverage includes real Windows SQLite durability, exact UTF-16,
rapid edits/reverts/deletion, multiple ranges, forced fresh checkpoints, legacy
migration (including malformed fields), replay/deduplication, disconnect gaps,
export/import validation and withdrawal of unsupported memories. Coordinator
tests also verify immediate context/hotword updates and same-process field isolation.
See [ASR coverage](ASR.md) and the [build and test guide](../docs/build.md).

# Pipe-client shutdown regression

## Isolated recovery regression

Configure with `-DVOICE_TSF_BUILD_RECOVERY_TEST=ON` and build
`VoiceTsfRecoveryDll` and `VoiceTsfRecoveryTest`. Run on Windows:

```powershell
.\VoiceTsfRecoveryTest.exe 'D:\path\to\VoiceTsfRecoveryDll.dll'
```

Use an external 60-second process deadline. The test DLL and test server use a
separate pipe name; no COM registration, keyboard injection, real recording,
or production server shutdown is performed. Do not register the test DLL.

Coverage: inherited/paused/injected Alt events; nonresponsive pipe peer;
read timeout/cancellation; server shutdown during handshake; absent-server
CPU usage; reconnect after server start; server disappearance; expired queued
UI commands; shutdown with a pending UI command; 300 activation/deactivation
cycles with repeated server restarts. Idle CPU must stay below 250 ms over a
2.2-second interval and normal component shutdown below one second.

Manual desktop verification after deployment: hold/release right Alt, cancel
with Escape, lock with Alt+Space, pause/resume while a key is held, and start
the program with Alt already held. Verify normal browser typing and menus
after every case. Do these only in a disposable editor, not an unsaved form.

## Original running-server probe

Build with `-DVOICE_TSF_BUILD_LIFECYCLE_TEST=ON`, then build the
`VoiceTsfTip` and `VoiceTsfPipeLifecycleTest` targets.

Run on Windows while the Voice TSF server is running:

```powershell
.\VoiceTsfPipeLifecycleTest.exe 'D:\path\to\VoiceTsfCore.dll' 300
```

The probe loads the selected DLL directly and repeatedly activates/deactivates
its text service. It establishes idle pipe connections but never sends input
commands or changes COM registration. It alternates idle reads, immediate
shutdown and a short startup delay. Run it in a subprocess with a deadline:
the original MinGW/MCF DLL hangs in its first idle-read shutdown.

The original failure was an invalid Windows handle passed to
`CancelSynchronousIo`, followed by a permanent `std::thread::join` wait.
Successful shutdown must finish within 2 seconds per iteration and the probe
must exit normally. An unavailable Voice TSF server is a test setup failure.
