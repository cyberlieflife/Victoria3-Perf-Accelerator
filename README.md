# Victoria 3 Perf Accelerator

Native Windows x64 performance acceleration for Victoria 3. The current release targets
Victoria 3 1.15.x and keeps game files and save files untouched.

## Current Features

- A transparent `version.dll` proxy loads `plugins\vic3_perf_accel.dll` only inside
  `victoria3.exe` and forwards all 17 system `version.dll` exports.
- A fail-closed plugin validates the host executable name and AMD64 PE image before
  enabling any performance feature.
- Startup file metadata caching reduces repeated `GetFileAttributesExW` probes inside
  the game, user mod, and Steam Workshop roots.
- Read-only `CreateFileW` calls receive `FILE_FLAG_SEQUENTIAL_SCAN` during the startup
  window.
- Repeated failed `FindFirstFileW` and `FindFirstFileExW` probes are cached without
  retaining successful enumeration handles.
- Complete `FindFirstFileW` and `FindFirstFileExW` traversals are replayed from an
  in-memory directory index on repeated startup scans.
- Basic `FindFirstFileExW` queries use `FIND_FIRST_EX_LARGE_FETCH` during the startup
  window.
- The process requests a 1 ms timer period, disables Windows execution-speed throttling,
  and steers the game's main thread to the highest-efficiency CPU core.
- `vic3_probe.exe` reports the installed Victoria 3 build, engine branch, imports, and PE
  identity without modifying the executable.
- `vic3_probe.exe --zlib` resolves static zlib 1.2.11 compression and decompression
  functions against
  validated `.pdata` function boundaries.
- An optional zlib bridge can route validated level `1` compression and decompression
  streams through zlib-ng 2.3.3 without changing save formats. It remains disabled by
  default until a live Victoria 3 save/load round trip is verified.
- Offline tests cover PE parsing, byte-pattern scanning, proxy forwarding, plugin loading,
  directory cache correctness, cached enumerations, telemetry, and the complete
  `version.dll` export set. Compression tests generate zlib-ng streams and verify them
  with the original zlib 1.2.11. On machines with a local Victoria 3 save, the test
  also decodes its real `gamestate` and verifies a complete zlib-ng round trip.

Engine-internal patches remain opt-in and fail closed. Victoria 3 functions must be
resolved and validated independently before they can be used safely.

## Build

Requirements:

- Windows x64
- Visual Studio 2022 with the MSVC x64 workload

Run:

```bat
build.bat
```

Artifacts are written to `dist`.

## Install

1. Exit Victoria 3.
2. Back up the existing copy of `D:\Steam\steamapps\common\Victoria 3\version.dll`
   if present.
3. Copy `dist\version.dll` to the Victoria 3 root directory.
4. Copy the `dist\plugins` directory to the Victoria 3 root directory.
5. Launch Victoria 3 and inspect `plugins\vic3_perf_accel.log`.

A successful load ends with:

```text
[READY] Victoria 3 Perf Accelerator active
```

To stop using the accelerator, remove `version.dll` and `plugins\vic3_perf_accel.dll`.
Restore the backed-up `version.dll` when the installation replaced a third-party proxy.

## Configuration

`plugins\vic3_perf_accel.ini` controls every feature. Set `enabled = 0` for a complete
runtime bypass. File metadata caching and sequential read hints end automatically after
the startup window. Compression observation is controlled by
`[compression] observe`. The zlib-ng path requires `canary = 1`, accepts compression
streams whose level matches `canary_level`, and accepts validated zlib 1.2.11
decompression streams.

## Verification

```bat
dist\vic3_perf_tests.exe
dist\vic3_probe.exe
```

The integration test host is intentionally named `victoria3.exe`:

```bat
dist\victoria3.exe
```

It loads the local proxy, verifies system version API forwarding, exercises the hooked
file APIs, validates hit counters through `Vic3PerfGetTelemetry`, and waits for the
accelerator log to report `READY`.

## Roadmap

- Validated Victoria 3 engine signatures for PhysFS and scripting internals
- Live Victoria 3 save/load validation for the opt-in zlib bridge
- Task manager and deterministic parallel scheduling hooks
- Asynchronous local save spool
- Render and script hotspots after profiler-backed evidence
