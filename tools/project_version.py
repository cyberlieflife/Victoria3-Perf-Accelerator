"""Read the accelerator version from the repository root."""

from pathlib import Path


def read_version(root: Path) -> str:
    version = (root / "VERSION").read_text(encoding="ascii").strip()
    if not version or any(part == "" for part in version.split(".")):
        raise ValueError("VERSION must contain a dotted release version")
    return version
