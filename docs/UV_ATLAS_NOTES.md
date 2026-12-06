# UV editing: what was wrong, and what it is now

This started as a note about a broken atlas. Everything in it has been built,
so it now records what the UV path does and where each piece lives.

## Unwrap choices (2026-11-10)

Finish Seam Path with **E**, then choose an operation on the UV tool shelf,
in the Object menu, or by searching **Ctrl+P**:

| Choice | Shortcut | Cuts and flattening |
| --- | --- | --- |
| Strict Seam Unwrap | U | Cut every marked edge, unfold conformally, and pack. No automatic cuts. |
| Smart UV Project | Alt+U | Grow automatic axis-projected charts, constrained by marked seams. Fast, but curved patches can stretch. |
| Auto Chart Unwrap | Shift+U | xatlas generates and unfolds charts. It may add cuts and ignores slits that do not separate face regions. |
| Fewer-Islands Unwrap | (shelf, menu, palette) | Merges automatic charts into far fewer islands at a little stretch (`unwrap_merged`). Asks how to start: Smart UV Project's charts (smooth shapes), xatlas's (bumpy ones), or both, keeping the one with fewer islands. |

Strict mode splits triangle-corner fans across marked edges, so a longitudinal
slit on an open cylinder is a real cut even though the faces remain one region.
Existing open boundaries are retained. Each patch must be a manifold disk:
closed surfaces, handles, and patches with holes need additional marked cuts.
Invalid topology, degenerate faces, folded or overlapping solutions, and solver
failure produce an explanatory error without changing the current UV layout.
Strict mode never falls back to projection or silently adds cuts.

Strict and xatlas jobs run in the background; **Esc** cancels. Changing geometry
or seam marks while a job runs discards the stale result. Successful operations
retain marks and participate in chronological undo/redo. Clear UVs removes the
layout **and seam marks**, so do not clear between marking and unwrapping.
Imported sharp-normal/material corners retain their original source attributes.

Drag the inner divider of the Outliner or tool shelf to change its width.
Escape cancels a drag; **View > Reset Panel Widths** restores 360 px Outliner
and 240 px shelf defaults. Normal-window preferences persist in
`panel_widths.txt`; hidden validation windows do not overwrite them. The atlas
and all panel hit regions follow the new widths, including opposite handedness.

The implementation and regression references below also record earlier
checkpoints. References to the original projected unwrap now mean **Alt+U**.

## What was wrong

1. The atlas stayed on screen across modes: `show_uv_layout` and
   `show_uv_islands` were toggles nothing ever cleared, so the panel followed
   the user into sculpting and painting.
2. The islands shown were wrong twice over. `unwrap_selected` re-uploaded only
   the vertex buffer, never the index buffer, so the GPU went on drawing the
   old triangles while the atlas drew the new ones; and the unwrap itself
   projected the whole mesh along a single axis, which collapses a cube's sides
   to lines and lands the front of a closed shape on its back.
3. The atlas was a fixed 268 px square with no zoom, no pan and no clipping,
   and it pushed one UI triangle per mesh triangle every frame -- about 100 MB
   of UI vertices a frame on a million-triangle mesh.
4. `unwrap_selected` had O(V x I) loops. That is what hung on a sculpted mesh.

## What it is now

**A mode of its own.** Tab switches Object and UV Edit. Entering it derives the
layout, shows the island overlay on the model and opens the atlas docked;
leaving it -- or entering Sculpt with Y or Paint with P -- closes both and ends
the seam tool. `Viewport::set_edit_mode` in `src/viewport_uv.cpp` is the one
place that decides it, and `include/dcc/viewport_input.hpp` gives the mode its
keys so an open outliner cannot take G while an island is selected
(`tests/test_viewport_input.cpp` pins that).

**The unwrap.** `dcc::unwrap_charts` (`src/texture_paint.cpp`) welds positions,
classifies each triangle by the axis it faces, grows charts across every welded
edge that is not a marked seam, absorbs charts under 16 triangles into the
neighbour they share the most edges with, projects each chart along its axis and
shelf-packs them into the unit square at one texel density with a gutter.
Linear and deterministic: a cube gives 6 charts at equal density with no texel
covered twice, an icosphere gives 6 with density within a few percent, and
1,310,720 triangles unwrap in 3.1 s (`tests/test_uv_unwrap.cpp`).

