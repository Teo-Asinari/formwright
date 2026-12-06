#!/usr/bin/env python3
"""Exercise documentation hooks in disposable Git repositories, never this index."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
KEYMAP = 'include/dcc/viewport_keymap.hpp'
GENERATED = 'docs/KEYBOARD_SHORTCUTS.md'


def keymap(extra=''):
    return '''namespace keymap_detail {
inline constexpr KeyAction kKeyActions[]{
    {"mode.enter", "y", S::anywhere, "Enter sculpt", "kp_1"},
''' + extra + '''
};
}
'''


class DocsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='formwright-docs-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.env = dict(os.environ, GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull)
        self.git('init', '-q', '-b', 'main')
        self.git('config', 'user.name', 'Documentation Test')
        self.git('config', 'user.email', 'docs-test@localhost')
        self.git('config', 'commit.gpgsign', 'false')
        for name in ['scripts/check_docs.py', 'scripts/install_hooks.py', '.githooks/pre-commit']:
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, target)
        (self.root / '.githooks/pre-commit').chmod(0o755)
        self.write(KEYMAP, keymap())
        for name in ['README.md', 'docs/README.md', 'docs/VIEWPORT_UX.md',
                     'docs/VOXEL_SCULPTING.md', 'docs/DOCUMENTATION_MAINTENANCE.md']:
            self.write(name, '# Baseline documentation\n')
        self.write('src/voxel_material.cpp', 'void original() {}\n')
        self.check('--generate', expected=0)
        self.git('add', '.')
        self.git('commit', '-qm', 'baseline')
        self.base = self.git('rev-parse', 'HEAD').stdout.strip()

    def run_tool(self, command):
        return subprocess.run(command, cwd=self.root, env=self.env,
                              text=True, capture_output=True)

    def git(self, *args, expected=0):
        result = self.run_tool(['git', *args])
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def check(self, *args, expected=0):
        result = self.run_tool([sys.executable, 'scripts/check_docs.py', *args])
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def write(self, name, text):
        target = self.root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding='utf-8')

    def change_source(self, name='mode.next'):
        extra = f'    {{"{name}", "t", S::sculpt, "Next tool"}},'
        self.write(KEYMAP, keymap(extra))
        self.git('add', KEYMAP)

    def authored_docs(self):
        for name in ['README.md', 'docs/VIEWPORT_UX.md']:
            self.write(name, '# Updated controls\n')
            self.git('add', name)

    def test_source_change_refreshes_generated_but_requires_authored_guides(self):
        self.change_source()
        result = self.check('--staged', '--fix', expected=1)
        self.assertIn('README.md', result.stdout)
        self.assertIn('docs/VIEWPORT_UX.md', result.stdout)
        self.assertIn('mode.next', self.git('show', ':' + GENERATED).stdout)
        self.authored_docs()
        self.check('--staged')

    def test_generator_reads_index_and_preserves_unstaged_source(self):
        self.change_source('staged.action')
        self.write(KEYMAP, keymap('    {"unstaged.action", "f", S::sculpt, "Unstaged"},'))
        working = (self.root / KEYMAP).read_text()
        self.authored_docs()
        self.check('--staged', '--fix')
        generated = self.git('show', ':' + GENERATED).stdout
        self.assertIn('staged.action', generated)
        self.assertNotIn('unstaged.action', generated)
        self.assertEqual((self.root / KEYMAP).read_text(), working)

    def test_unstaged_authored_docs_do_not_satisfy_review(self):
        self.change_source()
        self.write('README.md', '# Not staged\n')
        self.write('docs/VIEWPORT_UX.md', '# Not staged either\n')
        self.check('--staged', '--fix', expected=1)

    def test_generated_unstaged_edits_are_never_overwritten(self):
        self.change_source()
        hand_edit = (self.root / GENERATED).read_text() + '\nKeep my notes.\n'
        self.write(GENERATED, hand_edit)
        result = self.check('--staged', '--fix', expected=1)
        self.assertIn('unstaged edits', result.stderr)
        self.assertEqual((self.root / GENERATED).read_text(), hand_edit)

    def test_windows_checkout_line_endings_are_not_partial_edits(self):
        self.git('config', 'core.autocrlf', 'true')
        target = self.root / GENERATED
        target.write_bytes(target.read_bytes().replace(b'\n', b'\r\n'))
        self.change_source()
        self.authored_docs()
        self.check('--staged', '--fix')
        self.assertIn('mode.next', self.git('show', ':' + GENERATED).stdout)

    def test_explicit_review_is_bound_to_exact_source_and_works_in_ci(self):
        self.change_source()
        self.check('--staged', '--review', 'Internal refactor only; existing control instructions remain accurate.')
        self.change_source('different.source')
        self.check('--staged', '--fix', expected=1)
        self.check('--staged', '--review', 'Reviewed the changed binding and existing guides; no user-facing change.')
        self.git('commit', '-qm', 'Reviewed implementation')
        self.check('--base', self.base)

    def test_short_or_corrupt_review_cannot_satisfy_guard(self):
        self.change_source()
        self.check('--staged', '--review', 'no', expected=1)
        self.write('docs/documentation_review.json', '{}\n')
        self.git('add', 'docs/documentation_review.json')
        self.check('--staged', '--fix', expected=1)

    def test_deletion_requires_relevant_documentation(self):
        self.git('rm', 'src/voxel_material.cpp')
        result = self.check('--staged', expected=1)
        self.assertIn('voxel sculpt', result.stdout)

    def test_staged_generated_deletion_is_not_silently_restored(self):
        self.git('rm', GENERATED)
        self.check('--staged', '--fix', expected=1)
        self.assertFalse((self.root / GENERATED).exists())

    def test_ci_checks_each_commit_not_only_later_documentation(self):
        self.change_source()
        self.check('--generate')
        self.git('add', GENERATED)
        self.git('commit', '-qm', 'Source without guide review')
        self.authored_docs()
        self.git('commit', '-qm', 'Later documentation')
        self.check('--base', self.base, expected=1)

    def test_real_hook_blocks_then_allows_commit(self):
        result = self.run_tool([sys.executable, 'scripts/install_hooks.py'])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.change_source()
        self.git('commit', '-m', 'Must fail', expected=1)
        self.authored_docs()
        self.git('commit', '-qm', 'Source and guides together')
        self.check('--base', self.base)

    def test_installer_preserves_existing_hook(self):
        hook = self.root / '.git/hooks/pre-commit'
        hook.write_text('#!/bin/sh\nexit 0\n')
        result = self.run_tool([sys.executable, 'scripts/install_hooks.py'])
        self.assertEqual(result.returncode, 1)
        self.assertEqual(hook.read_text(), '#!/bin/sh\nexit 0\n')


if __name__ == '__main__':
    unittest.main()
