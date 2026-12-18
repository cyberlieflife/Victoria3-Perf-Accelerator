# Victoria 3 Performance Accelerator `v0.2.0` (`1.15.3 x64`)

**English** | [简体中文](README_CN.md)

[![Build & Test](https://img.shields.io/badge/Build%20%26%20Test-offline%20green-brightgreen)]()
[![Victoria 3 Version](https://img.shields.io/badge/Victoria%203-Steam%201.15.3%20x64-blue)](#installation)
[![Semantics](https://img.shields.io/badge/Semantics-bit--exact%20sort-orange)](#correctness-and-safety-verification)
[![License](https://img.shields.io/badge/License-MIT-yellow)](LICENSE)

A native Windows x64 C++20 performance plugin for **Victoria 3 `1.15.3` (Windows x64 / Steam)**.

This project follows the same native runtime direction as the HOI4, EU4, and Stellaris accelerators, but its current validated scope is narrower. It targets a measured engine sort boundary, repeated startup file queries, directory enumeration, task placement, execution-speed throttling, and the validated zlib compression boundary. It does not claim a game-speed multiplier that has not been measured.

The implementation keeps these constraints:

- Does not modify any base-game or mod `.txt` script files.
- Does not skip simulation ticks or simplify AI.
- Does not change the save format, multiplayer checksum, or game rules.
- Keeps every engine hook behind a known-build check and a function-body validation.
- Falls back to the original engine function when an input shape or target check is outside the validated contract.
- Keeps the optional AI optimizer as a separate generated mod, outside the runtime plugin.

---

## Runtime profile (`v0.2.0`)

The shipped INI enables every independent performance path, including profiling counters that add a small amount of hot-path work. The CPU topology limits remain adaptive instead of hardcoded.

| Subsystem | Active path | Validated evidence | Game-speed status |
|---|---|---|---|
| Simulation compute | Stable pointer sort with a three-pass 11-bit LSD radix for contiguous arrays of at least 512 elements | Differential sort tests up to 16,384 elements; native hook and range checks | Offline speedup only |
| Simulation tasks | Timing for seven validated 1.15.3 task functions | Function-range locks, .pdata boundaries, automatic call-target report | Instrumentation, not a claimed speedup |
| CPU placement | P/E task classes, reserved main P lane, normal priority, hard affinity | Topology tests, proxy-host injection, scheduler counters | In-game A/B still pending |
| Windows execution | Execution-speed throttling disabled for process and task workers | Proxy-host telemetry | In-game A/B still pending |
| Startup I/O | Attribute cache, miss cache, listing replay, sequential and large-fetch hints | Cache correctness, enumeration replay, API forwarding tests | Loading-window optimization |
| Compression | zlib-ng bridge for validated level-1 deflate and inflate | Plaintext and Adler-32 parity against zlib 1.2.11; real-state round trip when present | Live save/load A/B pending |
| Lock handoff | 8192-spin critical-section initialization budget | Hook tests and proxy-host counters | In-game A/B still pending |
| Telemetry | Sort, startup I/O, lock, and yield counters batch in thread-local blocks before merging. | Multi-thread aggregation tests | Lower hot-path contention |

This table prevents microbenchmarks and offline tests from being presented as a controlled simulation result. The official project does not publish an OFF/ON multiplier until the same save, speed, mod list, and hardware produce matching TickTask exports.

---

## Complete optimization catalog (`v0.2.0`)

### 1. Simulation compute and task telemetry

1. **Validated stable pointer sort replacement**
   - **Victoria 3 limitation**: the native pointer sorter uses a 32-element insertion and merge path. Large political, economic, or AI containers can reorder the same pointer ranges repeatedly during simulation updates.
   - **Implementation**: replaces the validated sorter at RVA `0x1079DC0` with a stable LSD radix path. A chain scan stages 32-bit keys, skips arrays whose keys all match, skips unchanged radix segments, and processes only the active 11-bit segments. The final pass carries pointers without staging a key array because no later pass reads it. A reusable third pointer buffer lets a full three-pass sort finish without a final copy. The 64 MiB budget includes pointer scratch, key scratch, and the segment table. Arrays below 512 elements, non-contiguous layouts, failed prefix checks, and calls over the workspace budget use the original engine function.
   - **Verification**: differential tests compare the result with `std::stable_sort`. The benchmark covers duplicate-heavy, low-bit, random 32-bit, and engine-sized distributions. The offline crossover is 512 elements; the 256-element and smaller engine path remains in place.

2. **Seven-task simulation timing**
   - **Victoria 3 limitation**: the stock TickTask export groups work into large engine tasks and cannot show whether an internal replacement changes each validated task.
   - **Implementation**: installs timing detours for `RecalculateModifierNodes`, `UpdatePopGrowth`, `UpdateEmployment`, `ProcessEconomicMigration`, `UpdateWorldMarket`, `PrepareNavyAIData`, and `UpdateAI`.
   - **Safety**: every target is checked against the exact PE timestamp, image size, checksum, and `.pdata` range. A different build leaves all timing hooks disabled.
   - **Output**: `plugins\vic3_compute_timings.csv` records calls, total nanoseconds, and the longest call per task.

3. **TickTask diagnostics**
   - **Victoria 3 limitation**: task time, gamestate hold time, frame cadence, and conflict pairs are exported in a flat CSV without a common report view.
   - **Implementation**: `tools\ticktask_report.py` reports task hotspots, frame percentiles, same-frame overlaps, baseline/candidate comparisons, automatic thresholds, and the task-level plugin timing.
   - **Contract**: `lock_ms` is the longest gamestate hold recorded by each task. It is not lock wait time. A comparison is rejected when per-frame task counts differ.

### 2. Task placement and execution state

4. **Hybrid P/E task class placement**
   - **Victoria 3 limitation**: engine task workers can cross performance and efficiency cores during bursty simulation jobs. Oversubscription also hides the cost of placing low-priority work on the same latency-sensitive lanes.
   - **Implementation**: separates normal and low-priority worker budgets, places them into the corresponding core class, reserves the first performance lane for the main simulation thread, and caps discovery at the actual logical topology.
   - **Default scope**: normal workers use the P-core class; background workers use the E-core class. `compact_task_groups_per_core` remains `0` because sharing physical P cores can reduce total throughput.

5. **Single-lane affinity and normal priority**
   - **Victoria 3 limitation**: a class mask still lets Windows move a worker across SMT siblings or physical cores, which adds cache migration during a long simulation burst.
   - **Implementation**: the default profile pins each named task worker to one logical lane after classification and raises normal task workers to above-normal priority. Set `hard_affinity = 0` or `normal_thread_above_normal = 0` for comparison runs.
   - **Safety**: thread placement only runs after Victoria 3 names the worker with a recognized task pattern.

6. **Execution-speed and timer controls**
   - **Victoria 3 limitation**: Windows can throttle native workers during long background work.
   - **Implementation**: disables execution-speed throttling for the process, disables it separately for each named task worker, requests a 1 ms timer period, and initializes engine critical sections with a bounded user-space spin budget.
   - **Scope**: the main simulation thread stays under Windows placement by default. Its affinity and priority are opt-in.

### 3. Startup loading and read-only I/O

7. **Read-only attribute cache**
   - **Victoria 3 limitation**: startup repeatedly probes the same game, user, and workshop paths through `GetFileAttributesExW` and `GetFileAttributesA`.
   - **Implementation**: caches only successful and failed metadata inside approved roots, bounded by TTL and entry limits. ANSI APIs reuse the cache only when conversion to Unicode is lossless.

8. **Directory miss and listing caches**
   - **Victoria 3 limitation**: mod loading repeats failed directory probes and full `FindFirstFile` traversals.
   - **Implementation**: caches failed probes without retaining live handles. Complete read-only enumerations are stored as compact metadata plus `MAX_PATH` names and replayed without two copies of every `WIN32_FIND_DATAW`. Directory keys hash the same case-folded path as their equality check, so differently cased paths reach the same cache entry. Expired records are reclaimed when the same key expires or a cache budget is reached.

9. **Sequential and large-fetch hints**
   - **Victoria 3 limitation**: read-only startup files lack access-pattern hints, and basic directory scans fetch entries in small batches.
   - **Implementation**: adds `FILE_FLAG_SEQUENTIAL_SCAN` to eligible read-only files and `FIND_FIRST_EX_LARGE_FETCH` to basic directory queries.
   - **Boundary**: the startup window defaults to 180 seconds. After this window, loading hooks become direct pass-throughs.

### 4. Compression bridge and native safety

10. **zlib-ng compression bridge**
    - **Victoria 3 limitation**: the game links a static zlib 1.2.11 implementation for compressed streams and save payloads.
    - **Implementation**: resolves eight zlib functions from unique `.pdata` ranges and routes validated level-1 deflate streams and compatible inflate streams through zlib-ng 2.3.3. A thread-local hit keeps consecutive calls to the same stream off the global adapter mutex; resets and ends still update the shared table. Other levels remain native.
    - **Verification**: compressed output is decoded by the original zlib 1.2.11. Plaintext and Adler-32 must match. The level-1 stream also survives `deflateReset` and reuses the cached native adapter. When a local Victoria 3 `gamestate` exists, the tests perform a complete round trip.

11. **Fail-closed `version.dll` proxy**
    - **Implementation**: forwards all 17 system `version.dll` exports and loads the accelerator only in a host named `victoria3.exe`.
    - **Validation**: rejects unsupported machine types, images, function prefixes, and mismatched `.pdata` ranges before enabling hooks.

12. **Read-only scope guard**
    - **Implementation**: limits VFS hooks to game, user-data, host, workshop, and explicitly configured roots.
    - **Safety**: successful enumeration handles are not retained. Cache hits require read-only requests. The plugin never writes game or mod `.txt` files.

---

## Installation

### Requirements

- **Victoria 3 Steam `1.15.3` (Windows x64)**
- Windows 10 or Windows 11 x64
- Visual Studio 2022 with the MSVC x64 workload when building from source

The current engine hooks validate these host values:

```text
image_size = 0x612F000
timestamp  = 0x6B0D428D
checksum   = 0x05FCB40A
```

An updated Victoria 3 executable can still load the proxy, but internal hooks remain inactive until the new build receives independent validation.

### Steps

1. Exit Victoria 3.
2. Download `Victoria3-Perf-Accelerator-v0.2.0-win64.zip` from [GitHub Releases](https://github.com/cyberlieflife/Victoria3-Perf-Accelerator/releases).
3. Open the game's `binaries` directory:

   ```text
   D:\Steam\steamapps\common\Victoria 3\binaries
   ```

4. Back up an existing `version.dll`.
5. Extract the package with this layout:

   ```text
   Victoria 3/
   └── binaries/
       ├── victoria3.exe
       ├── version.dll
       └── plugins/
           ├── vic3_perf_accel.dll
           └── vic3_perf_accel.ini
   ```

6. Launch Victoria 3 normally.
7. Open `binaries\plugins\vic3_perf_accel.log`. A successful load ends with:

   ```text
   [READY] Victoria 3 Perf Accelerator active
   ```

If another loader already owns `version.dll`, keep it and copy only the `plugins` directory. That loader must forward the normal `version.dll` exports.

### Uninstall

1. Exit Victoria 3.
2. Remove `binaries\plugins\vic3_perf_accel.dll`.
3. Restore the backed-up `version.dll`.
4. Remove `vic3_perf_accel.ini` and the plugin directory when they are no longer needed.

---

## Configuration

The profile is `plugins\vic3_perf_accel.ini`. Save it as UTF-8 without BOM. Every performance-path toggle is enabled in the shipped profile.

To disable the complete accelerator:

```ini
[general]
enabled = 0
```

### Process

```ini
[process]
timer_resolution = 1
power_throttling = 1
steer_worker_threads = 1
core_class_affinity = 1
hard_affinity = 1
normal_thread_above_normal = 1
tune_task_execution = 1
lower_background_priority = 1
critical_section_spin_count = 8192
```

The value `worker_thread_cap = 0` derives the worker budget from the CPU topology. `normal_task_threads = 0` and `low_priority_task_threads = 0` do the same for each class. `compact_task_groups_per_core = 0` keeps workers spread across physical P cores. `main_thread_p_core = 0` and `main_thread_above_normal = 0` leave the main simulation thread under Windows placement.

For a controlled comparison, disable the worker-placement layer together:

```ini
steer_worker_threads = 0
core_class_affinity = 0
hard_affinity = 0
normal_thread_above_normal = 0
tune_task_execution = 0
```

### Loading

```ini
[loading]
file_attribute_cache = 1
startup_window_sec = 180
cache_ttl_ms = 5000
max_cache_entries = 100000
sequential_read_hint = 1
directory_miss_cache = 1
directory_listing_cache = 1
max_directory_entries_per_listing = 8192
max_cached_directory_entries = 32768
large_fetch_hint = 1
extra_root_1 =
extra_root_2 =
```

`extra_root_1` and `extra_root_2` accept one explicit read-only mod root. Cached failed probes use the same approved-root check as successful metadata.

### Compression

```ini
[compression]
observe = 1
canary = 1
canary_level = 1
bridge_deflate = 1
bridge_inflate = 1
```

`observe = 1` records the zlib bridge activity. `canary = 1` enables the replacement for verified streams. `bridge_deflate` and `bridge_inflate` can disable one direction independently.

### Simulation

```ini
[simulation]
compute_timing = 1
stable_sort = 1
stable_sort_telemetry = 1
```

`stable_sort = 0` keeps the native sorter. `compute_timing = 1` and `stable_sort_telemetry = 1` record measurements. Sort counters stay thread-local and merge in batches.

### Telemetry

```ini
[telemetry]
sync_counters = 1
```

`sync_counters = 1` records critical-section entries, thread yields, and startup I/O counters. These counters stay thread-local and merge in batches.

---

## Building from source

Requirements:

- Windows x64
- Visual Studio 2022 with the **Desktop development with C++** workload

From the repository root, run:

```bat
build.bat
```

The script builds the proxy, plugin, probe, test host, and test suite, then runs the offline validators. The deliverables are written to:

```text
dist\version.dll
dist\plugins\vic3_perf_accel.dll
dist\plugins\vic3_perf_accel.ini
dist\vic3_probe.exe
dist\vic3_perf_tests.exe
```

Create the release archive:

```bat
D:\Python313\python.exe tools\package_release.py
```

The archive is written to `dist\Victoria3-Perf-Accelerator-v0.2.0-win64.zip`.

---

## Correctness and safety verification

### Offline binary and runtime gates

```bat
dist\vic3_probe.exe --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --simulation
dist\vic3_probe.exe --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --zlib
D:\Python313\python.exe tools\verify_vic3_perf.py
```

The local suites cover:

- the full 17-export `version.dll` proxy;
- PE identity, `.pdata` ranges, relative call targets, and pattern scanning;
- task target ranges for all seven validated simulation functions;
- task timing forwarding with timing enabled, disabled, and toggled across threads;
- stable radix sort equivalence, stability, pass selection, and workspace limits;
- startup metadata, miss, listing, and enumeration replay behavior;
- zlib-ng plaintext and Adler-32 parity;
- proxy-host injection and telemetry exports.

### Simulation comparison

No simulation-speed percentage is claimed without controlled OFF/ON evidence. Use the same save, speed, mod list, and hardware.

1. Run with `[general] enabled = 0` for a fixed number of months.
2. Export `ticktask_timings.csv`.
3. Run the same save with the shipped profile for the same number of months.
4. Export a second `ticktask_timings.csv`.
5. Compare matching runs:

   ```bat
   D:\Python313\python.exe tools\ticktask_report.py baseline.csv --compare candidate.csv --frames --hotspots
   ```

The comparison rejects files whose per-frame task counts do not match. `lock_ms` is the sum of the longest gamestate hold per task, not lock wait time.

To inspect the plugin's seven task timings:

```bat
D:\Python313\python.exe tools\ticktask_report.py ticktask_timings.csv --compute-dump plugins\vic3_compute_timings.csv
```

### Existing measurements

| Measurement | Range or dataset | Result | Use |
|---|---|---:|---|
| Radix crossover, duplicate-heavy | 512–16,384 pointers | Faster above 512 in the offline benchmark | Supports the production threshold |
| Radix crossover, random 32-bit | 512–16,384 pointers | Faster above 512 in the offline benchmark | Supports the production threshold |
| Three-buffer random 32-bit | 16,384 pointers | Faster in repeated local runs without a final full-array copy | Supports the full-pass path |
| Engine-sized sorter | 32–512 pointers | Native path retained below 512 | Documents the fallback boundary |
| zlib repetitive level 1 | Captured from the repository test suite | Faster in repeated local runs; exact rate varies by run | Compression-only evidence |
| zlib mixed level 1 | Captured from the repository test suite | Faster in repeated local runs; exact rate varies by run | Compression-only evidence |
| Live game simulation | Not yet recorded | No speedup claim | Requires same-save A/B |

These measurements are subsystem evidence. They are not a simulation-speed percentage.

---

## Troubleshooting

| Symptom | Action |
|---|---|
| No `vic3_perf_accel.log` | Confirm `version.dll` and `plugins` are under the `binaries` directory. |
| `host is not victoria3.exe` | Remove the proxy from other executables and install it under Victoria 3 only. |
| Internal hooks are inactive | Check the PE identity and validated build. The plugin fails closed on an unknown build. |
| Startup hook writes no `vfs root=` lines | Check the loading-window configuration and approved roots. |
| `simulation sort=0` | Check the target prefix and game version. The native sorter remains active. |
| No `ticktask_timings.csv` | Enable Victoria 3's TickTask timing export. The plugin cannot create a missing game export. |
| Compression bridge remains unresolved | Check the `compression mode=... resolved=... installed=...` log line. |
| Game update broke the plugin | Keep the proxy for startup features or remove it until the new executable is validated. |

---

## Compatibility and license

The current engine contracts are validated for Victoria 3 `1.15.3` Windows x64. The AI script optimizer under `tools\build_ai_trial.py` creates a separate mod directory and is not installed by the runtime plugin.

This project is licensed under the [MIT License](LICENSE). Bundled third-party code retains its own license: MinHook uses BSD 2-Clause, while zlib 1.2.11 and zlib-ng use the zlib License.
