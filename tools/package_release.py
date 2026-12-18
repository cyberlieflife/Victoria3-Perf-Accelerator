"""Build a versioned Windows release archive from the dist directory."""

import argparse
import shutil
import zipfile
from pathlib import Path

from project_version import read_version


RELEASE_FILES = (
    "version.dll",
    "plugins/vic3_perf_accel.dll",
    "plugins/vic3_perf_accel.ini",
    "README.md",
    "README_CN.md",
    "LICENSE",
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--root",
        type=Path,
        default=Path(__file__).resolve().parents[1],
    )
    parser.add_argument("--version")
    args = parser.parse_args()

    root = args.root.resolve()
    version = args.version or read_version(root)
    dist = root / "dist"
    archive = dist / f"Victoria3-Perf-Accelerator-v{version}-win64.zip"
    staging = root / "work" / f"release-v{version}"
    missing = [
        relative
        for relative in RELEASE_FILES
        if not (dist / relative).is_file() and not (root / relative).is_file()
    ]
    if missing:
        raise SystemExit(f"missing release files: {', '.join(missing)}")

    staging_root = staging.resolve()
    work_root = (root / "work").resolve()
    if staging_root.parent != work_root:
        raise SystemExit("release staging path is outside work")
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)

    for relative in RELEASE_FILES:
        source = dist / relative
        if not source.is_file():
            source = root / relative
        (staging / relative).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, staging / relative)

    with zipfile.ZipFile(
        archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9
    ) as output:
        for relative in RELEASE_FILES:
            output.write(staging / relative, relative)

    print(
        f"archive={archive} entries={len(RELEASE_FILES)} "
        f"bytes={archive.stat().st_size}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
