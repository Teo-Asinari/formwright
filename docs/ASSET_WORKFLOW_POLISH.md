# Asset workflow polish

User direction, 2026-11-10: concentrate on sculpting, UV editing/retopology,
normal baking and PBR texture painting. Polish these workflows to a high
standard before resuming unrelated expansion or renderer parity work.

The acceptance path is an asset, not a tool inventory:

**Sculpt → low-poly mesh → seams/unwrap → normal bake → PBR paint → export → reopen.**

Use one organic fixture and one hard-surface fixture, including transformed
and parented objects. Record the precise input sequence, screenshots, timings
and exported results. A feature is not finished merely because its core
algorithm passes an isolated test. Subjective brush feel and asset quality
remain explicit human validation items.

## Current evidence

| Area | Implemented | Main remaining acceptance work |
|---|---|---|
| Sculpt | Surface/voxel sessions, masks, symmetry, brush controls, undo/recovery, transform-preserving commits, mesh-scaled voxel defaults and active cell-size view | Brush feel, predictable mode transitions, and latency on representative meshes (the ~0.2 ms Clay Strips gate miss is accepted as inconsequential) |
| UV | Strict seam unwrap plus explicit automatic alternatives, island transforms, black topology/cyan selection, per-triangle density/stretch display | Exercise real curved/hard-surface assets through seam edits, packing, invalid unwraps, undo and project reopen |
| Retopology | Mesh editing and voxel/surface extraction provide related primitives | Production retopology is absent; establish a small usable workflow with surface snapping and deliberate edge flow rather than treating extraction as finished topology |
| Baking | High-to-low projection, tangent-space normals/height, AO/curvature/thickness/IDs, bake-detail layer and texture export conventions | Transform correctness, tangent/seam consistency, source selection, controllable quality, projection feedback and cancellation |
| PBR paint | Channels, layers, fills, masks/generators/filters, seam-aware projection, undo, project persistence and export presets | Verify the full layered workflow for consistency, discoverability, responsiveness and exported texture fidelity |

Evidence comes from `docs/SCULPT_TOOL_INVENTORY.md`,
`docs/painting-sculpting.md`, `docs/UV_ATLAS_NOTES.md`,
`src/viewport_paint.cpp`, `include/dcc/baking.hpp`, and
`include/dcc/texture_export.hpp`. These are implementation findings, not a
claim that the full asset loop has been validated.

## Ordered work

1. **Reproducible asset loop and correctness blockers.** Prepare the two
   benchmark assets and an isolated input-driven acceptance script. Follow
   geometry, UVs, transforms, bake source, layers and textures through undo,
   mode transitions, save/reopen and export. Fix reproduced corruption,
   movement, stale results and data loss first.
2. **Sculpt interaction quality.** Check stroke starts/ends, spacing,
   pressure, radius/strength adjustment, masks, symmetry and voxel/surface
   conversions at multiple object scales. Measure warm brush latency and
   committed geometry, then tune from evidence and human comparison.
3. **UV and retopology workflow.** Test seam selection, path feedback,
   strict unwrap failures, chart packing, density targets and island editing
   on both assets. Define and implement a first manual retopology slice:
   source visibility, surface-constrained vertices/faces, selection, symmetry
   and undo, with useful topology and predictable snapping as acceptance.
4. **Normal-bake reliability and control.** Verify mirrored UVs, hard edges,
   triangulation, nonuniform/negative and parent transforms, close surfaces,
   projection misses and gutters. Make source/target, resolution, cage/ray
   reach and normal convention visible. Preserve work on cancellation or
   failure, and compare the exported normal result in a consuming renderer.
5. **PBR painting finish.** Carry a baked asset through brush strokes,
   fills, masks, generators, channel blends, layer order, undo/recovery and
   export. Check seam continuity, normal/height composition, linear versus
   color data, packed-channel presets and consistency between preview and
   reopened/exported textures.

## First baking investigations

