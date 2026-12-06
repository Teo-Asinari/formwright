#!/usr/bin/env python3
"""Run correctness tests separately from environment-sensitive perf gates."""

from __future__ import annotations

import argparse
import json
import platform
import subprocess
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--performance", action="store_true", help="run only perf-labelled tests")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    build = args.build_dir.resolve()
    command = ["ctest", "--test-dir", str(build), "--output-on-failure"]
    command += ["-L", "perf"] if args.performance else ["-LE", "perf"]
    result = subprocess.run(command, check=False)
    report = {
        "suite": "performance" if args.performance else "correctness",
        "build_dir": str(build),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "returncode": result.returncode,
    }
    if args.report:
        target = args.report if args.report.is_absolute() else Path.cwd() / args.report
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