**What an unwrap writes.** `Viewport::unwrap_selected` maps the charts back to
the scene, splitting a vertex per chart that needs one, rewrites the triangles
and re-uploads *both* buffers, so the model and the atlas cannot disagree.

**The atlas panel.** Docked at about a third of the window or nearly
full-window, cycled with I. The wheel zooms about the cursor to 64x, a drag
pans, Home resets, and none of the three reaches the camera. It draws from its
own buffers (`dcc::build_uv_atlas_geometry`, uploaded when the layout changes)
with its own program (`uv_atlas_program` in `src/viewport_gl.cpp`), scissored to
the square. Building that geometry for 81,920 triangles takes 0.7 ms, once.

**Islands you can pick up.** A click selects the island under it and empty
atlas clears the selection. The selected island carries a gizmo at its
area-weighted centroid -- cardinal arrows to move, a box to scale, curved
arrows to turn --
and G, R and S do the same from the keyboard. A drag is live and Esc puts it
back; Ctrl+Z undoes the last one. `dcc::uv_island_at`, `uv_island_centre` and
`apply_uv_island_transform` hold the arithmetic, pinned by
`tests/test_uv_islands.cpp`: a move shifts every UV of the island equally and
nothing else, a rotation keeps area and centre, a scale changes area by the
square of the factor, and restoring the moved vertices restores the atlas bit
for bit. Islands may be dragged outside 0..1, which is wasted texture rather
than an error.

**Seeing what the unwrap bought.** `Shift+T` lays a checker over the model, cut
in UV space at one square per 128 texels of the resolution the object would be
painted at. Even squares are even density; a square stretched long is surface
getting too few texels along that direction, which is the difference between a
crisp stroke and a soft one. The squares are box-filtered against the pixel
footprint, so where they fall below a pixel they fade to flat grey instead of
aliasing into a moire that would read as density variation that is not there.
It is a uniform pair on the mesh program
(`checker`, `checker_squares` in `mesh_program`), not a pass of its own, so it
costs nothing but the branch and derives nothing on the CPU -- unlike the island
overlay, it can be left on. It replaces the base colour rather than tinting it,
so painted work cannot be confused for the measurement, and it is suppressed
when `mask_shade` is set, because surface sculpting keeps its mask in the UV
slot and there is no real UV there to measure.

The UV shelf's **UV DISPLAY** section switches between **Islands**, **Texel
Density**, and **Stretch** in both the atlas and model. Hues identify islands;
diagnostic modes vary HSV value per triangle so variations within one island
remain visible. Unselected edges, seams and vertices are black, with round vertex
dots; selected topology is cyan. Live seam previews, anchor and hover retain
blue/green/white feedback. Fine edges fade at 1–3 pixels of triangle spacing and
dots appear from 5 pixels, so dense geometry remains readable when zoomed out.
The object selection outline is suppressed during UV Edit.

Density is `resolution * sqrt(UV area / surface area)`, in texels per source
unit at the active paint resolution. Surface area includes the object's world
linear transform (including parent scale) and the import's unit conversion.
**Target tex/u = 0** uses `sqrt(sum UV area / sum surface area)` as the mesh
reference; a positive target supplies a fixed reference. Relative density maps
logarithmically to value: 1/4x is dark, 1x is medium, and 4x is bright. Uniformly
scaling the whole atlas changes its numeric density while the automatic relative
view stays constant; use a fixed target to compare absolute density.

Stretch is the ratio of the triangle's principal UV scales: 1x is a similarity
mapping, and larger ratios darken towards 16x. Equal-area directional compression
can therefore be dark in Stretch while unchanged in Density. Degenerate mappings
are magenta. Diagnostic fills do not brighten on selection, preserving their
measurement; cyan edges/dots show selection instead. Selecting an island in
Islands view reports its aggregate density, area and worst stretch beneath it.

The metrics are cached until UVs, geometry, selected object or transforms change;
zoom, pan, selection, display mode and target changes do not recalculate triangle
metrics. Atlas data is uploaded when the layout/metrics change, and diagnostics
do not modify the mesh or UVs. Point sprites use separate shader programs so
`gl_PointCoord` does not break triangle varyings on affected desktop drivers.
Analytic coverage is in `tests/test_uv_metrics.cpp`; generate its fixture with
`dcc_uv_metrics_tests OUTPUT.andmesh`, open it in an isolated hidden viewport,
and run `scripts/verify_uv_visualization.py AGENT_DIR` for rendered checks.

