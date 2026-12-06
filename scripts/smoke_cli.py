#!/usr/bin/env python3
"""Run the non-graphical CLI smoke checks on Linux or Windows."""

from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path


def run(binary: Path, *args: str) -> tuple[int, dict]:
    result = subprocess.run(
        [str(binary), *args], capture_output=True, text=True, check=False
    )
    line = result.stdout.strip().splitlines()[-1] if result.stdout.strip() else "{}"
    return result.returncode, json.loads(line)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file():
        parser.error(f"CLI binary not found: {binary}")

    code, response = run(binary, "--request", '{"version":1,"method":"capabilities"}')
    if code != 0 or response.get("ok") is not True or "capabilities" not in response:
        raise SystemExit("capabilities smoke check failed")

    code, response = run(binary, "--request", '{"version":99,"method":"capabilities"}')
    if code == 0 or response.get("ok") is not False:
        raise SystemExit("invalid-version smoke check failed")
    print(f"smoke ok: {binary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
