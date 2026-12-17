# ASR transport regressions

These tests do not record audio and do not call a paid/remote ASR service.

- `asr_protocol.cpp`: portable parser and memory-budget checks; malformed JSON,
  truncated frames, inconsistent final sequence, server errors, gzip corruption
  and decompression limits cannot turn into successful recognition.
- `asr_transport.cpp`: the production client linked to local WinHTTP fakes. Covers
  final versus partial results, HTTP and async errors, connect/send/read/final
  deadlines, concurrent finish/cancel, repeated startup cancellation, inline
  callbacks, delayed `HANDLE_CLOSING`, callback exceptions and bounded audio.
  This fake target currently requires MinGW's `_WINHTTP_INTERNAL_` define and
  must **not** link `winhttp`.
- `asr_winhttp_abort.cpp`: real Windows WinHTTP against a loopback TCP listener
  that never completes TLS. Verifies timeout and prompt cancellation/closure of
  a real pending async request. No HTTP request or credential reaches a server.
  Link this target to `winhttp` and `ws2_32`.

All C++ targets require C++17, nlohmann_json and zlib. Windows targets use
`UNICODE`, `_UNICODE`, `WIN32_LEAN_AND_MEAN`, `NOMINMAX`,
`_WIN32_WINNT=0x0A00`, and `WINVER=0x0A00`. The two transport tests also compile
`src/asr/doubao_asr_client.cpp`. They use ordinary `main`, not `wWinMain`.

Portable test example (Linux with system zlib and an existing dependency tree):

```sh
/usr/bin/g++ -std=c++17 -Isrc \
  -Iout/x64/_deps/nlohmann_json-src/single_include \
  tests/asr_protocol.cpp -lz -o /tmp/voice-tsf-asr-protocol-tests
/tmp/voice-tsf-asr-protocol-tests
```

Windows test executables have been run successfully from WSL interop. Use an
external 30-second process timeout for a transport-test invocation to detect a
regression that deadlocks teardown.

## Client contract

`Start` starts one session. `Ready` means the WebSocket is upgraded and the
initial request was sent. `RequestFinish` and `RequestCancel` do not join.
`Finish`, `Cancel`, and destruction join and belong on the coordinator/cleanup
worker after the audio producer has stopped. Calls must not outlive the client.
A receive callback must only publish a snapshot; it must not wait for TSF/UI.
Callback exceptions become a failed session.

`Finished` indicates teardown is complete. `Succeeded` requires a valid final
response following the final audio marker. `Finish` returns an empty string for
any failure/cancellation; `LatestSnapshot` retains partial text for a draft, and
`LastError` explains failures. A valid empty final is a no-speech result for the
coordinator to handle. Explicit user cancellation has no synthetic error.

WinHTTP handles are created with `WINHTTP_FLAG_ASYNC`. Calls that start an I/O
operation and calls that close its handle share an API mutex. Status callbacks
use a different mutex and may run inline. Buffers and shared callback contexts
remain alive until completion or the final `HANDLE_CLOSING` notification. Do
not replace this with cross-thread closure of synchronous WinHTTP handles.

Timeout values are milliseconds: `connect_timeout_ms=10000`,
`send_timeout_ms=10000`, `receive_timeout_ms=30000`, `final_timeout_ms=20000`.
The final timeout starts at `RequestFinish` and covers both queue drainage and
final response. Protocol fragmentation cannot extend the response deadline.

`max_audio_queue_ms=10000` bounds streaming audio not yet sent, including
in-flight audio. Overflow aborts the session; it never silently drops samples.
The optional whole-recording pass sets runtime-only `buffered_audio_input=true`
and uses `max_whole_session_seconds=300` to bound total submitted audio. The
coordinator must apply the same bound while recording and avoid a whole-recording
buffer altogether when `whole_session_final=false`.

`enable_history_context=true` is read from `[doubao]`; the coordinator owns
selection of short same-application context. Existing API keys, endpoint,
ITN/punctuation/DDC and platform table settings remain supported. Tests use
synthetic local values only and never read the user's config file.

Official WinHTTP lifecycle references checked 2026-10-18:

- https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpclosehandle
- https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketreceive
- https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpwebsocketcompleteupgrade
