# Pose: marking a region and transforming it

A remake of 3D-Coat's Pose tool: mark a region of the mesh the way you paint,
then translate, rotate and scale what you marked, with the mark's strength
setting how much of the transform each vertex takes. The surface-mode tool is
now implemented: `P` marks, `G`/`R`/`S` transform, and the viewport exposes a
screen-sized gizmo. The voxel-volume question below remains the reason the
tool deliberately asks the user to convert with `D` rather than doing so
silently.

## What the transform is

Per vertex, with weight `w` from the mark and `T` the gizmo's transform:

    p' = lerp(p, T(p), w)

The *point* is blended, not the matrix. That is what gives the soft skirt at the
edge of a mark instead of a shear line, and it is what the grab brush already
does with `start + offset * w`.

## What already exists

Surface sculpting has nearly all of the parts.

- `SurfaceMesh` carries a per-vertex `float mask` (`include/dcc/surface_mesh.hpp:28`),
  with `set_masks`, and `invert_mask` / `clear_mask` on the session.
- The mask brush accumulates stroke intensity with falloff
  (`SurfaceSculptSession::paint_mask`, `src/surface_sculpt.cpp:929`):
  `m + (target - m) * min(1, rate * w)`. That arithmetic is exactly the
  intensity-weighted mark the pose tool wants. It does not need reinventing,
  only a second field to write into.
- The mask reaches the shader in `v_uv.x` and darkens the surface
  (`src/viewport_gl.cpp:204`). `v_uv.y` is unused, so a second weight field
  visualizes for the cost of widening one vertex attribute.
- `SurfaceSculptSession::Grip { ids, start, weight }`
  (`include/dcc/surface_sculpt.hpp:156`) is already "a weighted vertex set moved
  from recorded start positions". Grab is a pose with a sphere falloff and a
  translation-only transform.

Two gaps. There is no 3D gizmo -- the only manipulator is the 2D atlas one
(`UvXf`, `Viewport::atlas_handle_at`), though its pick / begin / update /
finish-or-cancel shape with a `_before` snapshot is the right template. And
there is no `Mat4` in `dcc::core`; transforms are ad hoc, so pose needs a small
rigid-plus-uniform-scale helper.

## The mark is not the mask

Every brush reads the mask as `w *= 1.0F - mesh_.mask(v)` -- masked means
*frozen*. A pose mark means *moves*. Same field, opposite polarity, and
overloading it would make the tool read backwards against the rest of the app.

So: a separate per-vertex pose weight, and keep it out of `SurfaceEdit` and the
journal. The mark is tool state, not mesh state. Marking runs no dynamic
topology -- it moves nothing -- so vertex ids stay stable while you paint, which
is what makes a plain `vector<float>` indexed by vertex id safe to hold outside
the mesh. The transform itself still commits one ordinary vertex-position undo
record, the same kind grab already produces.

## The open question: must this be surface mode?

Undecided, and it decides the scope of the work.

Posing a voxel volume directly is hard for a specific reason: the forward map
`p -> lerp(p, T(p), w(p))` has no closed-form inverse once `w` varies. Voxel
writes are inverse-mapped -- for each destination cell you need the source
sample -- so a varying-weight deform cannot simply be sampled. The ways out are
forward-splatting and filling the holes it leaves, iterating a numerical inverse
per cell, or deforming a temporary surface and re-voxelizing. All three are real
work and only the third reuses anything.

Two things to establish before choosing:

1. **How 3D-Coat actually does it.** It offers Pose in the voxel room, but
   whether that path deforms the volume or converts behind the user's back is
   not something to assert from memory. Worth checking against its docs or
   behaviour before copying an approach.
2. **What the conversion actually costs here.** The worry is that voxel ->
   surface on entry is too expensive to hide behind a keypress. Unmeasured. The
   measurement to make is `SculptSession::mesh()` into
   `SurfaceSculptSession::from_mesh` at the sculpt sizes in real use -- the UV
   work already showed this tree has 327k-triangle sculpts in play, and the
   round trip back to voxels loses detail besides.

Implemented policy: sculpt enters the surface representation directly. `D`
explicitly converts to voxels; mask and Pose weights survive the round trip,
and `P` from voxels converts back to the restored surface Pose workflow. Pose
deformation itself remains surface-based rather than resampling the field
during every modal update.

## Marking styles

The intensity brush is the one that matters most and the one to build first;
the others are breadth.

- **Brush, intensity.** Accumulating stroke weight, `paint_mask`'s arithmetic.
  A light pass takes a fraction of the transform, which is the whole point.
- **Brush, binary.** Same brush clamped to 1, falloff only at the rim.
- **Rectangle / lasso**, screen space, with a through-vs-front-facing toggle.
- **Connectivity fill** from a click, optionally stopping at a marked ridge.

Plus invert, clear, grow / shrink, and a smooth pass over the weight field. The
smooth pass matters more than it sounds: it is what stops the boundary tearing.

## Order to build

1. Pose weight field, the intensity brush, and its visualization through
   `v_uv.y`. Painting visible before anything moves.
2. The weighted transform on a drag, no gizmo, committing one undo record.
   This proves the deformation and the falloff feel.
3. The 3D gizmo -- translate, rotate, scale about the weighted centroid, with
   screen-space-sized handles like `kAtlasGizmoArmPx`.
4. The remaining marking styles, and grow / shrink / smooth.

1 and 2 are the spine. 3 and 4 should not start until the falloff feels right,
because both are shaped by what that turns out to need.
