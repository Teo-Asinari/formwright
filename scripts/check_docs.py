#!/usr/bin/env python3
"""Generate shortcuts and require documentation review for staged source changes.

The Git hook uses --staged --fix. --generate refreshes the working-tree
shortcut reference. --base REV validates each new non-merge commit for CI.
"""
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import html
import json
import re
import subprocess
import sys
from pathlib import Path

KEYMAP = 'include/dcc/viewport_keymap.hpp'
GENERATED = 'docs/KEYBOARD_SHORTCUTS.md'
REVIEW = 'docs/documentation_review.json'
# Each area requires an authored update to one of its guides, or an explicit
# review receipt tied to the exact source patch. Generated docs do not count.
AREAS = [
    ('voxel sculpt', ('src/voxel_*', 'include/dcc/voxel_*',
                     'src/sculpt_session.cpp', 'include/dcc/sculpt_session.hpp',
                     'src/sculpt_shapes.cpp', 'include/dcc/sculpt_shapes.hpp'),
     ('docs/VOXEL_SCULPTING.md', 'docs/painting-sculpting.md')),
    ('surface sculpt', ('src/surface_*', 'include/dcc/surface_*'),
     ('docs/SURFACE_SCULPTING.md', 'docs/painting-sculpting.md')),
    ('viewport interaction', ('src/viewport_*', 'include/dcc/viewport_*'),
     ('docs/VIEWPORT_UX.md',)),
    ('agent interface', ('src/viewport_agent*', 'scripts/formwright_agent.py',
                         'include/dcc/agent*'),
     ('docs/AGENT_DRIVEN_WORKFLOW.md', 'docs/AGENT_PROTOCOL.md')),
    ('paint and bake', ('src/viewport_paint*', 'src/paint_*', 'src/uv_bake*',
                        'include/dcc/paint_*', 'include/dcc/baking.hpp'),
     ('docs/PBR_PAINTING.md', 'docs/painting-sculpting.md')),
    ('UV editing', ('src/uv_*', 'include/dcc/uv_*'),
     ('docs/UV_ATLAS_NOTES.md',)),
    ('rendering', ('src/path_trace*', 'src/vk_path_trace*', 'src/shaders/*',
                  'src/viewport_render*', 'src/render_*'),
     ('docs/RENDER_OUTPUT.md', 'docs/RAY_TRACING_PARITY.md')),
    ('project persistence', ('src/project*', 'include/dcc/project*',
                             'src/codec*', 'include/dcc/codec*'),
     ('docs/PROJECT_FORMAT.md',)),
    ('build and maintenance', ('CMakeLists.txt', 'CMakePresets.json',
                              '.githooks/*', '.github/workflows/*',
                              'scripts/check_*.py', 'scripts/install_hooks.py',
                              'scripts/*windows*.ps1'),
     ('docs/DOCUMENTATION_MAINTENANCE.md', 'docs/CODE_STYLE.md')),
]


class Repo:
    def __init__(self, root: Path):
        self.root = root

    def git(self, *args: str, required: bool = True) -> bytes:
        result = subprocess.run(['git', *args], cwd=self.root,
                                capture_output=True)
        if required and result.returncode:
            raise RuntimeError(result.stderr.decode(errors='replace').strip())
        return result.stdout if result.returncode == 0 else b''

    def read(self, path: str, revision: str | None) -> bytes:
        return self.git('show', f'{revision or ""}:{path}', required=False)

    def changed(self, revision: str | None) -> set[str]:
        args = ('diff', '--cached', '--name-only', '-z') if revision is None else (
            'diff-tree', '--root', '--no-commit-id', '--name-only', '-r', '-z', revision)
        return {p.decode('utf-8') for p in self.git(*args).split(b'\0') if p}

    def fingerprint(self, paths: list[str], revision: str | None) -> str:
        args = ('diff', '--cached', '--binary', '--full-index') if revision is None else (
            'show', '--format=', '--binary', '--full-index', revision)
        return hashlib.sha256(self.git(*args, '--', *paths)).hexdigest()

    def stage_generated(self, path: str, data: bytes) -> None:
        indexed = self.read(path, None)
        target = self.root / path
        working = target.read_bytes() if target.exists() else b''
        # Ask Git about unstaged edits so core.autocrlf/clean filters do not
        # mistake an unchanged Windows checkout for a partial edit.
        diff = subprocess.run(['git', 'diff', '--quiet', '--', path],
                              cwd=self.root, capture_output=True)
        if diff.returncode not in (0, 1):
            raise RuntimeError(diff.stderr.decode(errors='replace').strip())
        if ((indexed and diff.returncode == 1) or
                (not indexed and working and working.replace(b'\r\n', b'\n') != data)) and working != data:
            raise RuntimeError(f'{path} has unstaged edits; keep/stage them before regeneration')
        # A staged deletion is intentional; do not silently undo it.
        if not indexed and self.read(path, 'HEAD') and path in self.changed(None):
            raise RuntimeError(f'{path} is staged for deletion; update the generator before removing it')
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        self.git('add', '--', path)
        print(f'docs: refreshed and staged {path}')


