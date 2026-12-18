"""Build an auditable Victoria 3 1.15.3 AI compute optimization mod."""

import argparse
import json
import re
from pathlib import Path


DEFAULT_STRATEGIES = Path("common/ai_strategies/00_default_strategy.txt")
DIPLOMATIC_STRATEGIES = Path("common/ai_strategies/02_diplomatic_strategies.txt")
PATCHED_FILES = (DEFAULT_STRATEGIES, DIPLOMATIC_STRATEGIES)


def optimize(source: bytes) -> bytes:
    # Match the complete country scope, including indentation, to exclude other scopes.
    original = (
        b"\t\t\t\tscope:target_country = {\n"
        b"\t\t\t\t\tany_scope_state = {\n"
        b"\t\t\t\t\t\tOR = {\n"
        b"\t\t\t\t\t\t\tstate_region = s:STATE_AMHARA\n"
        b"\t\t\t\t\t\t\tstate_region = s:STATE_GONDER\n"
        b"\t\t\t\t\t\t}\n"
        b"\t\t\t\t\t}\n"
        b"\t\t\t\t}\n"
    )
    replacement = (
        b"\t\t\t\tscope:target_country = {\n"
        b"\t\t\t\t\tOR = {\n"
        b"\t\t\t\t\t\thas_state_in_state_region = STATE_AMHARA\n"
        b"\t\t\t\t\t\thas_state_in_state_region = STATE_GONDER\n"
        b"\t\t\t\t\t}\n"
        b"\t\t\t\t}\n"
    )
    head, start, rest = source.partition(b"\nai_strategy_unify_ethiopia = {\n")
    strategy, end, tail = rest.partition(b"\nai_strategy_unify_china = {\n")
    if not start or not end or strategy.count(original) != 3:
        raise ValueError("Unexpected Ethiopian strategy layout")
    return head + start + strategy.replace(original, replacement) + end + tail


def optimize_region_checks(source: bytes) -> tuple[bytes, list[int]]:
    replacements: list[tuple[int, int, bytes]] = []
    original_line_numbers = {
        match.start(): source[:match.start()].count(b"\n") + 1
        for match in re.finditer(
            rb"^(?P<indent>[ \t]*)any_scope_state\s*=\s*\{", source, re.MULTILINE
        )
    }
    scope_start = re.compile(rb"^[ \t]*scope:target_country\s*=\s*\{", re.MULTILINE)
    state_start = re.compile(
        rb"^(?P<indent>[ \t]*)any_scope_state\s*=\s*\{", re.MULTILINE
    )
    scopes = []
    for match in scope_start.finditer(source):
        close = matching_brace(source, match.end() - 1)
        if close is not None:
            scopes.append((match.start(), close))

    for match in state_start.finditer(source):
        if not any(start <= match.start() < end for start, end in scopes):
            continue
        close = matching_brace(source, match.end() - 1)
        if close is None:
            raise ValueError("Unbalanced any_scope_state block")
        regions = parse_fixed_regions(source[match.end():close])
        if regions is None:
            continue
        indent = match.group("indent")
        if len(regions) == 1:
            replacement = indent + b"has_state_in_state_region = " + regions[0]
        else:
            checks = b"\n".join(
                indent + b"\t" + b"has_state_in_state_region = " + region
                for region in regions
            )
            replacement = indent + b"OR = {\n" + checks + b"\n" + indent + b"}"
        replacements.append((match.start(), close + 1, replacement + b"\n"))

    for start, end, replacement in sorted(replacements, reverse=True):
        source = source[:start] + replacement + source[end:]
    return source, sorted(original_line_numbers[start] for start, _, _ in replacements)


def matching_brace(source: bytes, opening: int) -> int | None:
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == ord("{"):
            depth += 1
        elif source[index] == ord("}"):
            depth -= 1
            if depth == 0:
                return index
    return None


def parse_fixed_regions(inner: bytes) -> list[bytes] | None:
    # Nested conditions and comments are excluded; only a pure fixed list is safe.
    if b"#" in inner:
        return None
    stripped = inner.strip()
    if stripped.startswith(b"OR") and b"{" in stripped:
        or_match = re.fullmatch(rb"OR\s*=\s*\{([^{}]*)\}", stripped, re.DOTALL)
        if or_match is None:
            return None
        stripped = or_match.group(1)
    if b"{" in stripped or b"}" in stripped:
        return None
    regions: list[bytes] = []
    for line in stripped.splitlines():
        line = line.strip()
        if not line:
            continue
        match = re.fullmatch(rb"state_region\s*=\s*s:([A-Za-z0-9_]+)", line)
        if match is None:
            return None
        regions.append(match.group(1))
    return regions or None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_root", type=Path)
    parser.add_argument("output", type=Path, help="New mod directory, must not exist")
    args = parser.parse_args()
    branch = (args.game_root / "caligula_branch.txt").read_text(encoding="utf-8-sig")
    if branch.strip() != "release/1.15.3":
        parser.error("Expected Victoria 3 release/1.15.3")
    game = args.game_root / "game"
    result = optimize((game / DIPLOMATIC_STRATEGIES).read_bytes())
    default_result, converted_lines = optimize_region_checks(
        (game / DEFAULT_STRATEGIES).read_bytes()
    )
    if not converted_lines:
        raise ValueError("No default-strategy region checks were converted")
    metadata = {
        "name": "V3PA AI Compute Optimizer",
        "id": "",
        "version": "0.2.0",
        "supported_game_version": "1.15.3",
        "short_description": (
            "Replaces repeated country-state traversal with direct state-region "
            "lookups in AI strategy evaluation."
        ),
        "tags": ["Fixes"],
        "relationships": [],
        "game_custom_data": {"multiplayer_synchronized": True},
    }
    # Refuse to replace an existing mod or the vanilla game directory.
    args.output.mkdir(parents=True, exist_ok=False)
    target = args.output / DIPLOMATIC_STRATEGIES
    target.parent.mkdir(parents=True)
    target.write_bytes(result)
    default_target = args.output / DEFAULT_STRATEGIES
    default_target.parent.mkdir(parents=True, exist_ok=True)
    default_target.write_bytes(default_result)
    manifest = args.output / ".metadata" / "metadata.json"
    manifest.parent.mkdir()
    manifest.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    report = [
        "V3PA AI Compute Optimizer report",
        f"game_branch={branch.strip()}",
        f"default_strategy_replacements={len(converted_lines)}",
        "diplomatic_strategy_replacements=3",
        "total_replacements=" + str(len(converted_lines) + 3),
        "default_strategy_lines=" + ",".join(str(line) for line in converted_lines),
        "",
        "patched files:",
        *(str(path) for path in PATCHED_FILES),
    ]
    (args.output / "optimization_report.txt").write_text(
        "\n".join(report) + "\n", encoding="utf-8"
    )


if __name__ == "__main__":
    main()
