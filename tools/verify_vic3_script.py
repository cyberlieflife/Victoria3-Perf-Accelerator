"""Check brace balance and encoding for generated Victoria 3 script files."""

from __future__ import annotations

import argparse
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    failed = False
    for path in sorted(args.root.rglob("*.txt")):
        data = path.read_bytes()
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError as error:
            print(f"{path}: UTF-8 decode error at {error.start}")
            failed = True
            continue
        opened = text.count("{")
        closed = text.count("}")
        if opened != closed:
            print(f"{path}: braces {opened}/{closed}")
            failed = True
            continue
        depth = 0
        for character in text:
            if character == "{":
                depth += 1
            elif character == "}":
                depth -= 1
                if depth < 0:
                    print(f"{path}: closes a block before it opens")
                    failed = True
                    break
    print("script verification passed" if not failed else "script verification failed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
