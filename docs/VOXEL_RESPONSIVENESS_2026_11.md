# Voxel responsiveness and explicit remesh — 2026-11-18

All acceptance timings below are native Windows Release measurements on the
user's workstation. Linux timings from initial diagnostics are not used as
acceptance evidence. Benchmarks and UI checks use disposable fixtures and
isolated sessions, not a working user project.

## Shipped behavior

- Coarser/Finer (`-` / `=`) and Ctrl+[/] change only the prospective voxel
  size. They show the remesh preview without editing geometry, spatial paint,
  or undo history. The Tool panel distinguishes active and prospective size.
- Apply Voxel Remesh (Ctrl+R) is a separate operation. The panel shows padded
  working cells and estimated target paint samples. Heavy jobs require a
  second confirmation. More than 64 million padded working cells is refused
  before building a replacement. Paint transfer is limited to one million
  output samples and eight million source/target overlaps. Refusal or failure
  preserves the current grid and paint.
- Paint transfers throughout its painted volume, including samples below the
  current surface. Integer refinement copies complete cell footprints;
  fractional changes average overlapping painted samples. All PBR channels
  transfer, with surface-detail IDs treated as categories. Coarsening can
  merge fine color detail; one undo restores the exact original field.
- A grid change is one sculpt undo record. It swaps the old grid and paint
  rather than keeping duplicate before/after snapshots. Earlier paint and
  sculpt strokes remain undoable on their own grids. Renderer chunk caches
  are fully republished after a grid swap.
- Sculpt and voxel-paint minimum radius is 0.75 active voxels, previously
  1.5. Applying a finer grid and undoing/redoing it updates the world-space
  bounds. Preview changes do not change the active brush limits. The old
  384-cell preview ceiling is replaced by explicit execution budgets.
- Frosted UI uses wider, DPI-aware separable diffusion. Its blurred component
  has no RGB separation; edge bending and clear-component dispersion fade
  with frost. Defaults use full frost and zero dispersion. Saved themes also
  receive the revised shader behavior.

## Paint dab benchmark

`dcc_voxel_paint_bench` creates an unchanged signed-distance sphere and times
warm dabs, including material writes and returned undo records, excluding
fixture setup and undo. Three before/after executable pairs were alternated
on Windows. Each row below is the median of those three runs; each executable
itself takes nine warm samples per case. Changes and full PBR checksums match
in all 18 cases.

| Radius / penetration, voxels | Direction | Before ms | After ms |
|---|---|---:|---:|
| 64 / 1 | axis | 44.923 | 4.014 |
| 64 / 1 | tilted | 47.379 | 9.106 |
| 64 / 8 | axis | 59.438 | 18.009 |
| 64 / 8 | tilted | 63.181 | 24.089 |
| 64 / 32 | axis | 162.842 | 119.119 |
| 64 / 32 | tilted | 164.469 | 123.756 |

The paint traversal now uses the finite cylinder's projected bounds and clips
it to occupied volume bounds. A shallow dab no longer scans a cube four
brush radii across on every axis. Deep painting still writes many samples and
returns a large undo record; the shallow-brush improvement is not a promise
of the same speedup at every penetration depth.

## Paint preservation overhead

`dcc_voxel_remesh_bench [target/source voxel-size ratio]` separates source-mesh
assembly, voxelization, target surface extraction, and paint transfer. The
fixture is a 96-cell-across sphere with 86,556 extracted source triangles;
16 sculpt workers. Geometry and transfer figures are measured independently,
so total is their sum, not a GUI interaction latency. Source-mesh assembly is
measured once; the other components are medians of three warmed runs.

The first preservation implementation allocated per-output-cell accumulation
nodes. On the broad painted region, 2x refinement added **678 ms** to **275 ms**
of geometry work. It was not installed. Integer refinement now writes directly
into material bricks. Fractional resampling buckets contributions by brick,
precomputes overlap weights, reuses bucket lookups, and groups cell samples
with stable counting rather than sorting each contribution list.

Final decomposition:

| Refinement | Painted samples before → after | Geometry ms | Transfer ms | Added cost |
|---|---:|---:|---:|---:|
| 2x | 1,248 → 9,984 | 272.629 | 0.299 | 0.1% |
| 2x | 17,208 → 137,664 | 272.629 | 8.838 | 3.2% |
| 2x | 105,740 → 845,920 | 272.629 | 62.455 | 22.9% |
| 1.25x, Finer button | 1,248 → 2,752 | 166.963 | 1.060 | 0.6% |
| 1.25x, Finer button | 17,208 → 37,848 | 166.963 | 17.785 | 10.7% |
| 1.25x, Finer button | 105,740 → 222,569 | 166.963 | 107.431 | 64.3% |

Preserving broad paint fields still adds noticeable work, especially for
fractional grids. It is not free and these numbers do not predict every mesh.
The explicit cost display and refusal limits remain part of the workflow.

## Sculpt brush investigation — still open

The original large-brush signed-distance reconstruction is still the
bottleneck. Windows phase timings identify both region growth and settlement
as significant, in addition to dense seeding. Surface-band seed lists,
coordinate-sorted vectorized stencils, and neighbor-vectorization did not
produce repeatable overall improvements in alternating Windows runs. A lower
sweep cutoff changed density checksums. These prototypes were removed; this
checkpoint does not change the production sculpt-brush calculation or claim
quadratic scaling. F2 remains open for a structural redesign.

## Verification and reproduction

Native unit coverage includes integer/fractional paint transfer, negative
coordinates, all PBR values/detail categories, output-budget rollback, exact
paint/grid undo and redo, earlier history across grid changes, renderer chunk
republication, and keyboard ownership over an open Outliner/retained Paint.

The input regression `scripts/verify_voxel_remesh_preservation.py` exercises
preview-only changes, explicit and confirmed remesh, unsafe-job refusal,
paint hashes, grid-dependent brush bounds, save/reopen, and minimum-radius
sculpt/paint strokes. `verify_voxel_size_view.py` now explicitly applies the
preview before expecting the active spacing to change.

Build/check on Windows:

```powershell
powershell -File scripts/build_windows_native.ps1 -SkipStartMenu -SkipPerf -Jobs 4
# Executables live under:
# %LOCALAPPDATA%\Formwright\build-stage\build\windows-release\Release
.\dcc_voxel_paint_bench.exe
.\dcc_voxel_remesh_bench.exe
.\dcc_voxel_remesh_bench.exe 0.8
```

The final acceptance status and installed label are recorded in `STATUS.md`.
Raw Windows evidence is under
`%LOCALAPPDATA%\Formwright\bench\diffuse-brush` and local diagnostic logs under
`/tmp/formwright-windows-*`. No artifacts or user data are added to Git.
