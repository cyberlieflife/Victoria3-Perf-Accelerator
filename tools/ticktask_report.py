"""Summarize Victoria 3 TickTask timing exports without external dependencies."""

from __future__ import annotations

import argparse
import csv
from collections import defaultdict
from pathlib import Path


def percentile(values: list[int], fraction: float) -> int:
    ordered = sorted(values)
    return ordered[int(fraction * (len(ordered) - 1))]


def percent(part: int, whole: int) -> float:
    return 100.0 * part / whole if whole else 0.0


def load_report(
    path: Path,
) -> tuple[int, int, dict[str, dict[str, tuple[int, int]]]]:
    frames: dict[str, dict[str, tuple[int, int]]] = defaultdict(dict)
    total_ms = 0
    total_lock = 0
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        required = {"frame", "task", "milliseconds", "calls", "longest_lock"}
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            raise ValueError(f"missing CSV columns: {sorted(required)}")
        for row in reader:
            milliseconds = int(row["milliseconds"])
            lock_ms = int(row["longest_lock"])
            frames[row["frame"]][row["task"]] = (
                milliseconds,
                lock_ms,
            )
            total_ms += milliseconds
            total_lock += lock_ms
    return total_ms, total_lock, frames


def load_frames(path: Path) -> dict[str, dict[str, tuple[int, int]]]:
    return load_report(path)[2]


def overlapping_pairs(
    frames: dict[str, dict[str, tuple[int, int]]], minimum_ms: int
) -> list[tuple[int, int, str, str]]:
    pairs: dict[tuple[str, str], list[int]] = defaultdict(lambda: [0, 0])
    for tasks in frames.values():
        active = sorted(task for task, (milliseconds, _) in tasks.items()
                        if milliseconds >= minimum_ms)
        for left_index, left in enumerate(active):
            for right in active[left_index + 1:]:
                pair = pairs[(left, right)]
                pair[0] += 1
                pair[1] += tasks[left][0] + tasks[right][0]
    return [
        (frames_count, milliseconds, left, right)
        for (left, right), (frames_count, milliseconds) in pairs.items()
    ]


def summarize(path: Path, top: int) -> int:
    samples: dict[str, list[int]] = defaultdict(list)
    locks: dict[str, int] = defaultdict(int)
    frames = set()
    total_ms = 0
    total_lock = 0
    frame_ms: dict[str, int] = defaultdict(int)
    frame_lock: dict[str, int] = defaultdict(int)
    frame_tasks: dict[str, dict[str, tuple[int, int]]] = defaultdict(dict)

    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        required = {"frame", "task", "milliseconds", "calls", "longest_lock"}
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            raise ValueError(f"missing CSV columns: {sorted(required)}")
        for row in reader:
            frame = row["frame"]
            milliseconds = int(row["milliseconds"])
            lock_ms = int(row["longest_lock"])
            task = row["task"]
            samples[task].append(milliseconds)
            locks[task] += lock_ms
            frames.add(frame)
            frame_ms[frame] += milliseconds
            frame_lock[frame] += lock_ms
            frame_tasks[frame][task] = (milliseconds, lock_ms)
            total_ms += milliseconds
            total_lock += lock_ms

    ranked = sorted(
        ((sum(values), task, values) for task, values in samples.items()),
        reverse=True,
    )
    print(
        f"frames={len(frames)} tasks={len(samples)} "
        f"ticktask_ms={total_ms} lock_ms={total_lock} "
        f"lock_share={percent(total_lock, total_ms):.1f}%"
    )
    print("task\ttotal_ms\tshare\tmedian\tp99\tmax\tcalls\tlock_ms\tlock_share")
    for task_total, task, values in ranked[:top]:
        print(
            f"{task}\t{task_total}\t{percent(task_total, total_ms):.1f}%"
            f"\t{percentile(values, 0.5)}\t{percentile(values, 0.99)}"
            f"\t{max(values)}\t{len(values)}\t{locks[task]}"
            f"\t{percent(locks[task], task_total):.1f}%"
        )

    slowest = sorted(
        ((frame_ms[frame], frame, frame_lock[frame]) for frame in frames),
        reverse=True,
    )[:10]
    print("frame\tms\tlock_ms")
    for milliseconds, frame, lock_ms in slowest:
        print(f"{frame}\t{milliseconds}\t{lock_ms}")

    hotspots: dict[str, int] = defaultdict(int)
    for _, frame, _ in slowest:
        for task, (milliseconds, _) in frame_tasks[frame].items():
            hotspots[task] += milliseconds
    print("slowest_frame_hotspots\ttotal_ms")
    for task, milliseconds in sorted(hotspots.items(), key=lambda item: item[1], reverse=True):
        if milliseconds:
            print(f"{task}\t{milliseconds}")
    return 0


