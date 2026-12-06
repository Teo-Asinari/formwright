#!/usr/bin/env python3
"""Enable this repository's tracked documentation hook without replacing others."""
import os
from pathlib import Path
import subprocess
import sys


def main():
    root = Path(__file__).resolve().parents[1]
    current = subprocess.run(['git', 'config', '--get', 'core.hooksPath'],
                             cwd=root, text=True, capture_output=True)
    configured = current.stdout.strip()
    if configured and (root / configured).resolve() != (root / '.githooks').resolve():
        print(f'Existing core.hooksPath is {configured!r}; preserve/chain that hook before installing.',
              file=sys.stderr)
        return 1
    legacy = subprocess.check_output(['git', 'rev-parse', '--git-path', 'hooks/pre-commit'],
                                     cwd=root, text=True).strip()
    if not configured and (root / legacy).is_file():
        print(f'Existing pre-commit hook at {legacy}; preserve/chain it before installing.',
              file=sys.stderr)
        return 1
    hook = root / '.githooks/pre-commit'
    if not hook.is_file():
        print('Tracked .githooks/pre-commit is missing.', file=sys.stderr)
        return 1
    if os.name != 'nt':
        hook.chmod(hook.stat().st_mode | 0o111)
    subprocess.run(['git', 'config', '--local', 'core.hooksPath', '.githooks'],
                   cwd=root, check=True)
    print('Installed documentation pre-commit hook: .githooks/pre-commit')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
