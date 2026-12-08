# Building Formwright and how it works

Build steps, the architecture and the headless interface, for developers.
For using the app, see the [README](README.md) and the
[user guide](docs/USER_GUIDE.md).

Start with the [documentation guide](docs/README.md) for technical references
and design notes. See [documentation maintenance](docs/DOCUMENTATION_MAINTENANCE.md)
for the commit hook and review workflow.

Initial architecture decision:
[C++23 versus Rust/C++ bake-off](docs/ARCHITECTURE_BAKEOFF.md).

Accepted decision: [C++23 engine core](docs/ADR-0001-CPP23-CORE.md). The
bake-off is deferred unless measured project evidence warrants reopening it.

## C++ transactional core

The first dependency-free vertical slice lives in `include/dcc/core.hpp`.
It provides strongly typed stable IDs, owned indexed mesh geometry, material/image/object
ownership, typed transactions with validate-before-apply atomicity, inverse
command undo/redo, and a deterministic append-only recovery journal. Journal
records are checksummed and flushed to durable storage; recovery ignores a
truncated or corrupt final record. Recovered sessions intentionally begin with
empty interactive undo history while preserving the exact durable scene.
The version/migration table and atomic save guarantees for `.andcc` packages are
documented in [project format and durability](docs/PROJECT_FORMAT.md).

Meshes own position/normal vertices and triangle indices. Creation validates
finite values, triangle counts, and index bounds. Objects carry translation,
Euler rotation, and scale, mutated with `SetObjectTransform` so visible changes
participate in validation, undo/redo, and recovery. The codec writes geometry
and transforms with exact IEEE-754 bit patterns while still reading original
geometry-less `CM` and identity-transform `CO` journal records.

`Journal::follow(offset)` reads the complete, checksum-valid records that start
at a byte offset and advances that offset past the last one it consumed, so a
second process can tail a journal another process is still writing; a torn or
corrupt tail is ignored and leaves the offset in front of it, exactly as
`recover()` does. `History::adopt()` applies a transaction that is *already*
durable -- it validates, applies, and records the inverse for undo, but never
appends. Together they are what lets the viewport follow an external agent's
edits without echoing them back into the journal.

