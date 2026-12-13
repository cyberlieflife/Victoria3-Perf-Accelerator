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
- The process requests a 1 ms timer period and disables Windows execution-speed
  throttling.
- Newly initialized engine critical sections receive a bounded 8192-spin
  user-mode budget to absorb short lock handoffs before kernel waits.
- Named normal and low-priority task threads receive separate P-core and E-core
  placement on every SMT lane. Normal task workers use the P-core logic lanes after
  the first, and low-priority workers are capped at `BELOW_NORMAL`.
- An opt-in compact task-group placement can keep sibling workers on the same
  physical P core before rotating to the next core.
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
2. Back up the existing copy of
   `D:\Steam\steamapps\common\Victoria 3\binaries\version.dll` if present.
3. Copy `dist\version.dll` to `D:\Steam\steamapps\common\Victoria 3\binaries`.
4. Copy the `dist\plugins` directory to `D:\Steam\steamapps\common\Victoria 3\binaries`.
5. Launch Victoria 3 and inspect `binaries\plugins\vic3_perf_accel.log`.

A successful load ends with:

```text
[READY] Victoria 3 Perf Accelerator active
```

To stop using the accelerator, remove `binaries\version.dll` and
`binaries\plugins\vic3_perf_accel.dll`.
Restore the backed-up `version.dll` when the installation replaced a third-party proxy.

## Configuration

`plugins\vic3_perf_accel.ini` controls every feature. Set `enabled = 0` for a complete
runtime bypass. File metadata caching and sequential read hints end automatically after
the startup window. Compression observation is controlled by
`[compression] observe`. Task-thread placement is controlled by
`[process] steer_worker_threads`, `worker_thread_cap`, `normal_task_threads`, and
`low_priority_task_threads`. `compact_task_groups_per_core` enables compact task
placement when set above zero. `[telemetry] sync_counters = 1` enables the default-off
atomic counters for critical-section entries and thread yields. The zlib-ng path requires
`canary = 1`, accepts compression streams whose level matches `canary_level`, and
accepts validated zlib 1.2.11 decompression streams.

`[process] critical_section_spin_count` controls the initialization-time spin budget.
The default is `8192`; `0` preserves the Windows default.

## Verification

```bat
dist\vic3_perf_tests.exe
dist\vic3_probe.exe
```

When Victoria 3 has exported `ticktask_timings.csv`, summarize the real
simulation hotspots and lock time without launching the game:

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv
```

For an automated regression check, use `--check`. It fails when lock share or the
largest task exceeds the default budget (`95%` and `20%`):

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --check
```

Use `--hotspots` to rank tasks by cumulative execution time and show their frame cadence.
`lock_ms` sums the longest gamestate hold in each record. It does not measure wait time.

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --hotspots
```

For same-frame TickTask conflict pairs, use `--conflicts`:

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --conflicts
```

To compare a baseline and a candidate export, use `--compare`:

```bat
D:\Python313\python.exe tools\ticktask_report.py baseline.csv --compare candidate.csv
```

The integration test host is intentionally named `victoria3.exe`:

```bat
dist\victoria3.exe
```

It loads the local proxy, verifies system version API forwarding, exercises the hooked
file APIs, validates hit counters through `Vic3PerfGetTelemetry`, verifies task-thread
placement telemetry through scalar scheduler exports, and waits for the accelerator log
to report `READY`.

## Performance Scope

Version 0.1.3 adds Victoria 3 1.15.3 simulation-task validation, aligned
TickTask comparisons, clearer hotspot ranking, faster read-only directory
enumeration, an optional Ethiopian AI region-trigger trial, and hybrid-core
task placement that covers every P/E logical lane. The repository does not
publish a simulation-speed multiplier without a controlled OFF/ON run on the
same save, game speed, and hardware.

## Roadmap

- Validated Victoria 3 engine signatures for PhysFS and scripting internals
- Live Victoria 3 save/load validation for the opt-in zlib bridge
- Reproducible simulation benchmark and TickTask profiling
- Asynchronous local save spool
- Render and script hotspots after profiler-backed evidence
