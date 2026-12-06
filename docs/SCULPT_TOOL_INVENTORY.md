# Sculpt tool inventory: Formwright, Blender, and 3DCoat

Comparison baseline: 2026-09-29, `main` at `67f6ebc`.
Later implementation batches are recorded below. This baseline inventory
is not a current control reference: see [surface sculpting](SURFACE_SCULPTING.md),
[voxel sculpting](VOXEL_SCULPTING.md), and
[workflow notes](painting-sculpting.md) for the current tools and settings.
In particular, screen-pixel detail, explicit voxel remeshing, and deferred wire
stamp previews have landed since the baseline comparison.

This document compares the sculpting capabilities exposed by Formwright with the
documented toolsets in Blender and 3DCoat. It is an implementation inventory,
not a claim that tools with similar names have identical feel or output.

## Status key

| Mark | Meaning |
| --- | --- |
| ✅ | Implemented as an interactive Formwright sculpt tool |
| 🟨 | Partially covered, available only in one sculpt representation, or only approximated by another tool |
| ❌ | Not implemented in Formwright sculpting |
| N/A | Available elsewhere in Formwright, but not integrated into the sculpt workflow |

## Sources and scope

The competitor inventory comes from official documentation:

- [Blender 5.2 LTS sculpting overview](https://docs.blender.org/manual/en/latest/sculpt_paint/sculpting/index.html)
- [Blender sculpt toolbar](https://docs.blender.org/manual/en/latest/sculpt_paint/sculpting/toolbar.html)
- [Blender 5.0 Essentials brush catalog](https://docs.blender.org/manual/en/5.0/sculpt_paint/sculpting/brushes/brushes.html)
- [Blender Dyntopo](https://docs.blender.org/manual/en/latest/sculpt_paint/sculpting/tool_settings/dyntopo.html)
- [Blender trim gesture tools](https://docs.blender.org/manual/en/latest/sculpt_paint/sculpting/tools/trim_tools.html)
- [Blender auto-masking](https://docs.blender.org/manual/en/latest/sculpt_paint/sculpting/controls.html)
- [3DCoat voxel tools](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/voxel-mode/voxel-tools/)
- [3DCoat surface tools](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/surface-mode/surface-tools/)
- [3DCoat surface tools on voxels](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/voxel-mode/surface-tools-on-voxels/)
- [3DCoat voxel object tools](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/voxel-mode/voxel-objects-tools/)
- [3DCoat brush engine](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/brush-engine/)
- [3DCoat sculpt brush options](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/sculpt-brush-options/)
- [3DCoat surface mode overview](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/surface-mode/)

3DCoat's manual mixes current Brush Engine tools, retained legacy tools, and
workflow commands in the same sculpt-room palettes. This inventory groups
closely related variants rather than treating every preset as a separate
engine requirement. Blender's catalog similarly contains multiple Essentials
assets backed by the same brush type; those presets are grouped where the
underlying capability is the same.

The Formwright side was checked against
[`voxel_sculpt.hpp`](../include/dcc/voxel_sculpt.hpp),
[`sculpt_shapes.hpp`](../include/dcc/sculpt_shapes.hpp),
[`surface_sculpt.hpp`](../include/dcc/surface_sculpt.hpp), and the viewport
bindings in [`viewport_sculpt.cpp`](../src/viewport_sculpt.cpp).

## Formwright today

### Voxel sculpt

- Brushes: Add, Subtract, Smooth, Flatten, Inflate, Crease, Clay Add, and
  Clay Strips.
- Shape stamps: Sphere, Box, Cylinder, Cone, and Torus. Each can union or
  subtract from the volume.
- Tube tool: add or subtract a pressure-sized capsule stroke, including into
  open space. The stroke lags the pointer and converges on it, with a
  translucent ghost over the span it has yet to write.
- Grab tool (`SculptSession::grab_to`): the clay within the brush radius of
  the press follows the pointer across the plane facing the camera; with
  Ctrl at the press it is pushed away from the camera by the drag's length
  instead, pressing a dent. Each
  frame rebuilds the held region from the clay as it was before the stroke,
  pulled back along a smoothstep displacement, so the result depends on the
  pointer's position, not its path, and dragging back restores it. Pulls
  longer than 0.4 radii are taken in steps along the straight line, so a
  long pull stretches a horn out instead of folding; the reach is capped at
  six radii. Voxel paint rides with the clay; mirror symmetry applies.
  Each step is inverted by Newton's method. The pull-back is solved on a
  lattice (up to every fourth cell) and interpolated; lattice cells whose
  sources lie in all-clay or all-air bricks take that value whole, and cells
  where interpolation bends (the surface shell, stretched clay) are solved
  exactly, so nothing facets. On a 0.0104 grid with a 0.3 radius, a one-unit
  pull costs about 9 ms a frame (worst 14 ms) on 16 threads.
- Controls: radius, strength, spacing, three falloffs, pressure strength/size,
  inversion, and X/Y/Z symmetry in the viewport (`x`, `Shift+Y`, `Shift+Z`).
- Stroke modes: freehand, line and spline (`M`), the latter two placed with a
  live preview and resampled into ordinary dabs.
- Sparse volumetric editing, incremental surface extraction, undo/redo, and
  adjustable voxel resolution.

### Surface sculpt

- Brushes: Draw, Draw Sharp, Clay, Clay Strips, Smooth, Flatten, Inflate,
  Crease, Pinch, Scrape, Fill, fixed-height Layer/Plateau, Grab, Snake Hook,
  Mask, Pose, and topology-only Subdivide/Collapse.
- Dynamic topology: split and collapse, relative or constant detail, or off;
  `Shift+Q` selects combined, subdivide-only, or collapse-only refinement.
- Mask paint, erase, invert, clear, smooth, and a through-object box gesture.
- Pose weights with paint, erase, smooth, invert, and clear, followed by
  translate, rotate, or uniform scale with axis constraints and a gizmo.
- Controls shared with voxel sculpt: strength, spacing, falloff, pressure,
  inversion, and composable X/Y/Z symmetry. Topology auto-masking can restrict
  a stroke to the connected part under its first dab.
- Exact per-stroke undo/redo and crash-recovery journal support.

### Representation workflow

`D` converts between voxel and dynamic-topology surface sculpting. This gives
Formwright a practical volumetric remesh path, but it is not yet a dedicated
one-click surface remesh command with preservation options. Shape stamps and
tubes exist only in voxel mode; Grab exists in both; Mask, Snake Hook, and
Pose exist only in surface mode.

## Core brush comparison

| Capability | Blender | 3DCoat | Formwright | Gap or qualification |
| --- | --- | --- | --- | --- |
| Draw/add and subtract | Draw | Grow, Carve, Build | ✅ | Native in both Formwright representations; Ctrl/invert reverses direction. |
| Clay | Clay | Vox Clay, Surface Clay | ✅ | Native in voxel and surface modes. |
| Clay strips/rake-like buildup | Clay Strips | Scratches, Mud, clay presets | ✅ | Square Clay Strips exists; there is no alpha-driven rake or noisy Mud variant. |
| Smooth | Smooth | Smooth and several smoothing variants | ✅ | Basic smoothing exists in both modes. |
| Flatten | Flatten/Plane | Flatten, Scrape | ✅ | Basic local plane flattening exists. |
| Inflate/deflate | Inflate | Expand | ✅ | Native in both modes and invertible. |
| Crease | Crease | Pinch-family tools | ✅ | Formwright Crease combines a narrow cut with pinching. |
| Grab/move | Grab | Move/Shift | ✅ | Surface Grab, and the voxel Grab tool (path-independent, paint rides along). |
| Snake extrusion | Snake Hook | Snake Clay/Snake | ✅ | Surface Snake Hook; voxel Tube covers a related volumetric workflow. |
| Mask/freeze paint | Mask | Freeze | 🟨 | Surface only; no voxel mask/freeze and no gesture-based masks. |
| Pose deformation | Pose | Pose | 🟨 | Translate, rotate, and uniform scale are implemented on surface meshes only. |
| Primitive add/subtract | Add Object tools | Primitives | ✅ | Voxel Sphere/Box/Cylinder/Cone/Torus stamps support union and difference. |
| Freehand tube/capsule | — | Toothpaste, Muscle, Snake | ✅ | Voxel Tube provides the basic volume-building behavior, with a stabilized trailing stroke, translucent shape preview and bounded pressure taper; without editable profiles or muscle modes. |

## Blender inventory

### Brush types and Essentials assets

| Blender capability | Formwright | Notes |
| --- | --- | --- |
| Draw | ✅ | Draw on surfaces; Add/Subtract on voxels. |
| Draw Sharp | ✅ | Dedicated sharp-falloff surface Draw with inward pinch. |
| Clay | ✅ | Voxel and surface. |
| Clay Strips | ✅ | Voxel and surface. |
| Clay Thumb | ✅ | Clay toward a plane that tilts up ahead of the stroke as it goes; presses gently behind. Surface only. |
| Layer/fixed-height buildup | ✅ | Layer: a fixed height along each vertex's own normal from where the stroke found it. Plateau keeps the flat, one-plane version. Surface only. |
| Inflate/Deflate | ✅ | Voxel and surface. |
| Blob | 🟨 | Inflate/Add are close for simple buildup; there is no distinct magnification behavior. |
| Crease presets | ✅ | One Crease implementation rather than separate polish/sharp assets. |
| Smooth | ✅ | Basic smoothing; inverted Smooth sharpens in a bounded way. |
| Flatten/Contrast and Plateau | 🟨 | Flatten and Plateau (one plane locked per stroke) exist; no Contrast. |
| Fill/Deepen | 🟨 | Fill (or inverted, deepen) with the cavity auto-mask (Shift+C) acts only in hollows; not a dedicated brush. Surface only. |
| Scrape/Fill and Trim brush | 🟨 | Flatten approximates plane projection, but there is no directional scrape/trim depth workflow. |
| Scrape Multiplane | ✅ | Multiplane Scrape: two planes at 120 degrees cut a ridge along the stroke, or a valley inverted. Surface only; the plane angle is fixed. |
| Pinch | 🟨 | Crease pinches while cutting; there is no standalone tangential Pinch brush. |
| Grab | ✅ | Surface brush, and voxel Grab tool. |
| Elastic Deform | 🟨 | Exposed as Elastic Grab in the palette, Tool panel and search. Grab mode only: a regularised Kelvinlet pull that keeps volume and fades smoothly over four radii. No twist, bend or scale modes. Surface only. |
| Snake Hook | ✅ | Surface only. |
| Thumb | ✅ | Pushes along the stroke and flattens what it pushes. Surface only. |
| Pose | ✅ | Surface weight painting and modal translate/rotate/scale. |
| Nudge | ✅ | Pushes the surface along the stroke, within the surface. Surface only. |
| Rotate brush | ✅ | Turns what was under the first dab about its normal as the pointer circles it; symmetry copies turn with it. Surface only. |
| Relax Slide | 🟨 | Relax evens the mesh across the surface without changing its shape; there is no slide mode. Surface only. |
| Boundary | ❌ | No deformation constrained to an open boundary. |
| Cloth brush | ❌ | No local cloth simulation brush. |
| Density | ✅ | Subdivide and Collapse brushes paint density up or down; Alt+Q flood-fills the whole surface to the detail size. |
| Mask | ✅ | Surface paint/erase/invert/clear/smooth. |
| Draw Face Sets | ✅ | Face Sets brush: a new set per stroke, Ctrl grows the set under it. Sets survive dynamic topology, undo, committing and saving; surface only. |
| Multires displacement erase/smear | ❌ | No multiresolution sculpt representation. |
| Paint and Smear in Sculpt Mode | N/A | Formwright has a separate texture-paint mode, not sculpt-mode color-attribute painting. |

### Toolbar and workflow tools

| Blender capability | Formwright | Notes |
| --- | --- | --- |
| Add Cube/Cone/Cylinder/UV Sphere/Icosphere | 🟨 | Voxel stamps cover cube, cone, cylinder, and sphere as volume operations; they are not separate mesh-object creation inside surface sculpt. |
| Box/Lasso/Line/Polyline Mask | ✅ | All four shapes, through the mesh, one undo record each; Ctrl erases. Surface only. |
| Box/Lasso/Line/Polyline Hide | ✅ | Shift+M then M: hide (Ctrl reveals) by any of the four shapes. Surface only. |
| Box/Lasso/Line/Polyline Face Sets | ✅ | Shift+M then M twice: each gesture makes a new face set. Surface only. |
| Box/Lasso/Line/Polyline Trim | ❌ | Voxel shape subtraction is available, but there are no view/surface-oriented gesture Booleans. |
| Line Project | ✅ | Shift+M to the line, M to project: everything past the line goes flat onto the plane it sweeps along the view, mask-aware, one undo record. Surface only. |
| Mesh Filter | ✅ | Shift+F: Smooth (negative enhances), Inflate, Scale, Sphere, Random, Relax and Sharpen over the unmasked surface, set live by a sideways drag, one undo record. Surface only. |
| Cloth Filter | ❌ | No cloth simulation. |
| Color Filter and Mask by Color | ❌ | Sculpt masks are not derived from color, and sculpt has no color filter. |
| Edit Face Set | 🟨 | Hide, isolate, mask, grow and shrink by face set (H, Shift+H, K, Shift+K, Ctrl+Shift+K); a face set from the mask or per loose part (Ctrl+Alt+K, Alt+Shift+K). No face-set boundary smoothing or delete-geometry. |
| Move/Rotate/Scale selected sculpt area | ✅ | Pose supplies these for a weighted region; object transforms also exist outside sculpt. |
| Annotate tools | ❌ | No sculpt annotations. |

### Topology, masking, and control

| Blender capability | Formwright | Notes |
| --- | --- | --- |
| Dyntopo subdivision and collapse | ✅ | Surface mode splits and collapses locally. |
| Relative detail | 🟨 | Formwright is relative to brush radius, not screen pixels/zoom. |
| Constant detail | ✅ | World-space constant edge length. |
| Brush detail | ✅ | Formwright' relative mode follows brush radius. |
| Manual detail and flood fill | ✅ | Alt+Q retessellates the whole surface to the edge the current detail and brush would leave, one undo record. |
| Selectable refine method | ✅ | `Shift+Q` cycles subdivide+collapse, subdivide-only, and collapse-only; dedicated topology brushes are also available. |
| Topology rake | ❌ | No edge-flow alignment along the stroke. |
| Voxel remesh | 🟨 | Surface-to-voxel conversion and extraction rebuild topology, but lacks a dedicated remesh preview, preservation controls, and direct surface result workflow. |
| Multiresolution sculpt | ❌ | No coarse-to-fine subdivision levels or displacement propagation. |
| X/Y/Z mirror symmetry | ✅ | Both representations expose composable X/Y/Z symmetry. |
| Radial/tile symmetry and symmetrize | 🟨 | Radial symmetry (O: 2-16 copies, Shift+O axis) combines with the X/Y/Z mirrors for every surface brush, grab and snake hook; Alt+X/Y/Z symmetrizes (Shift for the negative side) as one undo record. No tiling; surface only. |
| Auto-masking | ✅ | Shift+C cycles connected topology, cavity (and inverted), boundary, view normal, occlusion and face set; the brush can combine them. Surface only. |
| Face sets and Expand | 🟨 | Face sets are in (brush, gestures, hide/isolate/mask by set, auto-masking); Expand is not. |
| Hide/show geometry | ✅ | Per-triangle hiding by gesture or face set, invert and show all; hidden parts leave drawing, picking and brushes. Surface only. |

## 3DCoat inventory

### Voxel tools

| 3DCoat capability | Formwright | Notes |
| --- | --- | --- |
| Vox Clay, Grow, Build, Carve | ✅ | Covered by Clay Add, Add/Subtract, and inversion. |
| Smooth | ✅ | Basic smoothing. |
| Fill | 🟨 | Fill deposits up to the plane fitted under each dab; it is not yet cavity-aware. |
| Blob | 🟨 | Add/Inflate are similar for simple volume buildup, without Blob-specific filling controls. |
| Sphere | ✅ | Sphere stamp supports add/subtract; Tube covers dragged capsule-like volume. |
| 2D-Paint/planar volume painting | ❌ | No camera- or user-plane thickness painting with alphas. |
| Plane/cutoff | ❌ | No arbitrary-plane volumetric cut/fill tool. |
| Scrape | ✅ | Standalone Scrape cuts only down to the fitted plane, and Fill only up to it; each inverted is the other. |
| Pinch | ✅ | Standalone voxel Pinch draws the surface across itself toward the dab's axis; inverted it spreads. |
| Vox Hide/cell hide | ❌ | No partial voxel visibility or hidden-volume state. |
| Copy merged volume | ❌ | No brush that copies the merged scene into the active volume. |
| Voxel paint while sculpting | ❌ | Texture paint is separate and does not attach PBR values to voxel samples. |

### Surface brushes and repair tools

| 3DCoat capability | Formwright | Notes |
| --- | --- | --- |
| Clay, Draw, Buildup, Expand | ✅ | Core behaviors are covered. |
| Clay Fast/Rapid variants | 🟨 | Core buildup exists; no separately tuned fast variants. |
| Flatten | ✅ | Surface Flatten. |
| Chisel, Flat Polish, Trim Adaptive | 🟨 | Flatten/Crease cover pieces of these workflows, not their hard-surface behavior. |
| Lute/Fill | 🟨 | Fill with the cavity auto-mask fills hollows only; no dedicated brush. |
| Extrude and Absolute | ❌ | No alpha-driven directional or initial-surface-relative extrusion. |
| Scratches/rake | 🟨 | Clay Strips gives a flat-edged stroke but lacks multi-tooth alpha/rake behavior. |
| Mud/noise buildup | ✅ | Alt+J: world-fixed noise scales any brush's step and build height; Alt+Shift+J lump size. Surface only. |
| Pinch, Smart Pinch, Roof Pinch | 🟨 | Pinch and Crease pinch; Multiplane Scrape cuts roof-like ridges. No plane-detected smart pinch. |
| Shift/surface slide | 🟨 | Nudge and Thumb push along the surface under the stroke; Grab moves a captured region in a view plane. |
| Smooth variants | 🟨 | Smooth, Relax (tangent only), and the Smooth/Relax mesh filters; cavity/peak auto-masks restrict smoothing to concave or convex areas. No super-relax. |
| Sharpen | 🟨 | Inverted Smooth sharpens with safety bounds, but there is no dedicated curvature-aware Sharpen. |
| Freeze | ✅ | Surface Mask is the direct equivalent. |
| Surface Hide | ❌ | No partial surface visibility. |
| Snake Clay | ✅ | Surface Snake Hook. |
| Copy Clay/Pick & Paste/VDM | ❌ | No sampling and re-stamping of a surface feature or vector displacement alpha. |
| Close Hole, Reconstruct, Mesh Doctor, Fill Holes | ❌ | Import repairs manifold topology, but there are no interactive local repair tools. |
| Poly Remove | ❌ | No painted polygon deletion tool. |
| Dissolve/strong smoothing operation | ❌ | No selection-based destructive dissolve operator. |
| Subdivide brush/command | ✅ | Dedicated topology-only Subdivide and Collapse brushes are available. |
| Angulator | ❌ | No selection-based planar sharpening operator. |

### Shape, curve, transform, and object workflows

| 3DCoat capability | Formwright | Notes |
| --- | --- | --- |
| Primitive union/difference | ✅ | Five oriented voxel stamps with live preview and one-step undo. |
| Snake/Toothpaste/Muscle/Spikes | 🟨 | Tube and Snake Hook cover the basic drawn-volume/pulled-surface cases, Tube with the lagging stroke and ghost preview 3DCoat draws; no profile alphas, muscle modes, conforming, or tapered Spike tool. |
| Pose | 🟨 | Surface only, with painted weights and translate/rotate/uniform scale. No voxel Pose. |
| Bend/Twist/Warp | ✅ | Surface Pose transforms along the marked region's length, from where the marking meets unmarked surface to its tip: Bend (Shift+R) curls it into an arc toward the drag or an axis, Twist (T) turns each cross-section progressively, Warp (Shift+T) tapers or flares it. Weighted by the pose marking; one undo step. Surface only. |
| Transform whole sculpt object | N/A | General object transforms exist outside the sculpt toolset. |
| Instancer/surface array | ❌ | No sculpt-room instancing or surface array workflow. |
| Fit and Reproject | ❌ | No feature correspondence fitting or detail reprojection between sculpt meshes. |
| Import/Logo/bas-relief | ❌ | Mesh import exists generally; no sculpt placement workflow, image-to-volume Logo, or bas-relief tool. |
| Split, Cut & Clone, Clone | ❌ | No sculpt-volume piece extraction or duplication tools. |
| Cloth drape | ❌ | No cloth simulation. |
| Editable spline curves | ❌ | Tube is freehand: the stroke lags the pointer and its ghost shows the span still owed, but mouse-up writes it and keeps no editable curve. |
| Text, curve layers, sweeps, arrays, revolution | ❌ | No curve-based procedural sculpt construction system. |
| Live Booleans and sculpt tree layers | ❌ | No live Boolean stack or per-volume sculpt hierarchy. |

### Brush system and non-destructive workflow

| 3DCoat capability | Formwright | Notes |
| --- | --- | --- |
| Image/3D alpha brushes | 🟨 | Any brush takes a grayscale image alpha as its strength mask, and voxel **Height Stamp** lays the alpha as true height, one stamp a press, dragged out to size and turn it. No 3D/vector-displacement alphas. |
| Stencils and strips | ❌ | Not implemented for sculpting. |
| Custom base-brush engine and presets | ❌ | Brush parameters are fixed to the compiled modes; no user-authored brush graphs/presets. |
| Jitter, random rotation/flip, rotate along stroke | 🟨 | J scatters surface dabs across the surface by up to a radius, Shift+J turns the alpha of each dab randomly, and alphas can follow the stroke; both repeat exactly on replay. No flip; surface only. |
| Multiple stroke modes (line, spline, polygon, stamp) | 🟨 | Freehand, line and spline strokes plus primitive stamps. No polygon mode, and no per-mode options beyond the shared brush settings. |
| Sculpt layers | ❌ | Undo history is destructive editing history, not blendable non-destructive displacement layers. |
| Surface multiresolution/proxy mode | ❌ | Not implemented. |
| Simultaneous PBR paint and sculpt | ❌ | Sculpt and texture paint are separate modes. |
| Multiple objects/layers participating in a stroke | ❌ | A sculpt session edits one selected object. |

## User priorities (2026-10-18)

The user picked the missing tools they would use; this order replaces the
batch order below. Cheap, self-contained brushes come first, tools that
reuse the existing gesture framework next, new sculpt representations last.

1. ~~Clay Thumb and Layer (fixed-height buildup)~~ -- done 2026-10-18.
2. ~~Mud / noise buildup~~ -- done 2026-10-19.
3. ~~Bend / Twist / Warp~~ -- done 2026-10-21, as Pose transforms.
4. Box / Lasso / Line Trim -- gesture Booleans on the existing face-set and
   hide gestures.
5. Split and Cut & Clone -- a piece of a sculpt to its own object.
6. Copy Clay / VDM stamps -- sample a feature, re-stamp it.
7. Topology rake -- edge flow along the stroke (dyntopo).
8. Instancer / surface array.
9. Multiresolution, then sculpt layers on it (batch 12).
10. Paint while sculpting (batch 14).

Not wanted, so out of scope unless asked: cloth (brush and filter), surface
hide beyond what exists, mask by colour, hole fill and mesh repair, fit and
reproject, and the voxel-only and annotation tools not listed above.

## What remains to implement

The raw missing-tool count is less useful than the capabilities that unlock
families of tools. The following order gives the broadest workflow coverage.

Each batch below is a closed slice: one done-when, a short in-scope list, and
an explicit out-of-scope so later items are not pulled in. Implement them in
this order unless a later batch is unblocked and a higher one is not.

### Batch 1 (current): sculpt alphas

Image-driven brush footprints, so new looks come from artist-authored maps
instead of another compiled brush mode.

**Done when** a sculpt stroke can sample a greyscale or RGBA image as its
strength mask, with rotation, scale, and stroke-aligned orientation, in both
voxel and surface sculpt. One alpha must be enough to produce a rake, a
stamp, or a carved grain that the built-in radial and Clay Strips footprints
cannot.

**In scope**

- Load an image as the active brush alpha and sample it per dab.
- Rotation and scale, including a stroke-follow mode that turns with the
  pointer.
- The same alpha path on voxel and surface brushes, so switching
  representations does not drop the map.
- Tests that a known image produces a known displacement, and that an
  identity (all-white) alpha matches the current radial falloff.

**Out of scope**

- Screen-space stencil projection (batch 1b).
- Front-face / occlusion auto-masking (batch 5).
- Jitter, random flip, and a user-authored brush-preset graph.
- New compiled brush modes that exist only to fake an alpha.

### Batch 1b: stencil projection

The rest of item 1's sampling: project an image in screen space onto the
surface, independently of the brush alpha.

**Done when** a stencil image can be placed, moved, scaled, and rotated in
the view, and a sculpt stroke multiplies against the projected value. Turning
the stencil off returns the batch 1 alpha-only path.

**In scope**

- Screen-space projection of a greyscale/RGBA image onto voxel and surface
  dabs.
- Place, scale, rotate, and hide the stencil without changing the brush alpha.
- A test that a known stencil darkens only the projected region.

**Out of scope**

- Front-face / occlusion (batch 5).
- Strip/roll mapping and jitter (brush-engine extras, not this slice).

### Batch 2: gesture framework

One input path for box, lasso, line, and polyline, reused by mask, hide,
trim, and line project.

**Done when** those four gestures exist as a shared subsystem, and at least
mask, hide, trim/Boolean, and line-project are bound to them. Adding a fifth
consumer should not mean a fifth picker.

**In scope**

- Box, lasso, line, and polyline with a live preview and cancel.
- Mask fill/invert from a gesture, replacing brush-only masks for bulk work.
- Hide from a gesture (needs the visibility model in batch 3, or a
  display-only hide if batch 3 is not yet in).
- View-oriented trim/Boolean on voxels and surfaces, and line project that
  flattens toward a screen-space line.
- Tests for each gesture writing a known mask and a known trim.

**Out of scope**

- Face-set drawing (batch 3).
- Live Boolean trees (batch 12).
- Cutoff as a separate hard-surface brush; trim is the gesture form.

### Batch 3: visibility and regions

Partial hide/show of sculpt geometry, plus persistent regions that later
batches can mask, transform, filter, and auto-mask against.

**Done when** part of a mesh or volume can be hidden and revealed without
deleting it, and a region (face-set or equivalent) can be painted, grown from
a seed, and used as a mask. Regions survive a stroke and a save/load.

**In scope**

- Partial hide/show, including from batch 2 gestures.
- A persistent region attribute on surface meshes, with paint, invert, clear,
  and expand-from-seed.
- Voxel hide/show of cells or a converted equivalent, so `D` does not dump
  hidden state with no recovery.
- Tests that hidden geometry is skipped by a dab, and that a region round-
  trips through the project file.

**Out of scope**

- Auto-masking that *consumes* regions (batch 5).
- Per-region filters (batch 6).
- Sculpt layers (batch 12).

### Batch 4: multiplane scrape

The remaining hard-surface brush. Pinch, Scrape/Fill, and Layer/Plateau are
already in.

**Done when** a stroke can scrape toward two planes at once and leave a hard
edge where they meet, on a surface mesh, with invert and the shared
strength/falloff/symmetry controls.

**In scope**

- Multiplane scrape / chisel as a surface brush.
- A test that a known dihedral is sharpened, not rounded, and that invert
  fills the crease.

**Out of scope**

- Cutoff/trim (batch 2).
- Smart/roof pinch variants.
- New compiled polish modes.

### Batch 5: auto-masking

Limit a stroke without painting a mask first.

**Done when** a dab can be restricted by connected topology, front
faces/occlusion, cavity, open boundary, and batch 3 regions, combinable, on
surface sculpt. Voxel gets the subset that has a volumetric meaning
(occlusion, cavity, region).

**In scope**

- Per-stroke toggles for connected, front-face/occlusion, cavity, boundary,
  and region.
- Front-face/occlusion as the sampling control left over from item 1.
- Tests that a back-facing or disconnected island is left unmoved when the
  matching limiter is on.

**Out of scope**

- Mask by color (batch 14).
- Cloth pinning (batch 13).

### Batch 6: whole-selection filters

One-shot operators on the current mask or visible region.

**Done when** Smooth, Inflate, Scale, Sphere, Relax, Sharpen, and Noise can
each run on the masked or visible vertices (surface) or band (voxel), with
strength and one undo record.

**In scope**

- The seven filters above, mask-aware, with a shared invocation path.
- Tests that an unmasked island is untouched and that undo restores it.

**Out of scope**

- Cloth drape (batch 13).
- Color filters (batch 14).

### Batch 7: explicit remesh

A dedicated remesh, not only `D` as a side effect of changing representation.

**Done when** a surface can be voxel-remeshed to a visualized size with
one-step undo and mask/region reprojection, and dynamic topology can flood-
fill the whole mesh to the current detail. Subdivide/Collapse brushes are
already in.

**In scope**

- Surface Sculpt voxel remesh has a bounded size guide, cost preflight,
  commit, and undo on the same stack as strokes. Object mode remeshes the
  selected mesh with Ctrl+Alt+R; that undo is ordered with scene edits.
- Sculpt masks are transferred from nearby old vertices. Named/face regions
  and UV coordinates are not yet transferred.
- Dyntopo flood fill to the current relative or constant detail.
- Tests for triangle-count change, undo, and region survival.

**Out of scope**

- Multiresolution levels (batch 12).
- Topology rake.

### Batch 8: deformation brushes

The remaining grab-family tools that Pose and Grab do not cover.

**Done when** Elastic Deform, Thumb/Nudge, a local Rotate brush, Boundary,
and dedicated Bend/Twist/Warp modes each move a surface in a test that Grab
or Pose fail.

**In scope**

- Elastic grab/twist/scale-style deform.
- Thumb/Nudge that follows the surface rather than a view plane.
- Rotate as a brush, not only Pose's modal rotation.
- Boundary-constrained deform on open edges.
- Bend/Twist/Warp as non-linear Pose cousins.

**Out of scope**

- Cloth (batch 13).
- Voxel Pose (batch 10).

### Batch 9: radial symmetry and symmetrize

X/Y/Z mirror is already exposed on voxel and surface brushes.

**Done when** a stroke can repeat around an axis (radial) or in a grid
(tile), and a one-shot symmetrize copies the +side onto the −side
destructively, with undo.

**In scope**

- Radial count around X, Y, or Z.
- Tile offsets.
- Destructive symmetrize on the current mesh or volume.
- Tests for a known N-way repeat and a symmetrize that matches the +X side.

**Out of scope**

- Topology-aware symmetrize that welds a seam into a new topology beyond a
  vertex copy.

### Batch 10: voxel mask and Pose

Sculpt opens directly as a surface workflow. Crossing `D` carries the mask and
Pose weights through the voxel representation; masks protect voxel brush,
stamp, and tube edits, and `P` returns to the restored surface Pose workflow.

**Done when** a surface mask and Pose weights either exist on voxels too, or
convert through `D` in both directions without losing the selection, and Pose
translate/rotate/scale can run on the voxel representation or after a round
trip that restores the surface session.

**In scope**

- A representation-independent mask, or explicit conversion that reprojects
  it.
- Pose weights that survive voxelize/extract, or a voxel Pose equivalent.
- A test that a painted mask is still there after `D`, `D`.

**Out of scope**

- Face sets on voxels (batch 3 may already define the conversion).
- Elastic/boundary deformers (batch 8).

### Batch 11: editable curves

Persistent curves, not the freehand Tube that writes on mouse-up and keeps
nothing.

**Done when** a curve can be drawn, edited, given a tube profile with taper,
made to conform to a surface, and used for a sweep, an array, or text, with
the result committed as ordinary sculpt geometry and one undo.

**In scope**

- Editable control points after the stroke.
- Tube profile, taper, and surface-conforming.
- Sweep, array along curve, and a text-to-curve path.
- Tests that editing a control point updates the generated volume/surface.

**Out of scope**

- Live Boolean trees (batch 12).
- Instancer beyond array-along-curve.

### Batch 12: sculpt layers and multiresolution

Non-destructive displacement, not undo history pretending to be layers.

**Done when** a sculpt can hold stacked displacement layers with blend
strength, hide, erase, and magnify, and a multires mesh can switch levels and
reproject detail, both surviving save/load.

**In scope**

- Displacement layers on surface sculpt, with strength and erase/magnify.
- Coarse-to-fine subdivision levels with reprojection.
- Project round-trip of layer stack and current level.

**Out of scope**

- Live Boolean object trees.
- Simultaneous PBR paint on the same stroke (batch 14).

### Batch 13: cloth

Local cloth constraints and a whole-selection drape.

**Done when** a cloth brush deforms a masked region under local constraints,
and a cloth filter drapes the visible or masked selection, both with undo.

**In scope**

- Cloth brush with pin/mask interaction.
- Cloth filter (drape) as a batch 6-style operator.
- A test that a pinned island stays put while the rest drapes.

**Out of scope**

- Full garment simulation or pattern sewing.

### Batch 14: sculpt-integrated color

Color in the same stroke as displacement, not a mode switch to PBR paint.

**Done when** a sculpt dab can write a color attribute (surface) or voxel
color, masks can be derived from color, and a color filter can run on the
selection.

**In scope**

- Color attached to the sculpt representation, painted with the current
  brush.
- Mask from color and a color filter.
- Tests that a dab moves and tints, and that paint-mode PBR stacks are
  unchanged.

**Out of scope**

- Replacing the existing PBR paint mode.

### Batch 15: repair and reprojection

Local mesh repair and detail transfer.

**Done when** a hole can be closed, a local region reconstructed, polygons
removed by painting, a surface feature copied (VDM or equivalent) and
stamped, and detail reprojected from one mesh onto another, each with undo.

**In scope**

- Close/fill holes and local reconstruct.
- Poly remove as a brush or gesture.
- Copy/VDM stamp of surface detail.
- Reproject between two meshes.
- Tests for a known hole fill and a known detail transfer.

**Out of scope**

- Import-time manifold repair, which already exists.
- A general mesh-doctor suite beyond the operators above.

### Tier 1: highest leverage

1. **Sculpt alpha and texture sampling.** Add image alpha, rotation, scale,
   stroke alignment, stencil, and front-face/occlusion controls. This unlocks
   Draw Sharp/rakes, patterned detail, 3DCoat-style Carve, and artist-authored
   brushes instead of adding a compiled mode for every look.
2. **Gesture framework.** Shared box, lasso, line, and polyline selection for
   masks, hide, trim/Boolean, and line projection. This closes several Blender
   and 3DCoat gaps with one input subsystem.
3. **Sculpt visibility and regions.** Partial hide/show plus a face-set or
   equivalent persistent region model. These should feed masks, transforms,
   filters, and auto-masking.
4. **Hard-surface brush family.** Pinch, Scrape/Fill, and fixed-height
   Layer/Plateau are in. Multiplane Scrape/Chisel remains.
5. **Auto-masking.** At minimum connected topology, front faces/occlusion,
   cavity, boundary, and region masks.

### Tier 2: workflow depth

6. **Whole-selection filters.** Smooth, inflate, scale, sphere, relax,
   sharpen, and noise, all mask-aware.
7. **Explicit remesh tools.** Surface voxel remesh with a visualized size,
   one-step undo, and mask/region reprojection; dynamic-topology flood fill and
   a topology-only density/subdivide brush.
8. **Deformation brushes.** Elastic Deform, Thumb/Nudge/Rotate, Boundary, and
   dedicated Bend/Twist/Warp modes.
9. **Full symmetry.** X/Y/Z are exposed for voxel and surface brushes. Radial
   symmetry and a destructive symmetrize operation remain.
10. **Voxel mask and Pose.** Either make masks/pose representation-independent
    or provide explicit conversion that preserves selections and returns to
    voxels without losing the workflow state.

### Tier 3: advanced systems

11. **Editable curve construction.** Persistent curves with tube profiles,
    taper, conforming, sweeps, arrays, and text.
12. **Sculpt layers and multiresolution.** Non-destructive displacement layers,
    blend strength, erase/magnify, and level switching/reprojection.
13. **Cloth brushes and filters.** Local cloth constraints plus whole-selection
    drape/filter operations.
14. **Sculpt-integrated color.** Color attributes or voxel color that can be
    painted in the same stroke as displacement, plus color masks and filters.
15. **Repair and reprojection tools.** Close/fill holes, reconstruct locally,
    remove polygons, copy/VDM surface detail, and reproject between meshes.

## Bottom line

Formwright already has the essential organic sculpt loop: volumetric blocking,
primitive Boolean stamps, surface dynamic topology, the common clay brushes,
Grab/Snake Hook, masking, and Pose. Its largest parity gap is not another basic
push/pull brush. It is the infrastructure around brushes: artist-defined
alphas, gesture selections, visibility/regions, auto-masking, hard-surface
planes, filters, curves, and non-destructive sculpt representations.

For the next focused milestone, **alphas + gestures + visibility/regions** will
produce more practical parity than implementing the long tail one brush at a
time. If the immediate goal is hard-surface sculpting instead, implement
**Pinch, Scrape/Fill, Layer/Plateau, Multiplane Scrape, and Cutoff/Trim** first.
