"""Verify documented tuning values against the implementation."""

import argparse
import json
import re
from pathlib import Path


def read(root: Path, relative: str) -> str:
    return (root / relative).read_text(encoding="utf-8-sig")


def require(pattern: str, text: str, label: str) -> re.Match[str]:
    match = re.search(pattern, text, re.MULTILINE | re.DOTALL)
    if match is None:
        raise ValueError(f"missing {label}")
    return match


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()

    source = read(args.root, "src/plugin/simulation_sort.cpp")
    readme = read(args.root, "README.md")
    readme_cn = read(args.root, "README_CN.md")

    bits = int(require(r"kSegmentBits = (\d+);", source, "segment bits").group(1))
    minimum = int(require(
        r"kRadixMinimumElements = (\d+);", source, "radix threshold"
    ).group(1))
    passes = int(require(
        r"kMaximumRadixPasses = (\d+);", source, "maximum radix passes"
    ).group(1))

    if bits * passes < 32 or bits * (passes - 1) >= 32:
        raise ValueError("radix pass count does not cover a 32-bit key")
    require(
        rf"three-pass\s+{bits}-bit\s+LSD.*?least\s+{minimum}\s+elements",
        readme,
        "English radix documentation",
    )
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

    print(json.dumps({
        "radix_bits": bits,
        "radix_passes": passes,
        "radix_minimum": minimum,
        "replacements": replacements,
    }, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