## What entering the mode costs

Tab derives the island layout for the object, and nothing else: the seam map --
which pairs the two sides of every cut, and which only seam-aware painting needs
-- used to be derived with it and cost as much again. Measured on icospheres,
after welding was rewritten to bucket points in one flat array instead of a
vector per cell:

| triangles | unwrap | island layout | atlas buffers |
| --- | --- | --- | --- |
| 20,480 | 14 ms | 20 ms | 0.2 ms |
| 81,920 | 65 ms | 91 ms | 0.7 ms |
| 327,680 | 351 ms | 541 ms | 2.8 ms |

So entering the mode on a 327k-triangle sculpt takes about half a second, down
from about 1.4 s. It is still a visible stall on a big mesh; deriving it on a
worker thread, with the panel saying so until it lands, is the next step if that
matters.

## A mesh with no UVs is not a layout to derive

A voxel sculpt commits with every vertex at UV (0,0): `commit_sculpt_to_scene`
has no UVs to carry over. The island layout welds points bucketed by UV cell,
so coincident UVs put every point in one cell, and the per-point scan of that
cell's run is quadratic. Measured before the fix: 10k triangles 8.3 s, 20k
33 s, 40k 135 s -- all of it to return an empty layout. That is what made Tab
into UV Edit hang on anything just out of voxel sculpt.

`build_uv_island_layout` now scans for a single triangle with non-zero UV area
before it welds anything, and returns the empty layout when there is none: 400k
triangles in 26 ms. `tests/test_uv_islands.cpp` pins it. The weld itself is
unchanged, so a *partially* unwrapped mesh -- many coincident UVs but some
textured triangles -- still takes the slow path; fixing that means changing what
the weld does about ties, which is not obviously safe.

## Seam marks belong to an object

A mark is stored as a bare pair of 3D positions in `scene.seams`, with no owner.
Everything used to read all of them, so marks made on one object were adopted by
whatever object came next -- including after the original was deleted. The
layout and the unwrap now keep only marks whose edge the object actually has.
Two objects with identical geometry in the same place still share marks; giving
`PreviewSeam` an owner would settle that, at the cost of a project format
version.

## Still open

- Baking (`src/uv_bake.cpp`) bends the normal and world-normal maps by an
  object's custom voxel relief (`BakeSurface::point_normal`); UV layout and
  the other maps are unchanged.

- The coverage percentage is still sampled on a 512x512 grid
  (`uv_atlas_coverage`) rather than read from what the panel draws.
- Overlapping islands are reported by the coverage number alone; nothing says
  *which* two overlap.
- A chart whose surface curves back on itself along its axis can still overlap
  itself. Nothing else overlaps.
- `dist/windows-release/formwright_default.seams.andcc` and `.andcc.bak` are
  untracked on purpose and should not be committed.

## The xatlas unwrap (Shift+U)

