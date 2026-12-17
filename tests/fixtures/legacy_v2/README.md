# Frozen deployed-v2 compatibility fixture

This is the `src/` implementation captured on 2026-10-18 immediately before build/capability queries and safe-unload changes. It is this project’s existing v2 protocol, not code extracted from Doubao. It already has actual TSF edit ACKs, cancellation gates, context/window generation binding, caret events, and correction events. Commands 5/6 are deliberately unknown. Do not update it to match current production behavior.

Only the four DLL translation units and their local header dependencies are retained. `provenance.json` records the original snapshot and fixture SHA-256 values. In `protocol.h`, compilation fails without `VOICE_TSF_ISOLATED_TEST`, and the production pipe branches/constants are removed. Both pipe endpoints are always the isolated v2 names. The DLL entry points use the shared `dll_exports.h` macro for MSVC and Windows SDK compatibility.

Build a separate DLL from:

- `dll_main.cpp`
- `display_attribute.cpp`
- `registration.cpp`
- `text_service.cpp`

Place the fixture directory first in the include path. Add `src` for the shared export macro. Require C++17 and define `VOICE_TSF_ISOLATED_TEST`, `UNICODE`, `_UNICODE`, `WIN32_LEAN_AND_MEAN`, `NOMINMAX`, `_WIN32_WINNT=0x0A00`, and `WINVER=0x0A00`. Link the same TSF/COM system libraries as the production DLL (`msctf` on MSVC or `uuid` on MinGW, plus `ole32`, `oleaut32`, `advapi32`, `user32`). MinGW artifacts should use static libgcc/libstdc++ for portability.

Pass its DLL path as the second DLL argument to `VoiceTsfUpgradeReconnectTest`. The harness checks for isolated pipe literals before LoadLibrary, calls DllGetClassObject directly, uses an inactive ITfThreadMgr, and never invokes DllRegisterServer or activates a registered keyboard profile. It keeps the same service instance alive across core/server restarts. This baseline intentionally retains its old class-unregister behavior; the harness keeps it mapped until process exit. Current-DLL tests independently require successful class unregister, FreeLibrary, and re-load.
