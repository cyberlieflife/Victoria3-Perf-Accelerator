"""Find state_region traversal patterns that can use direct country lookups."""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path


BLOCK = re.compile(
    r"any_scope_state\s*=\s*\{\s*"
    r"(?:OR\s*=\s*\{\s*)?"
    r"((?:state_region\s*=\s*s:[A-Za-z0-9_]+\s*)+)"
    r"\}?\s*\}",
    re.MULTILINE,
)
REGION = re.compile(r"state_region\s*=\s*s:([A-Za-z0-9_]+)")
COUNTRY_SCOPE = re.compile(r"\b(?:scope:target_country|scope:enemy_country)\s*=\s*\{")


def enclosing_country_scope(text: str, offset: int) -> bool:
    prefix = text[:offset]
    start = max(
        prefix.rfind("scope:target_country = {"),
        prefix.rfind("scope:enemy_country = {"),
    )
    if start < 0:
        return False
    depth = 0
    for character in text[start:offset]:
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                return False
    return True


@dataclass(frozen=True)
class Candidate:
    path: Path
    line: int
    regions: tuple[str, ...]
    context: str


def line_number(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def scan_file(path: Path) -> list[Candidate]:
    try:
        text = path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeDecodeError):
        return []
    results: list[Candidate] = []
    category = path.parent.name
    for match in BLOCK.finditer(text):
        regions = tuple(REGION.findall(match.group(1)))
        if regions and enclosing_country_scope(text, match.start()):
            results.append(
                Candidate(path, line_number(text, match.start()), regions, category)
            )
    return results


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--context", action="append",
                        help="Only include files from this game/common directory")
    args = parser.parse_args()
    candidates: list[Candidate] = []
    for path in sorted(args.root.rglob("*.txt")):
        file_candidates = scan_file(path)
        if args.context:
            file_candidates = [
                candidate for candidate in file_candidates
                if candidate.context in args.context
            ]
        candidates.extend(file_candidates)

    lines = [
        f"{candidate.path}:{candidate.line}\t{candidate.context}\t"
        f"{','.join(candidate.regions)}"
        for candidate in candidates
    ]
    text = "\n".join(lines) + ("\n" if lines else "")
    if args.output is not None:
        args.output.write_text(text, encoding="utf-8")
    else:
        print(text, end="")
    print(f"candidates={len(candidates)}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
