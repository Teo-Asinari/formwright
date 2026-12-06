# Surface voxel paint — 2026-11-19

The dedicated Paint tool now defaults to **Surface only**. It writes the
voxel samples needed for interpolation on front-facing surfaces, including
outside neighbours, rather than a brush-sized interior volume. Turning the
option off restores **Depth (brush radii)** and the existing penetrating
paint behavior. Material carried by sculpt brushes, stamps and tubes retains
its original behavior. Existing deep paint is preserved.

## Implementation

Three projected column indexes select surface chunks without walking empty
space or solid interiors. Each queried chunk lazily caches unique shading
samples and their contributing vertex normals. A per-brick bitmap removes
overlap between chunks and returns samples in brick order for direct material
writes. Geometry edits invalidate only affected entries; paint-only edits
reuse them. The index does not consume the GPU geometry change report.

On a flat surface, the regression paints 104 samples at radius four and 416
at radius eight: four times the samples for twice the radius. Curved or
folded surfaces can cover more area. Front-facing filtering uses geometry,
not a per-pixel occlusion test between overlapping folds.

The paint channel blender replaces per-byte `lround` calls with equivalent
nonnegative rounding, widening before adding one half to preserve near-tie
results. All 393,216 byte-pair/opacity comparisons match the reference.
Paint-only undo/redo now updates material revision without marking geometry
changed. Button-down, freehand continuation, and line/spline paths all pass
the surface/deep option to the same session implementation.

## Native Windows measurements

MSVC Release on the user's machine, three alternating legacy/current runs.
Each case takes the median of nine warmed dabs; the table gives the median
across the three invocations. The fixture is a signed-distance sphere of
radius 100 voxels. Times include material writes and returned undo records,
excluding fixture construction, undo, stroke aggregation, and rendering.

| Brush radius in voxels | Direction | Legacy deep ms | Current deep ms | Surface ms |
| ---: | --- | ---: | ---: | ---: |
| 8 | axis | 0.487 | 0.155 | 0.060 |
| 32 | axis | 26.417 | 9.424 | 0.971 |
| 32 | tilted | 27.868 | 9.870 | 1.490 |
| 48 | axis | — | 30.345 | 2.743 |
| 48 | tilted | — | 31.569 | 3.488 |
| 64 | axis | — | 69.039 | 5.393 |
| 64 | tilted | — | 72.058 | 6.094 |

Deep cases in this table penetrate one brush radius. Radius 48 is the
interactive maximum; 64 exercises the lower-level API. At radius 48,
surface painting is 9.1–11.1 times faster than deep painting in the same
optimized build. These modes deliberately do different work: deep painting
still writes interior samples that can be exposed by carving. At radius 32,
the complete change is 18.7–27.2 times faster than the legacy deep path.

First visits pay for sample-cache construction. The radius-48 first-dab
medians were 13.051 ms axis-aligned and 8.727 ms tilted. These are first calls
in each case of the ascending-radius suite, not cold application startup
measurements. Geometry extraction was already cached, as it is for display.
No claim about complete input latency or frame rate follows from these dabs.

All 18 legacy deep cases retain identical sample counts and full PBR
transaction checksums in all three pairs. See the
[raw measurements](benchmarks/2026-11-19-surface-paint.csv).

## Validation and installation

- Windows: 94 correctness entries pass, none skipped (91.45 s on the final
  core build). Subsequent viewport-only input/panel rebuilds reuse those
  unchanged tests and pass the complete UI regression.
- Linux Release: 96 entries, zero failures, four unavailable GPU-context
  skips (86.53 s). Formatting checks pass for all 13 changed C++ files.
  The optional clang-tidy check was unavailable locally.
- `sculpt.surface_paint` checks exhaustive mesh/query agreement, negative
  coordinates, sparse distant pieces, front/back surfaces, interpolation,
  geometry invalidation, copy/reset, channel masks, exact blending, area
  scaling, symmetry, and paint-only undo/redo.
- `scripts/verify_voxel_surface_paint.py` runs on an isolated Windows cube:
  a sustained surface stroke writes 2,708 samples versus 50,075 with deep
  paint. Geometry revision stays fixed. Undo/redo, visible mode/depth
  controls, sculpt re-entry, and save/reopen preserve the exact paint hash.
  Surface and reopened screenshots were inspected.

The installed viewport is **EXPERIMENTAL surface-voxel-paint**, for the next
launch. Its SHA-256 matches the tested executable:
`d87316077a0c6d97b2e10646f9a00fcb3e73a14e6fcf151eefe6f8cd38412231`.
The previous executable was retained. No user project or active session was
changed. Temporary fixtures, screenshots, build logs and benchmark scripts
are under `/tmp/voxel-surface-paint-20261119/` and
`/tmp/voxel-surface-paint-*`.

Reproduce the kernel comparison with `dcc_voxel_paint_bench`, correctness
with `ctest -R 'sculpt\.(surface_paint|voxel_material|interactive_session)$'`,
and the viewport checks with the disposable-session script above.