`dcc::unwrap_xatlas` (`src/uv_xatlas.cpp`) runs [xatlas](https://github.com/jpcy/xatlas)
(MIT, vendored at commit f700c77 in `third_party/xatlas`, built single-threaded
as `formwright_xatlas`). Where Alt+U projects each chart along an axis, xatlas grows
charts by normal deviation and boundary shape and unfolds them with a
least-squares conformal map, so a curved surface is not squashed toward a
chart's rim: on an icosphere the area-weighted mean stretch is 1.02 against
1.22 for Alt+U (`tests/test_uv_unwrap.cpp`). Marked seams become face materials, so
no chart crosses from one region the seams close off into another; a slit that
closes nothing off is left to xatlas.

It is slow on dense meshes -- xatlas re-checks a whole chart each time a face
joins it, so time goes as triangles times chart size: about 3 s at 20k
triangles, 25 s at 80k, two minutes at 330k. The viewport therefore runs it on
a worker (`UvUnwrapJob` in `src/viewport_uv.cpp`), shows its progress, lets Esc
cancel it, and throws the result away if the object changed meanwhile. Alt+U stays
the unwrap for a heavy sculpt.

Formwright changes to the vendored source, each marked `Formwright patch`:

1. Planar regions also compare against the region's first face. Upstream
   compares only neighbours, which chains small turns, so a dense smooth
   mesh came out as one "planar" chart projected flat (stretch 3.8 on the
   half-cylinder test, 1.02 with the patch).
2. A chart with no boundary vertex is bounded by all its vertices; upstream
   crashed taking the hull of an empty set.
3. Chart growing reports progress and checks for cancel as it goes; upstream
   reported nothing until it was over.
4. Packing's quarter turn is a rotation (2026-11-22). Upstream swapped u and
   v and drew the chart's footprint transposed, a mirror under which a
   texture would read backwards; the footprint and the UVs are now turned
   alike, `(x, y) -> (y, W - 1 - x)`.

Packing runs with `rotateCharts` off by default (`XatlasOptions::rotate`):
with random placement the turn gains little, and with patch 4 a long thin
chart has come out overlapping its neighbours (cause not yet found); see
the [unwrap baseline](UV_UNWRAP_BASELINE.md).

## UV workflow update (2026-11-08)

Object → **Clear UVs**, also on the UV Edit shelf, clears the active mesh's
whole layout and its marked mesh edges. Geometry and materials stay; existing
texture mapping resets. Unrelated objects' seam marks remain. Its hint explains this before clicking. Clearing makes a private mesh
copy so objects sharing its previous geometry keep their UVs. Ctrl+Z restores
the previous layout and marks together, Ctrl+Shift+Z reapplies the clear, and both persist
when saving/reopening.

Island edits and both unwrap methods participate in the same undo/redo order
as other edits. This checkpoint exposed xatlas on the shelf and Object menu;
the November 10 choices above supersede its original labels and default.

The docked atlas leaves room for the top controls and tool shelf. The enlarged
view respects the header and status bar; clicks on it cannot activate controls
underneath. Menus and modal overlays render above the atlas. Handles have
thicker strokes with a dark contrast outline, including with existing themes.
Drag a handle and release to apply; G/R/S keyboard transforms still confirm
with a click and cancel with Esc.

`scripts/verify_uv_flow.py` verifies this on an isolated Windows fixture,
including exact UV mapping history, clearing without geometry changes,
save/reopen, both atlas modes, menu overlap and two UI scales.

The UV shelf contains the three unwrap choices, Clear UVs and Seam Path.
Object transforms and Sculpt/Paint modes are not UV shelf tools. The seam-path
graph welds only vertices referenced by the selected mesh and caches only their
world positions. Paths still follow existing mesh edges: holes can cause detours,
and disconnected pieces cannot be joined by marking a seam. No topology repair
is performed.

## Unwrap from marked seams

In UV Edit, use Seam Path (E) and click successive vertices to mark edge
paths. E finishes marking; U / **Strict Seam Unwrap** cuts every marked edge
and unfolds the resulting disk patches. Both automatic alternatives remain
available separately; see the choices above for their different seam rules.

Hover and anchor handles use the world position returned by vertex picking.
Applying the object's model transform again displaces these handles on
translated, rotated, scaled or parented meshes. Paths themselves retain local
positions and receive the model transform once. The hover handle snaps to a
mesh vertex rather than following the cursor continuously over face interiors.

## UV selection and transform controls

Shift+click toggles islands in the selection; a plain click replaces it. A
selects all islands, Alt+A clears the selection. Selected fills brighten and
the footer shows the group count. The handles share the selected surface's
area-weighted UV pivot; a group gesture is one undo step. Object geometry and
object transforms are unaffected.

G/R/S starts move/rotate/scale; X or U constrains to U, Y or V to V (move and
scale). Press the same constraint again to release it. Type a signed value:
move uses UV units (U by default if unconstrained), rotation uses degrees,
and scale uses a factor. Backspace edits the value. Enter/left click commits,
Esc/right click cancels, and Ctrl+Z during a gesture cancels it. Handle drags
commit on release. Rotation accumulates pointer angles across the wrap at π.
Shift gives precision movement; Ctrl snaps move to 0.01 UV, turn to 15° and
scale to 0.1 steps. Typed values override pointer snapping.

Move has four outward cardinal arrows in cyan; rotation uses opposing curved
arrow segments in amber; scale has a green square. All retain the theme's base
color, use at least four-pixel strokes and dark outlines, and stay the same
screen size while zooming the atlas. Existing handle centers and hit areas are
retained.