def literal(text: str) -> str:
    return ''.join(json.loads(p) for p in re.findall(r'"(?:[^"\\]|\\.)*"', text))




def shortcuts(source: str) -> str:
    try:
        body = source.split('inline constexpr KeyAction kKeyActions[]{', 1)[1].split('\n};', 1)[0]
    except IndexError as error:
        raise RuntimeError('keymap table not found; update the documentation parser') from error
    string = r'"(?:[^"\\]|\\.)*"'
    strings = rf'(?:{string}\s*)+'
    pattern = re.compile(
        rf'\{{\s*(?P<name>{strings}),\s*(?P<chord>{strings}),\s*'
        rf'S::(?P<scope>\w+)\s*,\s*(?P<about>{strings})'
        rf'(?:,\s*(?P<also>{strings}))?\s*\}}')
    entries = list(pattern.finditer(body))
    if len(entries) != len(re.findall(r'\{\s*"', body)) or not entries:
        raise RuntimeError('unparsed keymap entries; update the documentation parser')
    groups: dict[str, list[str]] = {}
    names: set[str] = set()
    for match in entries:
        name = literal(match['name'])
        if name in names:
            raise RuntimeError(f'duplicate keymap action: {name}')
        names.add(name)
        keys = [literal(match['chord'])]
        if match['also']:
            keys.extend(literal(match['also']).split())
        code = lambda value: '<code>' + html.escape(value).replace('|', '&#124;') + '</code>'
        about = html.escape(literal(match['about'])).replace('|', '&#124;')
        row = f'| {", ".join(code(k) for k in keys)} | {about} | {code(name)} |'
        groups.setdefault(match['scope'], []).append(row)
    lines = ['# Keyboard shortcuts', '',
             '<!-- Generated by scripts/check_docs.py; edit the C++ keymap, not this file. -->', '',
             f'Generated from [{KEYMAP}](../{KEYMAP}). Run',
             '`python3 scripts/check_docs.py --generate` to refresh this reference.', '',
             'Actions are grouped by input context. A modal context takes priority;',
             'the same chord can mean different things in different contexts.',
             'Descriptions reflect the registered keymap; see [Viewport UX](VIEWPORT_UX.md)',
             'and the focused workflow guides for interaction and preservation rules.', '',
             f'{len(entries)} registered actions.', '']
    for scope, rows in groups.items():
        lines.extend([f'## {scope.replace("_", " ").title()}', '',
                      '| Shortcut | Action | Registered name |',
                      '|---|---|---|', *rows, ''])
    return '\n'.join(lines)


def requirements(paths: set[str]) -> tuple[list[str], list[tuple[str, tuple[str, ...]]]]:
    source = sorted(p for p in paths if (
        p.startswith(('src/', 'include/', 'scripts/', '.githooks/', '.github/workflows/'))
        or p in ('CMakeLists.txt', 'CMakePresets.json')))
    if not source:
        return [], []
    groups = [('project overview', ('README.md',))]
    matched: set[str] = set()
    for name, patterns, docs in AREAS:
        hits = {p for p in source if any(fnmatch.fnmatchcase(p, pat) for pat in patterns)}
        if hits:
            matched.update(hits)
            groups.append((name, docs))
    if set(source) - matched:
        groups.append(('other source / integration', ('docs/README.md',)))
    return source, groups


