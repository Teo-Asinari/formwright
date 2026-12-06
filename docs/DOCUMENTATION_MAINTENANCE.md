# Documentation maintenance

Behavior changes belong in the same commit as their documentation update or
an explicit review explaining why the existing guides remain accurate.
README is the overview; focused guides describe the workflows and limits.
STATUS records dated evidence, and MILESTONES/ROADMAP track completion and
remaining work. A status entry alone does not replace user-facing instructions.

## Install once per checkout

```sh
python3 scripts/install_hooks.py
```

This enables the tracked `.githooks/pre-commit` through local
`core.hooksPath`. It applies to ordinary Git commits from a shell, Claude,
Codex, or an editor that uses Git hooks. Existing custom hooks are preserved:
the installer refuses to replace a different hooks path or pre-commit hook.
Git does not activate hooks automatically on clone, so each checkout needs
this setup. Python 3.9 or newer is required; Git for Windows runs the shell
wrapper too (`python` is accepted when `python3` is unavailable).

## What each commit does

1. Read the **staged** keymap and regenerate
   [KEYBOARD_SHORTCUTS](KEYBOARD_SHORTCUTS.md). The hook stages this entirely
   generated file when needed. It never stages the source files or authored
   guides, and refuses to overwrite conflicting unstaged generated-file edits.
   Partially staged source remains partially staged. Git's newline rules are
   respected on Windows.
2. Map staged source changes, including deletions, to relevant authored guides.
   Require a README update/review and an update/review of the affected area.
   The mapping lives in `scripts/check_docs.py` (`AREAS`); unknown source areas
   require review of README and the documentation guide.
3. Block the commit with the relevant guide names when review is missing.
   Unstaged documentation does not satisfy the check. Documentation-only and
   test-only commits do not require artificial prose edits.

If behavior changed, edit the relevant guides and stage them. If an internal
change leaves the instructions accurate, actually review the named guides,
then record the rationale:

```sh
python3 scripts/check_docs.py --staged --review \
  "Reviewed README and the voxel workflow; this changes allocation only, with identical controls and preservation guarantees."
```

This stages `docs/documentation_review.json`, containing the review reason,
reviewed paths and a SHA-256 of the exact staged source patch. Changing the
source again invalidates that receipt. It is a review assertion, not an
automatic claim that prose is correct. The hook can detect omissions and keep
structured data synchronized; it cannot invent reliable workflow explanations.
Do not use a generic review reason to bypass a user-visible change.

Useful commands:

```sh
python3 scripts/check_docs.py --generate       # working-tree shortcut refresh
python3 scripts/check_docs.py --staged         # read-only staged check
python3 scripts/test_docs.py                   # disposable Git integration tests
python3 scripts/check_docs.py --base origin/main  # committed changes only
```

CI checks each new non-merge commit independently and verifies the generated
reference at HEAD, so `--no-verify` does not remove the review requirement.
It does not retroactively enforce the policy on commits predating this tool.
Normal project verification and tests remain required for code changes; this
hook addresses documentation and does not replace them.

## Generated shader sources

GLSL shared between C++ and the GPU tracers lives in `src/shaders`. CMake
embeds it with `cmake/embed_glsl.cmake`: the OpenGL tracer's shader, and
`surface_relief.glsl` for `dcc::relief_glsl` in `dcc_core`. Edit the
`.glsl` files, not the generated `.inc` output.

## Current versus historical documents

Keep current controls in README, VIEWPORT_UX and the focused guides. Link
measurements to their dated workload/platform report instead of presenting an
old timing as a universal guarantee. Preserve historical reports as historical;
do not rewrite their results to match a newer release. Inspect the code and
registered keymap before describing a behavior as implemented.
