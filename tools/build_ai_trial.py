"""Build an optional Victoria 3 1.15.3 diplomatic AI trial from local game files."""

import argparse
import json
from pathlib import Path


STRATEGIES = Path("common/ai_strategies/02_diplomatic_strategies.txt")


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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_root", type=Path)
    parser.add_argument("output", type=Path, help="New mod directory, must not exist")
    args = parser.parse_args()
    branch = (args.game_root / "caligula_branch.txt").read_text(encoding="utf-8-sig")
    if branch.strip() != "release/1.15.3":
        parser.error("Expected Victoria 3 release/1.15.3")
    result = optimize((args.game_root / "game" / STRATEGIES).read_bytes())
    metadata = {
        "name": "V3PA Ethiopian AI Trial",
        "id": "",
        "version": "0.1.3",
        "supported_game_version": "1.15.3",
        "tags": ["Gameplay"],
        "relationships": [],
        "game_custom_data": {"multiplayer_synchronized": True},
    }
    # Refuse to replace an existing mod or the vanilla game directory.
    args.output.mkdir(parents=True, exist_ok=False)
    target = args.output / STRATEGIES
    target.parent.mkdir(parents=True)
    target.write_bytes(result)
    manifest = args.output / ".metadata" / "metadata.json"
    manifest.parent.mkdir()
    manifest.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
