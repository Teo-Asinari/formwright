#!/usr/bin/env python3
"""Write a deterministic manifest for a locally built Formwright tree.

The manifest contains source identity, tool versions, and sorted artifact
hashes. It intentionally omits wall-clock timestamps so the same inputs produce
byte-identical output.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import subprocess
from pathlib import Path


def command(*args: str) -> str:
    try:
        return subprocess.check_output(args, text=True, stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return "unavailable"


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=Path("build/release-manifest.json"))
    parser.add_argument("--artifact-root", type=Path, default=Path("dist/windows-release"))
    parser.add_argument("--preset", default="unspecified")
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[1]
    output = args.output if args.output.is_absolute() else root / args.output
    artifact_root = args.artifact_root if args.artifact_root.is_absolute() else root / args.artifact_root
    artifacts = []
    if artifact_root.is_dir():
        for path in sorted(p for p in artifact_root.rglob("*") if p.is_file()):
            # Runtime exports are user data, not release artifacts. They stay
            # untracked and are deliberately excluded from the manifest.
            if path.suffix.lower() in {".andcc", ".obj"} or path.name.endswith(".andcc.bak"):
                continue
            artifacts.append({
                "path": path.relative_to(root).as_posix(),
                "bytes": path.stat().st_size,
                "sha256": sha256(path),
            })

    manifest = {
        "schema": 1,
        "project": "formwright",
        "source": {
            "commit": command("git", "-C", str(root), "rev-parse", "HEAD"),
            "tree": command("git", "-C", str(root), "rev-parse", "HEAD^{tree}"),
            "dirty": bool(command("git", "-C", str(root), "status", "--porcelain")),
        },
        "build": {
            "preset": args.preset,
            "platform": platform.platform(),
            "machine": platform.machine(),
            "python": platform.python_version(),
            "cmake": command("cmake", "--version").splitlines()[0] if shutil.which("cmake") else "unavailable",
            "compiler": command("c++", "--version").splitlines()[0] if shutil.which("c++") else "unavailable",
        },
        "artifacts": artifacts,
    }
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
