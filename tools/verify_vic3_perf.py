"""Verify documented tuning values against the implementation."""

import argparse
import configparser
import json
import re
from pathlib import Path

from project_version import read_version


def read(root: Path, relative: str) -> str:
    return (root / relative).read_text(encoding="utf-8-sig")


def require(pattern: str, text: str, label: str) -> re.Match[str]:
    match = re.search(pattern, text, re.MULTILINE | re.DOTALL)
    if match is None:
        raise ValueError(f"missing {label}")
    return match


def require_profile_defaults(root: Path) -> dict[str, int]:
    profile = configparser.ConfigParser(interpolation=None)
    profile.read_string(read(root, "config/vic3_perf_accel.ini"))
    expected = {
        ("general", "enabled"): 1,
        ("process", "timer_resolution"): 1,
        ("process", "power_throttling"): 1,
        ("process", "steer_worker_threads"): 1,
        ("process", "core_class_affinity"): 1,
        ("process", "hard_affinity"): 1,
        ("process", "tune_task_execution"): 1,
        ("process", "normal_thread_above_normal"): 1,
        ("process", "lower_background_priority"): 1,
        ("loading", "file_attribute_cache"): 1,
        ("loading", "sequential_read_hint"): 1,
        ("loading", "directory_miss_cache"): 1,
        ("loading", "directory_listing_cache"): 1,
        ("loading", "large_fetch_hint"): 1,
        ("compression", "observe"): 1,
        ("compression", "canary"): 1,
        ("compression", "bridge_deflate"): 1,
        ("compression", "bridge_inflate"): 1,
        ("simulation", "compute_timing"): 1,
        ("simulation", "stable_sort"): 1,
        ("simulation", "stable_sort_telemetry"): 1,
        ("telemetry", "sync_counters"): 1,
    }
    actual = {
        key: profile.getint(key[0], key[1])
        for key in expected
    }
    if actual != expected:
        mismatches = {
            f"[{section}] {key}": value
            for (section, key), value in actual.items()
            if value != expected[(section, key)]
        }
        raise ValueError(f"performance defaults are not enabled: {mismatches}")
    if profile.getint("compression", "canary_level") != 1:
        raise ValueError("compression canary must target the verified level")
    return {
        f"{section}.{key}": value
        for (section, key), value in actual.items()
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()

    version = read_version(args.root)
    source = read(args.root, "src/plugin/simulation_sort.cpp")
    plugin_main = read(args.root, "src/plugin/plugin_main.cpp")
    readme = read(args.root, "README.md")
    readme_cn = read(args.root, "README_CN.md")
    archive = f"Victoria3-Perf-Accelerator-v{version}-win64.zip"

    require(rf"`v{re.escape(version)}`", readme, "English release version")
    require(rf"`v{re.escape(version)}`", readme_cn, "Chinese release version")
    require(re.escape(archive), readme, "English release archive")
    require(re.escape(archive), readme_cn, "Chinese release archive")
    package_source = read(args.root, "tools/package_release.py")
    require(
        r"VERSION",
        package_source + read(args.root, "tools/project_version.py"),
        "shared release version",
    )

    bits = int(require(r"kSegmentBits = (\d+);", source, "segment bits").group(1))
    minimum = int(require(
        r"kRadixMinimumElements = (\d+);", source, "radix threshold"
    ).group(1))
    passes = int(require(
        r"kMaximumRadixPasses = (\d+);", source, "maximum radix passes"
    ).group(1))

    if bits * passes < 32 or bits * (passes - 1) >= 32:
        raise ValueError("radix pass count does not cover a 32-bit key")
    for pattern, label in (
        (rf"three-pass\s+{bits}-bit\s+LSD", "English radix pass"),
        (rf"at least\s+{minimum}\s+elements", "English radix threshold"),
    ):
        require(pattern, readme, label)
    for pattern, label in (
        (rf"三趟\s+{bits}\s+位\s+LSD", "Chinese radix pass"),
        (rf"{minimum}\s+个元素", "Chinese radix threshold"),
    ):
        require(pattern, readme_cn, label)

    replacements = None
    if args.report is not None:
        report = args.report.read_text(encoding="utf-8-sig")
        total = int(require(r"total_replacements=(\d+)", report, "replacement count").group(1))
        require(
            rf"replaces {total} repeated country-state traversal",
            readme,
            "English replacement documentation",
        )
        require(
            rf"{total} 处重复的国家州遍历",
            readme_cn,
            "Chinese replacement documentation",
        )
        replacements = total

    for key, value in (
        ("main_thread_p_core", "false"),
        ("main_thread_above_normal", "false"),
        ("hard_affinity", "true"),
        ("normal_thread_above_normal", "true"),
        ("observe", "true"),
        ("canary", "true"),
        ("compute_timing", "true"),
        ("stable_sort_telemetry", "true"),
        ("sync_counters", "true"),
    ):
        require(
            rf'L"{key}", {value}',
            plugin_main,
            f"{key} code default",
        )

    defaults = require_profile_defaults(args.root)
    print(json.dumps({
        "version": version,
        "radix_bits": bits,
        "radix_passes": passes,
        "radix_minimum": minimum,
        "replacements": replacements,
        "enabled_defaults": len(defaults),
    }, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