The first benchmark pass reproduced and corrected stale bake reuse after
object transforms. World-space bake normals now use the same inverse-transpose
matrix as the renderer. Bake refresh preserves the paint history and active
layer, and mask-effect caches use the successful bake generation. A retained
Paint session no longer intercepts Object/UV-mode undo or redo. The hard-surface
input regression checks nonuniform/mirrored scale, idle reuse, paint history
and exact world-normal map restoration after scene undo. Baking is deferred
until an object transform gesture finishes.

The full-loop regression, `scripts/verify_workflow_asset.py AGENT_DIR
FIXTURE_DIR organic|hard-surface`, carries either benchmark through bake,
a layered stroke, save, PNG export, reopen and re-export, then moves the
high-poly. It found that a visible high-poly source (which encloses the
low-poly) blocked every stroke and hid the paint; Paint mode now sets the
bake source aside for display and the brush prepass. It also found the bake
source was not saved; project format 39 stores it with the paint stack.
Exported normals are checked against the bake and against OpenGL Y+ using
the organic bump slopes. Evidence PNGs land in `FIXTURE_DIR/evidence-<asset>`.

`scripts/verify_workflow_parented.py` (same arguments) parents the pair
into a collection, rotates and scales it, and checks tangent-space
invariance, undo/redo and reopen. It found bake reach (cage, AO, curvature,
ray lift) sized from the world bounding box, so rotation alone changed the
height map; reach now uses a rotation-invariant size.

Remaining investigations:

- Extend the transform checks to parented assets and the organic benchmark.
  Check resolution changes, entry/exit and project reopen. Transform
  invalidation currently uses the scene transform revision conservatively;
  investigate narrowing it to relevant source/target changes as part of
  responsiveness work.
- Interactive high-to-low maps are capped at 1024 px and self bakes at
  512 px. Cage, sampling and dilation exist in `UvBakeOptions`, but the
  viewport currently supplies defaults. Establish a visible quality workflow
  before claiming high-resolution baking polish.
- Bake-source cycling currently triggers work immediately. Check explicit
  source selection, progress/cancellation and failure rollback on large
  source meshes before expanding the number of bake operations.

### Reproduce the initial bake benchmark

Generate assets with:

```sh
python3 scripts/make_workflow_fixtures.py /tmp/formwright-workflow-fixtures
```

This writes `organic.obj` and `hard-surface.obj`, each with named low/high
objects. Use an isolated hidden viewport and working directory; never point
the verifier at a user's live app:

```sh
build-gl/formwright_viewport --headless --agent /tmp/workflow-agent \
  /tmp/formwright-workflow-fixtures/hard-surface.obj
python3 scripts/verify_workflow_bake.py /tmp/workflow-agent
```

The verifier changes disposable object transforms and layers. Agent `state`
reports `paint_bake`: current/stale status, generation, source/target,
paint-history counts and CPU map dimensions/hashes. Each map's `samples`
contains RGBA values at `(u,v)` for four columns `.125/.375/.625/.875` and
two rows `.25/.75`, in row order. Reading this diagnostic never triggers a
bake. Sampling/hashing is done only for explicit state requests.

The first reproduced failure kept generation 1 and identical map hashes as
the transform revision advanced from 2 to 4. The integration test subsequently
found retained paint history consuming Object undo, which is covered by the
keyboard-routing unit test as well as the map-restoration check. These are
initial F1 checks, not completion of the entire asset benchmark.

## Quality gates

- No unexplained object movement, destructive fallback, or loss of UV/layer
  work when changing modes. Failed/cancelled operations leave prior state
  intact, and edits have coherent undo/redo and save/reopen behavior.
- Controls expose the state they change, remain discoverable, and preserve
  keyboard ownership. Measurements use the actual active data.
- Frame budgets use named fixtures, recorded hardware, warm-up and measured
  stroke distributions. A timing failure stays open until measured resolved.
- UV and normal-map checks include real rendered/exported pixels, not only
  internal values. Exported textures must reproduce the intended material.
- Keep unresolved subjective checks in the human-validation queue with an
  exact scene and procedure; do not substitute a parity checkbox for them.
