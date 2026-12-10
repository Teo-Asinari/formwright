# C++ code style and lint gates

Formwright uses a ratcheted style policy. Existing code is not reformatted in
bulk; every changed project C++ file must meet the policy before it lands.
This keeps diffs reviewable while steadily making the codebase easier to scan.

Compiler warnings follow the same ratchet on Linux. GCC and Clang report
warnings MSVC does not (mostly `-Wsign-conversion` and
`-Wmissing-field-initializers`), and the code is not yet warning-clean there.
Until it is, CI's Linux build, sanitizer and fuzz jobs configure with
`-DFORMWRIGHT_WARNINGS_AS_ERRORS=OFF` so their tests still run. The
non-blocking **Linux warnings** job lists every remaining warning, and the
style check below holds each changed file to `-Werror`. When that job passes,
make it blocking and drop the override from the other jobs. Local builds and
the Windows build keep warnings as errors on.

## Required shape

- Lines are limited to 79 columns (`.clang-format` uses a 79-column limit).
- Use the repository `.clang-format`; do not hand-format around it.
- Prefer small functions with one job, shallow nesting, and no more than five
  parameters. Split policy, validation, mutation, and rendering helpers when a
  function grows beyond those boundaries.
- Keep ownership and lifetime visible in types and scopes. Avoid hidden global
  state, unchecked results, implicit narrowing, and clever multi-statement
  expressions.
- New public APIs require focused tests and a short ownership/error contract.

## Automated checks

Every default local CMake build runs `formwright_local_style`. It checks project
C++ files changed in the latest commit or working tree, including untracked
files. Configure with `-DFORMWRIGHT_LOCAL_STYLE=OFF` to skip it; CI does, since
its style job runs the same checks.
Install `clang-format` 18 locally before changing C++ files; the build reports a
clear error if it is missing. No network service is needed for this gate.
For the optional local complexity gate, install `clang-tidy` and configure
with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`.

```sh
# Check the same files as a normal local build.
python3 scripts/check_style.py --local

# Check staged files before committing.
python3 scripts/check_style.py --staged

# Check an explicit base revision (the CI form).
python3 scripts/check_style.py --base origin/main

# Include the complexity/size clang-tidy gates after configuring a build tree.
python3 scripts/check_style.py --local --tidy-build build
```

The script checks only `include/`, `src/`, and `tests/`. Vendored dependencies,
generated files, documentation, and release exports are outside this policy.
The `.clang-tidy` file enables bug-prone, analyzer, performance, portability,
identifier-naming, function-size, and cognitive-complexity checks.
Function-size and cognitive-complexity findings are errors only in files a
change creates; in existing files every clang-tidy finding is reported but does
not fail the check, so touching an old, long function never blocks a fix. Tests still receive the 79-column and formatting
checks. A weekly `clang-tidy sweep` workflow (also runnable by hand) puts
every file through clang-tidy for the diagnostics the ratchet does not reach.

Surface voxel painting has a separate `sculpt.surface_paint` correctness
entry (`dcc_voxel_surface_paint_tests`). It checks spatial queries against an
uncached mesh, interpolation, back faces, geometry invalidation, exact byte
blending, and stroke undo. `dcc_voxel_paint_bench` remains a manual benchmark:
its timings are evidence to report, not a hardware-dependent correctness gate.

`paint.coverage_index` validates conservative regular Paint UV tile coverage,
projection/mirror cases, invalid geometry and bounded fallback behavior. It is
part of the ordinary correctness suite.