Build and test with (install the [developer prerequisites](#developer-build) first):

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Default local CMake builds also run the changed-file C++ style gate. Install
`clang-format` when editing project C++ files; see [code style](docs/CODE_STYLE.md).

## Mesh interchange

OBJ remains the dependency-free fallback. glTF 2.0 (`.gltf` and `.glb`) carries
named hierarchy, PBR material factors and textures, cameras, and punctual
lights. The exact, approximate, and intentionally unsupported round-trip rules
are documented in [glTF compatibility](docs/GLTF_COMPATIBILITY.md).

Blender `.blend` files (Blender 2.7x through 5.1) open directly, without
Blender installed: the reader in `src/blend_file.cpp` walks the file through
the struct descriptions (SDNA) each `.blend` carries, and
`dcc/blend_io.hpp` maps the active scene's view layer to the display scene:
collection and parent hierarchy, collection instances, transforms, meshes with
UVs, smooth/flat shading and sharp edges, Principled/Diffuse/Glossy/Emission
materials with packed or neighbouring PNG/JPEG textures (through Separate
Color, Normal Map and Bump nodes), point/sun/spot lights, cameras and the world
colour. Nothing is evaluated: modifiers, geometry nodes, shape keys and
constraints are Blender's own code, so the base mesh arrives and each loss is
reported. Materials painted with the Impasto add-on arrive as formwright paint
layers. `scripts/make_blend_fixtures.py` regenerates the test files.

PTEX is being considered as an optional per-face texture backend. Its proposed
architecture, renderer fit, and topology/remeshing constraints are documented
in [PTEX support](docs/PTEX_SUPPORT.md).

## Developer build

Enable the documentation commit hook once in each checkout:

```sh
python3 scripts/install_hooks.py
```

It refreshes the generated shortcut reference and checks that relevant guides
were updated or explicitly reviewed for the staged source changes. See the
[maintenance workflow](docs/DOCUMENTATION_MAINTENANCE.md).

The native foundation requires CMake 3.22+, Ninja (for the presets), a
C++23-capable compiler, OpenEXR development files, Python 3.9+ with development
headers, and the Python packages in `requirements-dev.txt`. These dependencies
are required even for a headless build. NumPy 2 requires a compatible Python
version; the repository CI uses Python 3.12.

For Debian/Ubuntu, install the native prerequisites before configuring:

```sh
sudo apt-get install build-essential cmake ninja-build python3-dev python3-venv \
  libopenexr-dev clang-format-18
python3 -m venv .venv
. .venv/bin/activate
```

Use a compiler with C++23 support if the system default is too old. Point
CMake at the activated environment with `-DPython_EXECUTABLE="$(command -v python)"`
if it selects a different interpreter.

```sh
python -m pip install -r requirements-dev.txt
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

OpenColorIO is optional; without it, custom color configurations are unavailable.
The viewport additionally needs OpenGL, GLEW, FreeType, and SDL development
packages. On non-Windows systems CMake prefers SDL3 and falls back to SDL2;
Windows uses SDL2. OpenSubdiv is optional. For a headless build, configure with
`-DFORMWRIGHT_BUILD_VIEWPORT=OFF`.

To create a relocatable release archive, configure and build the release preset
first, then install it to a staging directory or invoke CPack directly:

```sh
cmake --preset release
cmake --build --preset release
cmake --install build/release --prefix /tmp/formwright-install
cpack --config build/release/CPackConfig.cmake -G TGZ
```

The archive contains the core library, CLI, headless renderer, optional
viewport, public headers, bundled fonts and material libraries under
`share/formwright`, and the viewport splash image.

Project-owned targets compile with strict warnings-as-errors. Dependency
targets retain their own warning policy. Use the separate `asan` preset for
AddressSanitizer plus UndefinedBehaviorSanitizer, or `tsan` for
ThreadSanitizer where the compiler/runtime supports it; those sanitizer modes
are intentionally mutually exclusive. TSan CI compile-checks the native
module, but does not load it into CPython: an uninstrumented Python host is not
a supported TSan test process. Future standalone native tests can run under
that preset normally.

The `_andcc_buffers` nanobind module is a narrow interop proof, not a scene
model. Its `OwnedNumericBuffer.view()` exposes writable native memory to NumPy
without copying. Every view carries shared ownership of the underlying
allocation, so it remains valid after the wrapper is collected and releases
the allocation when the final view disappears.

The `_andcc_scene` module is the transactional Python scene API. It exposes
distinct `MeshId`, `MaterialId`, `ImageId`, and `ObjectId` types; immutable
entity snapshots; transforms; transaction construction and canonical codec
round trips; scene validation/application; history commit, undo, and redo; and
checksummed journal recovery. Mutations remain command-based so Python follows
the same all-or-nothing validation path as native and headless clients.

```python
import _andcc_scene as dcc

history = dcc.History("session.andcc-journal")
mesh, obj = history.allocate_mesh_id(), history.allocate_object_id()
tx = dcc.Transaction()
tx.create_cube(mesh, "Cube")
tx.create_object(obj, "Object", mesh)
error = history.commit(tx)  # None on success; ValidationError otherwise
history.undo()
history.redo()
restored = dcc.History.recover("session.andcc-journal")
```

## Generated and fuzz tests

`core.generated_properties` deterministically exercises generated transaction
histories against undo/redo state snapshots, random and malformed codec input,
every truncation point of a journal, corrupt journal tails, and randomized
tiled-image writes against a simple linear reference image. This runs in the
normal test suite without extra dependencies.

Clang users can additionally build the opt-in `formwright_fuzz_codec` libFuzzer
target. It checks arbitrary codec bytes for safe rejection or stable canonical
round trips:

```sh
cmake -S . -B build/fuzz -DCMAKE_CXX_COMPILER=clang++ \
  -DFORMWRIGHT_BUILD_FUZZERS=ON -DFORMWRIGHT_ENABLE_ASAN_UBSAN=ON \
  -DFORMWRIGHT_BUILD_VIEWPORT=OFF
cmake --build build/fuzz --target formwright_fuzz_codec
./build/fuzz/formwright_fuzz_codec -max_total_time=30
```

## Tiled RGBA images

`TiledRgbaImage` provides dependency-free, zero-initialized CPU RGBA8 tiles,
including correctly sized edge tiles and deterministic row-major dirty-tile
reporting. CPU memory is owned exclusively by the image. An optional shared
`GpuTileStorage` backend owns opaque GPU allocations; the image releases every
handle on detach, move-assignment, or destruction while retaining the backend
until release is complete.

Synchronization is explicit. CPU writes and declared GPU writes mark only
intersecting tiles, and `sync_to_gpu()` / `sync_to_cpu()` transfer those tiles.
Conflicting edits are rejected until the newer side is synchronized, avoiding
implicit last-writer-wins data loss.

## Concurrency

`Scene`, `History`, `Journal`, and `TiledRgbaImage` are thread-confined unless
all access is externally serialized. `Synchronized<T>` provides the standard
mutex-owning boundary for compound operations and prevents borrowed references
from escaping its callbacks. GPU operations remain on the image's owning
thread so backends can honor graphics-context affinity. The full contract and
TSan test strategy are in [docs/CONCURRENCY.md](docs/CONCURRENCY.md).

## OpenSubdiv

When a CMake OpenSubdiv package exposing its CPU library is available, the
optional `dcc_opensubdiv` target provides uniform Catmull-Clark refinement via
OpenSubdiv Far. `subdivide_catmull_clark()` transfers owned position/index
arrays into OpenSubdiv topology, copies the final level into a new owned `Mesh`,
triangulates its faces, and recomputes normals. Identity and input lifetime are
preserved; malformed indices and unsupported levels are rejected before the
library call. Configure with `-DFORMWRIGHT_BUILD_OPENSUBDIV=OFF` to skip probing.
Without OpenSubdiv installed, configuration succeeds and reports the adapter as
disabled rather than substituting a fake implementation.

## Headless command interface

`formwright_cli` exposes the same transactional scene API without a graphical
session. Pass canonical transactions with repeated `--command` arguments, or
write one transaction per line on standard input. Each input produces one JSON
result containing the complete canonical scene state or a structured decode or
validation error. A nonzero exit status means at least one input failed.

```sh
./build/dev/formwright_cli \
  --command 'CM,1,43756265;CO,2,1,0,43756265' \
  --command 'RO,2,4865726f'
```

Names use UTF-8 bytes encoded as lowercase hexadecimal. The remaining fields
are the canonical transaction format emitted by the core's `serialize()` API.
Add `--journal session.andcc-journal` to durably append successful operations
and recover the prior scene before processing new commands.

### Native Windows viewport

A Windows build uses SDL2's Win32 video backend and creates a native `HWND`;
it does not pass through WSLg, X11, or Wayland. The executable carries a
Per-Monitor V2 DPI-aware application manifest. The developer preset retains a
console for diagnostics, while the release preset uses the Windows GUI
subsystem and opens only the viewport window.

Install these prerequisites on Windows:

- Visual Studio 2022 with **Desktop development with C++** and the Windows SDK
- CMake 3.22 or newer (the Visual Studio installer can provide it)
- Git, Python 3.9 or newer, and [vcpkg](https://github.com/microsoft/vcpkg)
- Python packages from `requirements-dev.txt` in the selected environment

From an **x64 Native Tools Command Prompt for VS 2022**, bootstrap vcpkg once,
set `VCPKG_ROOT` to its absolute directory, then configure and build. Manifest
mode reads `vcpkg.json` and installs the native dependencies automatically.

```bat
git clone https://github.com/microsoft/vcpkg C:\src\vcpkg
C:\src\vcpkg\bootstrap-vcpkg.bat
set VCPKG_ROOT=C:\src\vcpkg
python -m pip install -r requirements-dev.txt

cmake --preset windows-dev
cmake --build --preset windows-dev --target formwright_viewport
ctest --preset windows-dev
build\windows-dev\Debug\formwright_viewport.exe
```

For the console-free application build:

```bat
cmake --preset windows-release
cmake --build --preset windows-release --target formwright_viewport
ctest --preset windows-release
start "" build\windows-release\Release\formwright_viewport.exe
```

The release preset builds a Windows GUI executable, so launching the viewport
does not open a companion terminal. Use `windows-dev`, or explicitly configure
`FORMWRIGHT_WINDOWS_VIEWPORT_CONSOLE=ON`, when console diagnostics are wanted.

#### Publishing a Windows release

The download on the Releases page is built by `.github/workflows/release.yml`,
not on a developer machine. To publish one:

1. Set the version in `project(formwright VERSION ...)` in `CMakeLists.txt`
   (and `vcpkg.json`), and merge that to `main`.
2. Tag the merge commit `v<version>` and push the tag. The workflow refuses a
   tag that does not match the CMake version.
3. The workflow builds and tests the `windows-release` preset, stages
   `formwright-<version>-windows-x64.zip` with a `.sha256` beside it, and
   attaches both to a **draft** release with generated notes.
4. Download the zip, try it on a Windows machine, then edit the notes and
   publish the draft.

The zip unpacks to one folder: the viewport, CLI and renderer, the vcpkg
runtime DLLs and the MSVC runtime (so no redistributable is needed), the
splash, `worlds\`, `resources\materials` and `resources\smart_materials`
where the viewport looks for them beside its executable, the GPL licence,
third-party licences under `licenses\`, and a `release-manifest.json` from
`scripts/release_manifest.py`. The workflow fails if an executable imports a
DLL that is neither in the folder nor part of Windows. To build the zip
without making a release, run the workflow by hand from the Actions tab; the
zip is kept as a workflow artifact.

#### Building native Win32 from WSL

Running the Linux `formwright_viewport` under WSLg still produces a WSLg-decorated
window. To get a normal native Windows window, invoke the Windows MSVC toolchain
and build the `windows-dev` or `windows-release` preset. `cmd.exe` cannot use a
UNC path as its current directory, so use `pushd`; Windows temporarily maps the
WSL share to a drive letter.

The most reliable approach is a short `.bat` file executed by `cmd.exe`:

```bat
@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
set "VCPKG_ROOT=C:\src\vcpkg"
pushd "\\wsl.localhost\Ubuntu\home\USER\path\to\agent-native-dcc" || exit /b 1
cmake --preset windows-dev || exit /b 1
cmake --build --preset windows-dev --target formwright_viewport || exit /b 1
start "" build\windows-dev\Debug\formwright_viewport.exe
```

Replace `Ubuntu`, `USER`, and the repository path as needed. If `where cl`
finds nothing in a normal Windows shell, that does not necessarily mean MSVC
is absent: `cl.exe` is placed on `PATH` by `vcvars64.bat`. Visual Studio's
installer instance records live under
`C:\ProgramData\Microsoft\VisualStudio\Packages\_Instances` and can help locate
a programmatically installed copy.

The Windows presets use the Ninja Multi-Config generator that ships with Visual
Studio, so they need the environment `vcvars64.bat` sets up (it puts `cl` and
`ninja` on `PATH`), and a build compiles every file of a target in parallel.

#### The build script

`scripts/build_windows_native.ps1` does all of it in one command, from WSL or
any Windows shell:

```sh
cd /mnt/c && powershell.exe -NoProfile -ExecutionPolicy Bypass \
  -File '\\wsl.localhost\Ubuntu\home\USER\path\to\formwright\scripts\build_windows_native.ps1' \
  -StageArtifacts -Channel experimental -Label 'EXPERIMENTAL <commit>'
```

It mirrors the tree to `%LOCALAPPDATA%\Formwright\build-stage`, builds the
release preset (`-Configuration Debug` for the developer one), runs tests,
and prints how long each phase took. `-StageArtifacts` copies the exe and its
DLLs to `dist\windows-release` and the Experimental Start-menu launcher's
`bin`; without it, the script only builds and validates. `-SkipPerf` excludes
the timing gates; `-Jobs 4` limits compilation and test concurrency.

The stage is kept between runs, and that is what makes a rebuild cheap.
`robocopy /MIR` copies only files whose size or time changed and keeps their
timestamps, so Ninja recompiles only what an edit reaches. CMake configures only
when there is no build tree yet or when the presets, `vcpkg.json` or the vcpkg in
use changed; a changed `CMakeLists.txt` is Ninja's to notice. `-Clean` throws the
stage away for a from-scratch build. Tests run in parallel, one per core, and
the timing tests (label `perf`) run with nothing beside them. A viewport left
open does not stop the copy: its exe is renamed to `.old` and keeps running.

`scripts/time_windows_build.ps1` measures the script, tests included, in the
situations an edit loop meets; an edit is one appended comment line, put back
afterwards. Before the stage was kept, every run was a clean build under the
Visual Studio generator, 264 s. Measured with 16 hardware threads, MSVC 17.14:

| run | total | build | tests |
| --- | --- | --- | --- |
| clean (`-Clean`) | 92 s | 47 s, plus 8 s configure | 33 s |
| again, nothing changed | 36 s | 0.1 s | 33 s |
| one line in a library source (`src/surface_mesh.cpp`) | 41 s | 6 s | 33 s |
| one line in a viewport source (`src/viewport_ui.cpp`) | 42 s | 7 s | 33 s |
| one line in a header (`include/dcc/surface_sculpt.hpp`) | 50 s | 17 s | 30 s |

These are historical build measurements, not current runtime guarantees.
The build script now reuses successful tests when their executable/script
fingerprint and test arguments are unchanged. Current checkpoint measurements
are recorded in the project status notes. In the measured runs above, most test time
was `surface.dynamic_topology` (25 s). A header recompiles every viewport source, because they all include the
library headers through `src/viewport_common.hpp`. The viewport, once one
8,800-line file that took 34 s to compile on its own, is a `Viewport` class over
a dozen files (`src/viewport_app.hpp` lists them), so an edit recompiles its own
area and a clean build compiles them in parallel.

#### Running Windows builds and tests from WSL

Windows PowerShell is reachable from inside WSL. It is **not on `PATH`**, which
makes it look absent; it lives at a fixed location:

```sh
/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe
```

That is enough to build *and run* the native Windows targets without leaving
the Linux shell, which matters because a Linux run cannot exercise the
platform-specific halves of this codebase at all. Everything inside `#ifdef
_WIN32` is invisible to `ctest --preset dev`, and to the Linux CI jobs with it.

```sh
PS=/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe
REPO='\\wsl.localhost\Ubuntu\home\USER\path\to\formwright'
VCVARS='C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'

# pushd, not cd: cmd.exe cannot use a UNC path as a current directory, and
# pushd maps the share to a drive letter for the duration.
"$PS" -NoProfile -Command "cmd.exe /d /s /c 'call \"$VCVARS\" && set \"VCPKG_ROOT=C:\src\vcpkg\" && pushd \"$REPO\" && cmake --build --preset windows-dev --target dcc_texture_pipeline_tests && popd'"

# Run it the same way. pushd again rather than reusing the drive letter the
# build happened to map: popd releases it, so hard-coding Z: works only until
# it does not.
"$PS" -NoProfile -Command "cmd.exe /d /s /c 'pushd \"$REPO\" && build\windows-dev\Debug\dcc_texture_pipeline_tests.exe & popd'"
```

Both commands above are run verbatim from a Linux shell; the second prints the
test's own output and its exit code is the test's.

One trap worth knowing before it costs an afternoon. **An exception that escapes
`main` gives no message on Windows**, in either configuration: MSVC's terminate
handler reports it as exit code `3` under Debug and `0xC0000409`
(`STATUS_STACK_BUFFER_OVERRUN`) under Release. `0xC0000409` reads like memory
corruption and is usually something far more ordinary. A test that dies silently
this way is best narrowed by adding flushed `std::cerr` markers and finding the
last one printed.

That is exactly how a Windows-only crash in `material.texture_pipeline` was
tracked to `sync_file`: it opened the file `_O_RDONLY` and then called
`_commit`, which is `FlushFileBuffers` and requires a handle opened for writing.
POSIX `fsync` accepts a read-only descriptor, so the transliterated code was
wrong only on Windows, and only there did every project save throw.

#### Troubleshooting: false report that MSVC was missing

In an earlier agent session, a Windows path quoting/escaping issue was reported
to have caused an incorrect conclusion that Visual Studio/MSVC was not installed,
blocking progress on the native Windows build. The exact failing command was
not preserved in this note. Do not treat that earlier conclusion as an established
build prerequisite failure or reinstall Visual Studio based on it.

On this machine, a filesystem check on 2026-09-05 confirmed Visual Studio 2022
Community's `VC\Auxiliary\Build\vcvars64.bat` and the MSVC compiler at
`VC\Tools\MSVC\14.40.33807\bin\Hostx64\x64\cl.exe` beneath
`C:\Program Files\Microsoft Visual Studio\2022\Community`. MSVC is Microsoft's
C/C++ compiler toolchain; Visual Studio is the installed development environment.
These files establish that the compiler is present, but do not by themselves
verify the Windows SDK, dependencies, or a successful build.

When diagnosing from WSL, keep Linux and Windows path syntax separate. Quote
paths containing spaces or parentheses, and avoid passing Windows backslashes
unquoted through Bash. For example, this Bash command invokes Visual Studio's
installation discovery tool using its WSL path:

```bash
'/mnt/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe' \
  -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 \
  -property installationPath
```

If invocation fails, distinguish a quoting or WSL interoperability error from
an actual missing installation. Cross-check the files above or the installer
instance records before concluding that MSVC is absent. Use the discovered
installation path in the `.bat` example, and run `where cl` after calling
`vcvars64.bat` in that same Windows command shell. Prefer a `.bat` file for the
build commands to reduce nested Bash/Windows shell escaping.

The presets deliberately use MSVC's x64 generator. `VCPKG_ROOT` must be set
before configuration; dependency discovery remains graceful for ordinary
Linux presets, where a missing viewport dependency disables only that target.

Regular texture Paint profiling and coverage-cache workload limits are recorded
in the native performance report.

Voxel Stamp now exposes the PBR material/channel controls used by voxel Paint,
previews material on live stamps, and can capture a voxel sculpt into a reusable
local stamp library. The **Material:** row opens the material library: brush
materials in a folding category tree (Metal, Skin & Flesh, Stone & Earth, ...),
with Favourites and Recent on top, type-to-search over names, uses and tags,
and a hover card giving each material's channel values and what it is for.
Its **Smart materials** folder lays wear and dirt over a voxel sculpt from
the sculpt's own edges and crevices, no UVs; **Re-apply** follows later
sculpting. **Import texture folder...** adds a downloaded texture set (ambientCG, Poly
Haven, Quixel naming) as a patterned material voxel Paint lays with relief.
Studio-lit sphere thumbnails throughout.
See [stamp and material controls](docs/painting-sculpting.md) for capture/import,
placement, persistence and preview limits.

Regular Paint also supports image coverage, normal relief from height alphas,
RGB normal-map brushes, and linked normal/height profile painting, with brush
footprint or viewport-stencil projection. See [brush images](docs/BRUSH_IMAGES.md)
for the controls, voxel sculpt counterpart and height semantics.