def conflict_pairs(path: Path, top: int, minimum_ms: int) -> int:
    _, _, frames = load_report(path)
    ranked = sorted(overlapping_pairs(frames, minimum_ms), reverse=True)
    print("left\tright\tframes\ttotal_ms")
    for frames_count, milliseconds, left, right in ranked[:top]:
        print(f"{left}\t{right}\t{frames_count}\t{milliseconds}")
    return 0


def report_summary(path: Path, minimum_ms: int) -> tuple[int, int, int, int, str, tuple[str, str]]:
    total_ms, total_lock, frames = load_report(path)
    task_totals: dict[str, int] = defaultdict(int)
    for tasks in frames.values():
        for task, (milliseconds, _) in tasks.items():
            task_totals[task] += milliseconds
    top_task_ms, top_task = max(
        ((milliseconds, task) for task, milliseconds in task_totals.items()),
        default=(0, ""),
    )
    pair_frames, pair_ms, left, right = max(
        overlapping_pairs(frames, minimum_ms),
        default=(0, 0, "", ""),
    )
    return total_ms, total_lock, top_task_ms, pair_frames, top_task, (left, right)


def compare_reports(baseline: Path, candidate: Path, minimum_ms: int) -> int:
    baseline_total, baseline_lock, baseline_task, baseline_pairs, baseline_name, baseline_pair = (
        report_summary(baseline, minimum_ms)
    )
    candidate_total, candidate_lock, candidate_task, candidate_pairs, candidate_name, candidate_pair = (
        report_summary(candidate, minimum_ms)
    )
    print("metric\tbaseline\tcandidate\tdelta")
    print(
        f"ticktask_ms\t{baseline_total}\t{candidate_total}"
        f"\t{candidate_total - baseline_total:+d}"
    )
    print(
        f"lock_ms\t{baseline_lock}\t{candidate_lock}"
        f"\t{candidate_lock - baseline_lock:+d}"
    )
    print(
        f"top_task_ms\t{baseline_task}\t{candidate_task}"
        f"\t{candidate_task - baseline_task:+d}"
    )
    print(
        f"top_pair_frames\t{baseline_pairs}\t{candidate_pairs}"
        f"\t{candidate_pairs - baseline_pairs:+d}"
    )
    print(
        f"top_task\t{baseline_name}\t{candidate_name}\t-"
    )
    print(
        f"top_pair\t{baseline_pair[0]}+{baseline_pair[1]}"
        f"\t{candidate_pair[0]}+{candidate_pair[1]}\t-"
    )
    return 0


def check_budget(
    path: Path,
    max_lock_share: float,
    max_task_share: float,
    max_pair_frames: int,
    minimum_ms: int,
) -> int:
    total_ms, total_lock, frames = load_report(path)
    samples: dict[str, list[int]] = defaultdict(list)
    for tasks in frames.values():
        for task, (milliseconds, _) in tasks.items():
            samples[task].append(milliseconds)

    lock_share = percent(total_lock, total_ms)
    task_total, task, values = max(
        ((sum(values), task, values) for task, values in samples.items()),
        default=(0, "", []),
    )
    task_share = percent(task_total, total_ms)
    top_pair_frames, top_pair_ms, left, right = max(
        overlapping_pairs(frames, minimum_ms),
        default=(0, 0, "", ""),
    )
    print(
        f"budget lock_share={lock_share:.1f}% max={max_lock_share:.1f}% "
        f"top_task={task} share={task_share:.1f}% max={max_task_share:.1f}% "
        f"top_pair={left}+{right} frames={top_pair_frames}/{max_pair_frames} "
        f"ms={top_pair_ms}"
    )
    return 0 if (
        lock_share <= max_lock_share
        and task_share <= max_task_share
        and top_pair_frames <= max_pair_frames
    ) else 1


def hotspots(path: Path, top: int) -> int:
    frames: set[str] = set()
    totals: dict[str, int] = defaultdict(int)
    locks: dict[str, int] = defaultdict(int)
    calls: dict[str, int] = defaultdict(int)
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            task = row["task"]
            frames.add(row["frame"])
            totals[task] += int(row["milliseconds"])
            locks[task] += int(row["longest_lock"])
            calls[task] += int(row["calls"])

    # The longest gamestate hold is part of task time, not extra waiting time.
    ranked = sorted(totals, key=lambda task: (-totals[task], task))
    print("task\ttotal_ms\tlock_ms\tlock_share\tcalls\tcadence_frames")
    for task in ranked[:top]:
        cadence = len(frames) / calls[task] if calls[task] else 0.0
        print(
            f"{task}\t{totals[task]}\t{locks[task]}"
            f"\t{percent(locks[task], totals[task]):.1f}%"
            f"\t{calls[task]}\t{cadence:.2f}"
        )
    return 0

