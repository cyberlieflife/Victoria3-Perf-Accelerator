# Victoria 3 Perf Accelerator

Native Windows x64 performance acceleration for Victoria 3. Version `0.2.0` targets
Victoria 3 1.15.x and keeps game and save files untouched; internal compute changes
ship as a separate mod.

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
- Directory listing writes reclaim expired entries only when the same query expires
  or the cache reaches its entry budget.
- Basic `FindFirstFileExW` queries use `FIND_FIRST_EX_LARGE_FETCH` during the startup
  window.
- The process requests a 1 ms timer period and disables Windows execution-speed
  throttling.
- Newly initialized engine critical sections receive a bounded 8192-spin
  user-mode budget to absorb short lock handoffs before kernel waits.
- Named normal and low-priority task threads receive separate P-core and E-core
  placement on every SMT lane. Normal task workers use the P-core logic lanes after
  the first, and low-priority workers are capped at `BELOW_NORMAL`.
- Core-class affinity keeps normal task workers on the P-core mask and low-priority
  workers on the E-core mask, while Windows retains freedom to schedule within each
  class.
- Scheduler totals report tracked task workers, cumulative CPU time, and average CPU
  time per tracked worker.
- Normal task affinity excludes the P-core lane reserved for the main thread, so worker
  expansion cannot reclaim the simulation thread's lane through the class mask.
- Each named task worker disables Windows execution-speed throttling for its own thread.
- Optional single-lane affinity and normal-worker priority elevation are available for
  controlled benchmark runs.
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
- ANSI `GetFileAttributesA` and `CreateFileA` paths reuse the same startup caches and
  sequential-read hint only when a lossless ANSI-to-Unicode conversion is possible.
- Cached directory enumerations keep only the metadata and `MAX_PATH` names needed for
  replay, avoiding the two fixed long-name arrays carried by every `WIN32_FIND_DATAW`.
- An internal stable pointer-sort hook is validated against the Victoria 3 1.15.3
  sorter. It uses a three-pass 11-bit LSD radix sort only for contiguous arrays of at
  least 512 elements and falls back to the original function for every other case.
  Smaller arrays stay on the engine's 32-element insertion and merge path, which wins
  through 256 elements in the offline comparison.
- Offline tests cover PE parsing, byte-pattern scanning, proxy forwarding, plugin loading,
  directory cache correctness, cached enumerations, telemetry, and the complete
  `version.dll` export set. Compression tests generate zlib-ng streams and verify them
  with the original zlib 1.2.11. On machines with a local Victoria 3 save, the test
  also decodes its real `gamestate` and verifies a complete zlib-ng round trip.

Engine-internal patches remain fail closed. Victoria 3 functions must be resolved and
validated independently before they can be used safely.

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
placement when set above zero. `core_class_affinity` keeps task workers within their
P/E class. `normal_task_spill_threshold` limits normal steering when set above zero.
`hard_affinity` pins a worker to its selected lane, and
`normal_thread_above_normal` raises normal-worker priority for benchmark runs.
`[telemetry] sync_counters = 1` enables the default-off
atomic counters for critical-section entries and thread yields. The zlib-ng path requires
`canary = 1`, accepts compression streams whose level matches `canary_level`, and
accepts validated zlib 1.2.11 decompression streams. `bridge_deflate` and
`bridge_inflate` limit the canary bridge by direction.

`[simulation] stable_sort = 1` enables the stable pointer-sort replacement.
`stable_sort_telemetry = 1` enables per-call sort counters and telemetry exports.
`[simulation] compute_timing = 1` records the validated simulation task timings without
changing their results. `tools\ticktask_report.py --compute-dump` joins the task timing
CSV with the plugin dump and reports calls, accumulated hook time, and the longest call.
Set `stable_sort = 0` to keep the original sorter.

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

Use `--frames` to report median, p95, p99, and the slowest frame totals:

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --frames
```

Find fixed state-region traversal candidates in Victoria 3 script:

```bat
D:\Python313\python.exe tools\scan_state_region_checks.py "D:\Steam\steamapps\common\Victoria 3\game\common" --context ai_strategies
```

Build the optional AI strategy compute optimizer into a separate mod directory:

```bat
D:\Python313\python.exe tools\build_ai_trial.py "D:\Steam\steamapps\common\Victoria 3" work\v3pa_ai_compute
D:\Python313\python.exe tools\verify_vic3_script.py work\v3pa_ai_compute
```

The generated directory includes `optimization_report.txt` with the exact
replacement count and patched files.

Verify that the documented simulation tuning still matches the source:

```bat
D:\Python313\python.exe tools\verify_vic3_perf.py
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

Version 0.2.0 makes AI strategy compute the primary simulation-speed path. The
optional V3PA AI Compute Optimizer replaces 14 repeated country-state traversal
checks with direct state-region lookups in `00_default_strategy.txt` and
`02_diplomatic_strategies.txt`. Worker affinity, CPU-time telemetry, task-thread
throttling control, ANSI file API coverage, startup metadata caching, and the
direction-selectable zlib-ng canary bridge remain supporting changes. Compacting
directory cache entries reduces loading-window memory pressure. The stable pointer sort
uses the engine sorter below 512 elements and the faster radix path above that boundary.
The repository does not publish a simulation-speed multiplier without a
controlled OFF/ON run on the same save, game speed, and hardware.

## Roadmap

- Validated Victoria 3 engine signatures for PhysFS and scripting internals
- Live Victoria 3 save/load validation for the opt-in zlib bridge
- Reproducible simulation benchmark and TickTask profiling
- Asynchronous local save spool
- Render and script hotspots after profiler-backed evidence
