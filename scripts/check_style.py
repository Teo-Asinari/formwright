#!/usr/bin/env python3
"""Run the C++ style checks on changed project files.

The local build checks the latest commit and working tree, including
untracked source files. CI checks the commits a push or pull request adds.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CPP_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}
TIDY_SUFFIXES = {".c", ".cc", ".cpp", ".cxx"}
SOURCE_ROOTS = ("include/", "src/", "tests/")
TIDY_ERRORS = (
    "readability-function-size",
    "readability-function-cognitive-complexity",
)


def run(command: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(command, cwd=ROOT, text=True, capture_output=True)


def git_files(args: list[str]) -> list[Path]:
    result = run(["git", *args])
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or "git command failed")
    return [Path(line) for line in result.stdout.splitlines() if line]


def changed_files(base: str | None, staged: bool) -> list[Path]:
    if staged:
        return git_files(["diff", "--cached", "--name-only", "--diff-filter=ACMR"])
    if base and set(base) != {"0"}:
        return git_files(["diff", "--name-only", "--diff-filter=ACMR", f"{base}...HEAD"])
    return git_files(["diff", "--name-only", "--diff-filter=ACMR", "HEAD^", "HEAD"])


def added_files(base: str | None, staged: bool, local: bool) -> set[Path]:
    """Files the change creates, as opposed to ones it only edits."""
    if staged:
        return set(git_files(["diff", "--cached", "--name-only", "--diff-filter=A"]))
    if local:
        previous = run(["git", "rev-parse", "--verify", "HEAD^"])
        committed = (
            git_files(["diff", "--name-only", "--diff-filter=A", "HEAD^", "HEAD"])
            if previous.returncode == 0
            else []
        )
        return set(committed) | set(git_files(["ls-files", "--others", "--exclude-standard"]))
    if base and set(base) != {"0"}:
        return set(git_files(["diff", "--name-only", "--diff-filter=A", f"{base}...HEAD"]))
    return set(git_files(["diff", "--name-only", "--diff-filter=A", "HEAD^", "HEAD"]))


def local_files() -> list[Path]:
    previous = run(["git", "rev-parse", "--verify", "HEAD^"])
    if previous.returncode != 0 and "not a git repository" in previous.stderr:
        return []
    committed = (
        changed_files(None, False)
        if previous.returncode == 0
        else git_files(["ls-files"])
    )
    return sorted(
        set(committed)
        | set(git_files(["diff", "--name-only", "--diff-filter=ACMR", "HEAD"]))
        | set(git_files(["ls-files", "--others", "--exclude-standard"]))
    )


def project_cpp(files: list[Path]) -> list[Path]:
    return sorted(
        {
            path
            for path in files
            if path.as_posix().startswith(SOURCE_ROOTS)
            and path.suffix.lower() in CPP_SUFFIXES
            and (ROOT / path).is_file()
        }
    )


def check_line_lengths(files: list[Path]) -> list[str]:
    errors: list[str] = []
    for path in files:
        for number, line in enumerate((ROOT / path).read_text().splitlines(), 1):
            if len(line) > 79:
                errors.append(f"{path}:{number}: line has {len(line)} columns (limit 79)")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="git base revision for the changed-file set")
    parser.add_argument("--staged", action="store_true", help="check staged files")
    parser.add_argument("--all", action="store_true", help="check all tracked C++ files")
    parser.add_argument(
        "--local", action="store_true", help="check latest commit and working tree"
    )
    parser.add_argument("--files", nargs="*", help="explicit files to check")
    parser.add_argument(
        "--tidy-build",
        type=Path,
        help="compile database directory; also run selected clang-tidy gates",
    )
    options = parser.parse_args()

    if options.files:
        files = [Path(item) for item in options.files]
    elif options.all:
        files = git_files(["ls-files"])
    elif options.local:
        files = local_files()
    else:
        files = changed_files(options.base or os.environ.get("STYLE_BASE"), options.staged)
    files = project_cpp(files)
    if not files:
        print("style: no changed project C++ files")
        return 0

    missing = [
        tool
        for tool in ("clang-format", "clang-tidy" if options.tidy_build else None)
        if tool and not shutil.which(tool)
    ]
    if missing:
        print(f"style: install {', '.join(missing)} to check C++ changes", file=sys.stderr)
        return 1

    failures = check_line_lengths(files)
    formatter = "clang-format"
    for path in files:
        result = run([formatter, "--dry-run", "--Werror", "--style=file", str(path)])
        if result.returncode:
            failures.append(f"{path}: clang-format rejected the file")
            if result.stdout:
                print(result.stdout, end="")
            if result.stderr:
                print(result.stderr, end="", file=sys.stderr)

    if options.tidy_build:
        # Size and complexity are errors only in files the change creates.
        # About two hundred existing functions exceed them, so enforcing
        # them on every touched file failed any edit to those files; there
        # they are reported, and split when the code is next worked on.
        tidy_errors = ",".join(TIDY_ERRORS)
        created = (
            {Path(item) for item in options.files}
            if options.files
            else added_files(
                options.base or os.environ.get("STYLE_BASE"),
                options.staged,
                options.local,
            )
        )
        # Only files the configured build compiles: the viewport, Windows and
        # OpenSubdiv sources need headers a core-only configuration lacks.
        database = options.tidy_build / "compile_commands.json"
        if not database.is_file():
            print(f"style: {database} is missing; configure with "
                  "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", file=sys.stderr)
            return 1
        compiled = {
            Path(os.path.realpath(entry["file"]))
            for entry in json.loads(database.read_text())
        }
        tidy = [
            path
            for path in files
            if path.suffix.lower() in TIDY_SUFFIXES
            and path.as_posix().startswith("src/")
            and Path(os.path.realpath(ROOT / path)) in compiled
        ]

        def tidy_one(path: Path) -> subprocess.CompletedProcess[str]:
            strict = path in created
            return run(
                [
                    "clang-tidy",
                    str(path),
                    "-p",
                    str(options.tidy_build),
                    f"--warnings-as-errors={tidy_errors if strict else '-*'}",
                ]
            )

        # One process per file, so they run side by side.
        with ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
            for path, result in zip(tidy, pool.map(tidy_one, tidy)):
                if result.stdout:
                    print(result.stdout, end="")
                if result.stderr:
                    print(result.stderr, end="", file=sys.stderr)
                if result.returncode:
                    failures.append(f"{path}: clang-tidy rejected the file")

    if failures:
        print("style: failures:", file=sys.stderr)
        print("\n".join(f"  {failure}" for failure in failures), file=sys.stderr)
        return 1
    print(f"style: checked {len(files)} C++ file(s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