def compare_compute(
    baseline: Path,
    candidate: Path,
    compute_dump: Path,
) -> int:
    before, old = simulation_sample(baseline)
    after, new = simulation_sample(candidate)
    if not before or before != after:
        print("Incomparable samples: empty export or different per-frame task calls.")
        return 1

    compute: dict[str, tuple[int, int]] = {}
    with compute_dump.open("r", encoding="utf-8-sig", newline="") as stream:
        required = {"task", "calls", "total_ns", "max_ns"}
        reader = csv.DictReader(stream)
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            raise ValueError(f"missing compute columns: {sorted(required)}")
        for row in reader:
            compute[row["task"]] = (
                int(row["calls"]),
                int(row["total_ns"]),
                int(row["max_ns"]),
            )

    print("task\tbaseline_ms\tcandidate_ms\tdelta_ms\thook_calls\thook_ms\thook_max_ms")
    for task in sorted(old, key=old.get, reverse=True):
        calls, nanoseconds, maximum = compute.get(task, (0, 0, 0))
        print(
            f"{task}\t{old[task]}\t{new[task]}\t{new[task] - old[task]:+d}"
            f"\t{calls}\t{nanoseconds / 1_000_000:.3f}"
            f"\t{maximum / 1_000_000:.3f}"
        )
    return 0


def frame_summary(path: Path, top: int) -> int:
    totals: dict[str, int] = defaultdict(int)
    locks: dict[str, int] = defaultdict(int)
    tasks_per_frame: dict[str, int] = defaultdict(int)
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            frame = row["frame"]
            totals[frame] += int(row["milliseconds"])
            locks[frame] += int(row["longest_lock"])
            tasks_per_frame[frame] += 1

    ordered = sorted(totals.values())
    if not ordered:
        print("frames=0 ticktask_ms=0 median=0 p95=0 p99=0 max=0")
        return 0
    total = sum(ordered)
    print(
        f"frames={len(ordered)} ticktask_ms={total} "
        f"median={percentile(ordered, 0.5)} p95={percentile(ordered, 0.95)} "
        f"p99={percentile(ordered, 0.99)} max={max(ordered)}"
    )
    print("frame\tms\tlock_ms\ttasks")
    for frame, milliseconds in sorted(
        ((frame, milliseconds) for frame, milliseconds in totals.items()),
        key=lambda item: (-item[1], item[0]),
    )[:top]:
        print(f"{frame}\t{milliseconds}\t{locks[frame]}\t{tasks_per_frame[frame]}")
    return 0


def simulation_sample(path: Path):
    # Keep the frame identity so a missing weekly update cannot look like a speedup.
    calls: dict[tuple[int, str], int] = defaultdict(int)
    totals: dict[str, int] = defaultdict(int)
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            task = row["task"]
            calls[int(row["frame"]), task] += int(row["calls"])
            totals[task] += int(row["milliseconds"])
    return calls, totals


def compare_simulation(baseline: Path, candidate: Path) -> int:
    before, old = simulation_sample(baseline)
    after, new = simulation_sample(candidate)
    if not before or before != after:
        print("Incomparable samples: empty export or different per-frame task calls.")
        return 1
    print("task\tbaseline_ms\tcandidate_ms\tdelta_ms")
    for task in sorted(old, key=old.get, reverse=True):
        print(f"{task}\t{old[task]}\t{new[task]}\t{new[task] - old[task]:+d}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("csv", type=Path)
    parser.add_argument("--compare", type=Path)
    parser.add_argument("--compare-simulation", type=Path,
                        help="Compare task times only for matching frame IDs and call counts")
    parser.add_argument("--compute-dump", type=Path,
                        help="Attach plugin hook calls and nanoseconds to a simulation comparison")
    parser.add_argument("--top", type=int, default=20)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--conflicts", action="store_true")
    parser.add_argument("--hotspots", action="store_true")
    parser.add_argument("--frames", action="store_true",
                        help="Rank frames by cumulative task time")
    parser.add_argument("--max-lock-share", type=float, default=95.0)
    parser.add_argument("--max-task-share", type=float, default=20.0)
    parser.add_argument("--max-pair-frames", type=int, default=400)
    parser.add_argument("--minimum-ms", type=int, default=1)
    args = parser.parse_args()
    if args.compute_dump is not None:
        if args.compare_simulation is None:
            parser.error("--compute-dump requires --compare-simulation")
        return compare_compute(args.csv, args.compare_simulation, args.compute_dump)
    if args.compare_simulation is not None:
        return compare_simulation(args.csv, args.compare_simulation)
    if args.compare is not None:
        return compare_reports(args.csv, args.compare, max(0, args.minimum_ms))
    if args.check:
        return check_budget(
            args.csv,
            args.max_lock_share,
            args.max_task_share,
            max(0, args.max_pair_frames),
            max(0, args.minimum_ms),
        )
    if args.conflicts:
        return conflict_pairs(args.csv, max(1, args.top), max(0, args.minimum_ms))
    if args.hotspots:
        return hotspots(args.csv, max(1, args.top))
    if args.frames:
        return frame_summary(args.csv, max(1, args.top))
    return summarize(args.csv, max(1, args.top))


if __name__ == "__main__":
    raise SystemExit(main())
