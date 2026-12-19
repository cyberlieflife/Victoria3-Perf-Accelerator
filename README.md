# Victoria 3 Performance Accelerator `v0.3.0` (`1.15.3 x64`)

**English** | [简体中文](README_CN.md)

Native C++20 runtime accelerator for **Victoria 3 `1.15.3` on Windows x64 (Steam)**. It is a `version.dll` proxy plus a plugin and never edits game or mod scripts.

The shipped profile enables only the Windows timer settings and the stable pointer sort replacement. Everything else is optional and off.

## What changed after the 0.2.0 hang

A real launch of the 0.2.0 default profile hung during game initialization on the development machine; the 0.1.x installation was restored afterwards. The exact hook was never isolated, so 0.3.0 removes the 0.2.0-era experimental runtime paths from the build instead of shipping them as opt-in:

- removed the zlib-ng compression bridge and its resolver;
- removed the seven per-task timing hooks (`simulation_compute`);
- removed the `EnterCriticalSection` / `SwitchToThread` lock and yield counter hooks;
- removed the 0.2.0-only task-placement knobs (core-class affinity, hard affinity, normal-thread priority boost, task execution tuning, spill threshold) from the plugin and ini.

The 0.1.x baseline options (worker steering, startup I/O caches, critical-section spin tuning) remain available but ship off. The 0.3.0 binary has not been run inside the game yet.

## Shipped runtime profile (`v0.3.0`)

| Area | Shipped state | Notes |
|---|---|---|
| Simulation compute | **On** | Stable pointer sort replacement with ordered and nearly ordered fast paths |
| Process timer | **On** | 1 ms timer resolution, process execution-speed throttling disabled |
| Worker steering, startup I/O caches, lock spin | Off | 0.1.x options, kept but opt-in |
| Hash lookup rewrite | Off | Experimental, not faster in the offline benchmark |
| Frame pacer yield | Off | Experimental clock-hook yield, opt-in |

## Simulation compute

The replacement targets RVA `0x1079DC0` of the verified 1.15.3 build. It checks the build identity, target prefix, contiguous `begin`/`end` range, `count == end - begin`, `capacity >= count`, the stable flag and a 64 MiB workspace budget. Failed checks call the engine sorter. Only calls with at least 512 elements are eligible.

Keys are 32-bit values at object offset `0x18`. The production path scans the keys once and records `changed_bits` and adjacent key descents.

1. **Ordered fast path.** No descent means the keys are non-decreasing; the array already is the stable sorted result and returns at once.
2. **Nearly ordered fast path.** When `count <= 65536` and descents are at most `count / 32 + 1`, a budgeted stable insertion pass (at most `2 * count` element moves) finishes the sort. If the budget is exceeded the partial permutation is kept, keys are rebuilt and the radix path continues. Equal keys never move relative to each other.
3. **Radix path.** Other inputs use a stable three-pass 11-bit LSD radix sort that skips unchanged segments, carries keys only on prefix passes and writes the last pass directly into the caller array when three passes are needed.

## Experimental switches (default off)

- `hash_lookup = 1` replaces the 16-bit FNV lookup at RVA `0x850830` with an equivalent C++ rewrite (same probe limits, sentinel fallback, default slot). Offline differential tests compare it against the original function mapped from the 1.15.3 image. The microbenchmark shows it is not faster than the original, so it is not recommended for play.
- `frame_pacer_yield_interval = N` (N > 0) hooks the clock conversion at RVA `0x682060`. Only when the caller is the frame-limiter spin loop (return address RVA `0x37C0BEC`) every Nth clock read calls `SwitchToThread`. It trades spin CPU for scheduler yields; not yet measured in-game.
- `stable_sort_telemetry = 1` records per-call sort counters.

## Install

Requirements: Victoria 3 Steam 1.15.3 Windows x64, Windows 10 or 11 x64. Host identity: image size `0x612F000`, timestamp `0x6B0D428D`, checksum `0x05FCB40A`. Unknown builds load the proxy but no internal hooks activate.

1. Exit Victoria 3.
2. Back up any existing `version.dll` under `Victoria 3\binaries`.
3. Extract `Victoria3-Perf-Accelerator-v0.3.0-win64.zip` so that `version.dll` and `plugins\` are under `binaries`.
4. Start the game normally.

Uninstall by removing `binaries\plugins\vic3_perf_accel.dll` and restoring the backed-up `version.dll`.

## Configuration

`plugins\vic3_perf_accel.ini` is UTF-8 without BOM. The shipped file is `config/vic3_perf_accel.ini`:

```ini
[general]
enabled = 1

[process]
timer_resolution = 1
power_throttling = 1
main_thread_p_core = 0
main_thread_above_normal = 0
steer_worker_threads = 0
worker_thread_cap = 0
normal_task_threads = 0
low_priority_task_threads = 0
compact_task_groups_per_core = 0
lower_background_priority = 0
critical_section_spin_count = 0

[loading]
file_attribute_cache = 0
startup_window_sec = 180
cache_ttl_ms = 5000
max_cache_entries = 100000
sequential_read_hint = 0
directory_miss_cache = 0
directory_listing_cache = 0
max_directory_entries_per_listing = 8192
max_cached_directory_entries = 32768
large_fetch_hint = 0
extra_root_1 =
extra_root_2 =

[simulation]
stable_sort = 1
stable_sort_telemetry = 0
hash_lookup = 0
frame_pacer_yield_interval = 0
```

`[general] enabled = 0` bypasses the plugin entirely; `stable_sort = 0` keeps the engine sorter.

## Build and verification

Requires Visual Studio 2022 with the Desktop development with C++ workload.

```bat
build.bat
D:\Python313\python.exe tools\verify_vic3_perf.py
D:\Python313\python.exe tools\package_release.py
```

`build.bat` compiles MinHook, the plugin, proxy, probe and test binaries with MSVC x64 and runs the unit tests, the read-only Victoria 3 executable probes and the proxy-host injection test. `verify_vic3_perf.py` checks the shipped ini, code fallbacks, README version and radix constants.

Evidence recorded for this version: all offline tests pass (sort differential and stability tests including ordered, nearly ordered, duplicate-key, reversed and budget-abort cases; hash lookup equivalence against the mapped original; frame-pacer interval state machine and hook validation). Measured numbers are subsystem measurements only. No same-save OFF/ON game run exists for 0.3.0 and no time-flow speedup is claimed.

The local game installation was restored to its pre-session state; the working tree carries no commit for this version.

## License

MIT for this project. MinHook is BSD 2-Clause. Vendored zlib source directories remain in `third_party` for history and keep their zlib licenses; they are no longer compiled into the plugin.
