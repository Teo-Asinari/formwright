# Mesh decimation: baseline (2026-11-22)

Step 3 of the [voxel-first workflow](VOXEL_FIRST_WORKFLOW.md) needs the
voxel surface brought down to a shippable, unwrappable triangle count before
automatic UVs and the bake. `decimate_mesh` (`src/mesh_decimate.cpp`) does
it by quadric error edge collapse (Garland and Heckbert). Numbers from
`tests/bench_mesh_decimate.cpp` on the native Windows Release build; raw
results in
[benchmarks/2026-11-22-mesh-decimate.csv](benchmarks/2026-11-22-mesh-decimate.csv)
(the sculpts as built, 34-68k triangles) and
[benchmarks/2026-11-22-mesh-decimate-256.csv](benchmarks/2026-11-22-mesh-decimate-256.csv)
(re-voxelized at 256 across, 211-603k triangles).

## What it does

- Cheapest collapse first; each merged vertex goes where it best keeps the
  planes of the triangles it replaces, so flat areas thin out first and
  creases, corners and relief last.
- Topology is kept: the link condition, no inner edge between two border
  vertices, and no two triangles over the same three vertices, so no handle
  or hole closes and nothing pinches or folds. A torus decimated as far as
  it goes stays a torus (20 triangles).
- No collapse turns a triangle more than 60 degrees or leaves one worse than
  quality 0.15 unless it was already worse; open borders are held by
  weighted planes; edges with more than two triangles hold still.
- Stops at a triangle target, or optionally an error limit (a fraction of
  the bounding-box diagonal); progress callback and cancel follow
  `unwrap_xatlas`'s. Normals are remade, area-weighted. Deterministic.
- Vertices are taken as indexed, so a voxel surface's pinch copies stay
  apart and the result stays manifold.

## What was measured

Each sculpt is brought to a triangle budget two ways: **decimated**, and
**re-extracted** from voxels coarse enough to land on the same budget (the
stand-in the [unwrap baseline](UV_UNWRAP_BASELINE.md) used). Both are
measured against the full sculpt:

- **dist / max**: distance from the sculpt's vertices to the result, mean and
  largest; **back**: largest distance from the result's vertices back to the
  sculpt. All in % of the bounding-box diagonal.
- **nrm / nrm95**: degrees between the sculpt's normal and the result's
  shading normal at the nearest point, mean and 95th percentile.
- **map / map95**: the same after baking the sculpt's normals to a 1024²
  world-space normal map on the result (Smart UV Project) and reading it
  back: the detail an export keeps.
- **miss**: covered texels whose bake ray found no sculpt in the cage.

## Results (256 voxels across)

| mesh | method | from | tris | ms | dist% | max% | nrm | nrm95 | map | map95 | miss% |
|---|---|---|---|---|---|---|---|---|---|---|---|
| creature | decimate | 211k | 20k | 647 | 0.004 | 0.05 | 1.4 | 4.0 | 0.47 | 1.3 | 0 |
| creature | re-extract | 211k | 20k | 420 | 0.044 | 0.74 | 2.1 | 6.8 | 0.47 | 1.3 | 0 |
| ring | decimate | 372k | 20k | 1464 | 0.003 | 0.02 | 0.7 | 1.6 | 0.26 | 0.6 | 0 |
| ring | re-extract | 372k | 20k | 684 | 0.025 | 0.06 | 0.8 | 1.9 | 0.26 | 0.6 | 0 |
| kitbash | decimate | 444k | 20k | 1335 | 0.000 | 0.01 | 0.7 | 3.8 | 0.47 | 2.2 | 0 |
| kitbash | re-extract | 444k | 20k | 756 | 0.064 | 0.79 | 3.1 | 17.8 | 0.62 | 3.1 | 0 |
| rock | decimate | 603k | 10k | 3044 | 0.020 | 0.31 | 4.1 | 12.6 | 1.55 | 3.9 | 0.01 |
| rock | re-extract | 603k | 10k | 1094 | 0.177 | 3.42 | 7.6 | 31.0 | 2.81 | 8.2 | 0.41 |
| rock | decimate | 603k | 20k | 2708 | 0.009 | 0.27 | 3.1 | 9.4 | 1.49 | 3.7 | 0 |
| rock | re-extract | 603k | 20k | 1099 | 0.096 | 3.42 | 5.5 | 21.2 | 2.15 | 5.1 | 0.14 |

10k and 40k budgets, and the sculpts as built, read the same way (see the
CSVs).

## What it says

- **Decimation keeps the shape about ten times better** at the same budget:
  mean distance 8-100x lower, worst case 3-80x lower. Re-extraction rounds
  off hard edges (kitbash) and loses the rock's bumps (worst case 3.4% of the
  diagonal against 0.3%).
- **The bake gets back most of the rest.** Through a 1024² normal map the
  decimated meshes stay within 0.3-1.6 degrees mean, and the bake misses
  almost nothing (at most 0.01% of texels; re-extraction up to 0.41% on the
  rock, where its surface strays outside the cage).
- **On smooth forms the bake hides the difference** (creature, ring: same
  mapped error both ways); it matters on hard edges and busy relief, which
  is where re-extraction falls apart.
- **Hard edges are the decimator's weak spot for shading**: smooth normals
  across the kitbash's creases leave a 95th percentile of 4 degrees before
  the bake and 2.2 after. Split normals at creases (or a crease-aware
  bake) would fix it; not needed for the first export.
- **Time**: 0.6-3 s for 211-603k triangles, single-threaded; a 770k sphere
  takes about 3.7 s (`dcc_mesh_decimate_tests speed`). Most of it is the
  priority queue churning stale entries (3.7M pops for 378k collapses), not
  the checks. If export time matters, the lever is batched passes over
  independent collapses (meshoptimizer's approach) or an indexed heap.
- The bench's re-extraction times are lower only because the voxels are
  coarser; the full export decimates once from the sculpt's own surface.

## Not yet measured

- Re-running `dcc_uv_unwrap_bench` on decimated meshes: decimated triangles
  are uneven in size and shape, unlike the stand-ins, which may change the
  unwrap's chart counts, stretch and time.
- The user's own sculpts (the 3DCoat sculpt and the Substance limb of the
  unwrap baseline): pass them on the command line.