def validate(repo: Repo, revision: str | None, fix: bool = False,
             reason: str | None = None) -> bool:
    paths = repo.changed(revision)
    source, groups = requirements(paths)
    expected = shortcuts(repo.read(KEYMAP, revision).decode('utf-8')).encode('utf-8')
    if repo.read(GENERATED, revision) != expected:
        if fix and revision is None:
            repo.stage_generated(GENERATED, expected)
        else:
            raise RuntimeError(f'{GENERATED} is stale; run scripts/check_docs.py --generate and stage it')
    fingerprint = repo.fingerprint(source, revision) if source else ''
    required_docs = sorted({p for _, docs in groups for p in docs})
    if reason is not None:
        if len(reason.strip()) < 20:
            raise RuntimeError('give a substantive documentation-review reason (at least 20 characters)')
        receipt = {'source_sha256': fingerprint, 'reviewed_documents': required_docs,
                   'reason': reason.strip()}
        repo.stage_generated(REVIEW, (json.dumps(receipt, indent=2) + '\n').encode())
        paths.add(REVIEW)
    reviewed: set[str] = set()
    if REVIEW in paths:
        try:
            receipt = json.loads(repo.read(REVIEW, revision))
            if (isinstance(receipt, dict)
                    and receipt.get('source_sha256') == fingerprint
                    and isinstance(receipt.get('reason'), str)
                    and len(receipt['reason'].strip()) >= 20):
                reviewed = set(receipt.get('reviewed_documents', []))
        except (ValueError, TypeError):
            pass
    missing = [(name, docs) for name, docs in groups
               if not (set(docs) & paths or set(docs) & reviewed)]
    if missing:
        print('docs: source changes need an authored documentation update or explicit review:')
        for name, docs in missing:
            print(f'  {name}: ' + ' or '.join(docs))
        print('Review these guides, update/stage them, or record why they already remain accurate:')
        print('  python3 scripts/check_docs.py --staged --review "Specific review and rationale..."')
        return False
    print(f'docs: {len(source)} source paths reviewed; shortcut reference is current')
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--staged', action='store_true')
    mode.add_argument('--base', help='validate new commits after this revision (CI)')
    mode.add_argument('--generate', action='store_true')
    parser.add_argument('--fix', action='store_true', help='refresh and stage generated docs safely')
    parser.add_argument('--review', help='record an explicit review of the relevant authored guides')
    args = parser.parse_args()
    try:
        result = subprocess.run(['git', 'rev-parse', '--show-toplevel'],
                                check=True, capture_output=True, text=True)
        repo = Repo(Path(result.stdout.strip()))
        if args.generate:
            target = repo.root / GENERATED
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(shortcuts((repo.root / KEYMAP).read_text(encoding='utf-8')),
                              encoding='utf-8')
            print(f'docs: generated {GENERATED}')
            return 0
        if args.base:
            if args.fix or args.review:
                raise RuntimeError('--base is read-only; use --staged for updates/review')
            # Merge commits inherit their constituent commits' review. Check
            # the final generated reference as well, including merge results.
            base = args.base
            revision_range = 'HEAD' if set(base) == {'0'} else f'{base}..HEAD'
            commits = repo.git('rev-list', '--reverse', '--no-merges', revision_range).decode().split()
            for commit in commits:
                # Do not retroactively enforce the policy before its introduction.
                if not repo.read('scripts/check_docs.py', commit):
                    continue
                print(f'docs: checking {commit[:12]}')
                if not validate(repo, commit):
                    return 1
            expected = shortcuts(repo.read(KEYMAP, 'HEAD').decode()).encode()
            if repo.read(GENERATED, 'HEAD') != expected:
                raise RuntimeError(f'{GENERATED} is stale at HEAD')
            return 0
        return 0 if validate(repo, None, args.fix or args.review is not None, args.review) else 1
    except (RuntimeError, OSError, UnicodeError, subprocess.CalledProcessError) as error:
        print(f'docs: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
