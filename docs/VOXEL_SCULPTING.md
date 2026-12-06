# Sparse voxel sculpting

`SparseVoxelVolume` is the dependency-free sculpting baseline. It owns a hashed sparse map of 8×8×8 bricks with contiguous density samples;
absent bricks are empty and empty bricks are reclaimed. Negative coordinates use
floor division. Brick keys are hashed rather than ordered because they are looked up
per sample on the extraction path; every ordered guarantee is restored explicitly
where it is promised. `cells()` materializes an ordered snapshot for interchange;
brush edits and Boolean operations access bricks directly. A volume has one fixed
voxel size, and Boolean operations reject mismatched resolutions.

## Where a sculpt's grid sits

A `SculptSession` keeps its grid in a rigid frame (`set_frame`): the
sculpted object's origin and its axes made orthonormal, the frame
`symmetry_frame_of` gives. Every call takes and returns world positions and
directions -- dabs, rays, stamps, tubes, paint, mirror frames, the stencil's
projection, the mask sampler -- and the session carries them into the
frame; `mesh()` comes out in the world and `local_mesh()` in the frame. The
volume, its paint and its render chunks stay in the frame's coordinates, and
the viewport draws the chunks through it. Lengths are the same in both, so
brush radii, voxel sizes and distances need no conversion.

The project's record of an object's volume keeps that frame beside the
object's matrix and its own (untransformed) bounds. Entering sculpt reuses
the volume, unchanged, while those bounds hold and the object has since only
moved, turned or scaled evenly: the frame follows the object, and an even
scale only changes the voxel size, densities being stored in voxels. A
squash, shear or mirror, or an edit to the mesh itself, voxelizes afresh,
carrying the paint across. Records saved before grids had frames are in the
world and are reused only by an object that has not moved. Join as Voxels
builds its volume in the active object's frame and hands it to the sculpt
it opens.

## Spatial PBR painting

Voxel Paint is interactive and independent of UV textures. Select **Paint tool**
in the voxel Sculpt Tool panel. `SparseVoxelMaterial` owns optional painted
8³ bricks beside the density field. Each brick has a 512-bit presence map;
each present sample stores 18 bytes: RGBA base color, metallic, roughness,
emission color/strength, subsurface weight/radius/scale, and a categorical
surface-detail pattern with strength and scale. Missing samples inherit the
object's base material. The renderer interpolates the spatial field onto
surface chunks; leaving Sculpt carries it onto the display mesh's vertices.
The project stores both the voxel volume and its material field for reentry.

Paint follows a finite column along the view direction, with adjustable depth
below the hit surface. It can paint saturated interiors, so later carving can
expose the painted material. Armed channels select which bytes change. A
stroke can include density and material changes in one session undo record;
new clay can carry the selected material. The original six-byte M10 spike and
its fixed fixture/storage totals are historical and no longer describe this
implementation. `sculpt.voxel_material` prints current platform diagnostics.

Extraction at an unchanged cell size preserves spatial samples without
reprojection. Changing voxel size is different: **Apply Voxel Remesh** transfers
the full paint field to the new grid. Integer refinement fills each old cell's
footprint directly; fractional changes/coarsening average painted overlap,
keeping detail IDs categorical. Coarsening can merge fine paint detail.
`SparseVoxelMaterial::resampled` returns a new field and leaves the source
unchanged on error. Transfer is bounded to one million output samples and
eight million source/target overlaps. Do not infer Boolean paint-transfer
parity from these remesh guarantees; Join uses the active object's material.

`SculptSession::replace_volume` creates one grid-and-paint history entry.
Undo/redo restores exact in-memory samples and republishes renderer chunks;
earlier strokes remain undoable on their original grids. Save/reopen preserves
paint and active spacing. See [the workflow](painting-sculpting.md) for controls
and [the Windows benchmark report](VOXEL_RESPONSIVENESS_2026_11.md) for measured
paint speedups and the remaining preservation overhead on broad painted fields.
The subsequent performance pass caches
paint storage by brick and aggregates material chunk dependencies, preserving
cell visitation order and exact undo/redo publication. Temporary paint-cache
metadata is bounded to 131,072 working bricks; oversized API requests are
refused before paint mutation. Viewport radius/depth limits fit within this
bound.

## Reusable voxel stamps and live materials

`capture_voxel_stamp` makes an immutable snapshot of up to one million active
samples. Solid sample bounds establish a center and longest-axis normalization;
empty shapes are rejected. `ShapeStamp::source` overrides the analytic primitive
with trilinear density sampling, converted to distance in the transformed stamp
frame. Nonuniform scaling uses a conservative minimum-axis distance factor.
`VoxelStamp::below` records how far the solid reaches below the centre along
its own y, so the viewport stands a saved stamp on the surface.
`dcc::import_voxel_stamp` (`dcc/stamp_import.hpp`) makes one from any scene
file `load_scene_file` reads -- every visible mesh, its geometry already in world
space -- voxelized so its longest side spans `kStampImportResolution` (128)
voxels; `voxel_stamp_from_mesh` does the same for a `Mesh`.
`StampCredit` (`dcc/stamp_import.hpp`) is a stamp's provenance, read and
written as a `.credit` sidecar; `detect_stamp_credit` reads it from the
licence files kits ship beside a part, and `stamp_attribution_text` makes the
credits an export carries.
`read_voxel_stamp_file` reads a library `.gvs` file, and
`render_stamp_thumbnail` draws the library panel's picture of a stamp: sphere
tracing on the stored band through a dense copy of the volume, from a fixed
three-quarter view, shaded as clay at twice the size and box-filtered down.
The viewport caches thumbnails by file path, size and time.
**Along stroke** lays the stamp in a row: a drag puts one every **Spacing** of
its size (1 touching), each standing on the surface with its x axis along the
drag (`stamp_angle_toward`) and Rotation on top, the row one undo record through
`SculptSession::stamp_in_stroke`. The first waits until the drag shows its
heading; a click alone stamps once. With a line or spline stroke (`M`) the row
follows the path, each point found on the surface along the ray through its
pixel. During a stroke `surface_normal` reads the clay from before it, so a
stamp stands on the form and not on the one laid before it.
Placement still uses the bounded shape writer, existing symmetry/mask handling,
and the normal sculpt transaction. Source geometry is sampled read-only across
workers. Small source details remain limited by source and destination spacing.

Live stamp material changes are retained separately from geometry. Replacing or
cancelling a preview reverses both; commit transfers them into one undo entry.
Only increased densities carry clay, and the current byte mask controls which
PBR channels change. Subtraction preserves the material field. The viewport
library serializes source volumes independently of project records, loading a
bounded number of bounded files once. See [the workflow](painting-sculpting.md)
for controls, storage, preview approximations and import/capture steps.

## Voxelization

`voxelize` turns any mesh into a solid. Inside is decided by rays along all three
axes, each keeping a winding number -- signed crossings, not parity -- and a cell is
solid when at least two of the three agree. A closed mesh gets the same answer on
every axis; a hole, a pole of degenerate triangles or a seam of duplicated vertices
misleads only the rays that pass through it, and those are outvoted. Near the surface
the field is the signed distance band the brushes keep, from the exact distance to the
closest triangle, so the first dab already works on real distances. The strict
closed-mesh test this replaced sent UV spheres, cylinders and tori -- and any scan --
down a surface-sampling path that never filled: they came out as one-cell shells.

Measured by `sculpt.solid_voxelize` at 0.02 voxels:

| mesh | enclosed volume vs analytic |
| --- | --- |
| UV sphere | −1.6% |
| cylinder | +0.6% |
| torus | −3.7%, its hole empty |
| ico sphere with its top cap removed | within 1.6% of the intact one |

The extracted surface lies within a quarter voxel of the mesh. A 20k-triangle mesh
voxelizes in about 0.3 s at 160 voxels across and 0.9 s at 320. Input with no volume
at all -- a lone sheet -- keeps a sampled surface and invents no interior. Budgets:
64 million bounding cells (400 across a cube-shaped bound), 300 million raster tests,
600 million distance evaluations.

## Extraction: surface nets

Every dual cell the isosurface passes through gets one vertex, at the mean of the
interpolated crossings on its twelve edges; every lattice edge the surface crosses
gets one quad joining the four cells around it, split along whichever diagonal leaves
the worse half better shaped. Normals are the gradient of the trilinear field at the
vertex. Against the marching tetrahedra it replaced, extracting the same fields:

| | marching tetrahedra | surface nets |
| --- | --- | --- |
| triangles, sphere of radius 60 voxels | 403k | 135k |
| mean smallest angle | 29° | 42° |
| triangles under 10° | 12% | 0.1% |
| full extraction | 83 ms | 37 ms |

A brick owns the lattice edges that start at its samples. The quads around them reach
one cell back on the two perpendicular axes, so a brick reads a padded 10³ block and
computes those neighbouring vertices itself. A vertex and its normal are a pure
function of one cell's eight samples, so every brick that needs a vertex computes
identical bits: a brick's triangles can be drawn as a self-contained chunk that shades
seamlessly against its neighbours, and assembly welds by dual cell rather than by
position.

## Incremental extraction and chunks

`extract_surface` re-extracts every brick and remains the definition of the surface.
`remesh` produces exactly the same welded mesh from a cache that re-extracts only the
bricks whose samples moved -- the bricks owning edges within one sample of a write.
`take_chunk_changes` is a renderer's view of the same cache: it reports every chunk
that changed or vanished since the last call, and `chunk(key)` returns one chunk's
vertices and indices. The viewport keeps one GPU buffer per chunk, so a dab uploads
the chunks it touched and nothing else. Dirty bricks re-extract in parallel.

At 400 voxels across (1.5 million triangles, 41 MB of vertex and index data) the path
this replaced assembled and uploaded the whole mesh after every dab: 80 ms and 41 MB.
Now a dab refreshes and uploads its own chunks -- 6 of them and 24 KB for a 4-voxel
brush, about 200 and 730 KB at 48 voxels, in about a millisecond.

## Brushes

`apply_sculpt_stroke` reconstructs the signed distance around each dab before it moves
anything: the neighbourhood is gathered from the bricks in one pass, saturated cells
take the interpolated isovalue crossing where a neighbour lies across the surface, and
distance is carried from the band's edge into saturated cells over a 26-neighbour
stencil -- only on the side of the surface the brush can move (outside for building
brushes, inside for carving ones) and only as far as a dab can move a cell, one
`advance` past the band. It is carried only where the cube contains a crossing, so
empty space keeps its saturated values and add can still build there.

**Strength is displacement per stroke.** One pass at strength *s* moves the surface
`kSculptStrokeGain` × *s* brush radii at the stroke's centre line, whatever the
spacing, voxel size or falloff. Pen pressure scales it through
`pressure ^ pressure_gamma`, and `pressure_size` lets pressure size the dab, from a
fifth of the radius to all of it. Measured on a flat slab with `dcc_sculpt_tuning` and
pinned by `sculpt.brush_tuning`, one stroke at the default strength (0.3):

| brush | peak displacement / radius | notes |
| --- | --- | --- |
| add, inflate, clay | +0.14 | within 1% across spacing 0.2–0.5, 2% at 8 or 16 voxels |
| clay strips | +0.15 | wider, flat-edged |
| subtract | −0.14 | add's mirror, bounded by the brush ball |
| crease | −0.08 | half add's width, bounded |
| smooth, flatten | −0.06 | on a ridge 0.4 radii high: about 14% of it per pass |

**Ctrl or V switches add and subtract.** Every brush does its own opposite: add carves,
subtract builds, crease raises a ridge instead of cutting one, inflate deflates,
clay digs toward a plane below the surface instead of filling to one above it,
flatten pushes away from its plane and smooth sharpens. A Ctrl tap (pressed
and released with nothing else between), `V`, or the panel pill flips the
switch, and it stays until flipped again. Measured the same way as the table above:
the ball brushes mirror exactly (±0.139 for add and subtract, ±0.148 for clay
strips), and on a ridge the relaxing pair reverse -- smooth takes 0.058 radii
off the crest where sharpening puts 0.056 on, flatten 0.051 off where its
inverse puts 0.056 on. Sharpening is capped at one dab's travel, because it is
the one direction that amplifies whatever the last pass left.

`sample_sculpt_stroke` resamples input by arc length, so the dab count follows the
stroke, not how densely its input was sampled. `VoxelSculptHistory` stores exact
before/after cell values for undo and redo, with an optional append-only journal that
replays only complete transactions.

### Parallelism

The hot phases -- gathering, seeding, the band scan, growing and settling the region
distances are carried into, deciding each cell's new value, the plane fit, the smooth
blur, chunk extraction -- run on a small persistent thread pool (`set_sculpt_threads`,
up to 16). Work is split by slice or by fixed-size chunk, never by thread; distances
settle in synchronous rounds; decisions are applied in the serial order. Results are
bit-identical at any thread count, which a test pins for every brush. Measured with
`dcc_sculpt_bench` on a sphere 250 voxels across (strength 0.1):

| brush radius | dab | chunk refresh |
| --- | --- | --- |
| 8 voxels | 0.6 ms | 0.2 ms |
| 16 voxels | 3.2 ms | 0.2 ms |
| 32 voxels | 5.8 ms | 0.5 ms |
| 48 voxels | 12.2 ms | 0.9 ms |
| 64 voxels | 25.3 ms | 1.4 ms |

At the default strength a 48-voxel dab plus its chunk refresh measures a 14.5 ms
median, which `sculpt.frame_budget` holds under a 60 Hz frame; that is the session's
brush limit.

## Shape tools

`apply_stamp` writes a primitive -- sphere, box, cylinder, cone, torus -- in an oriented
frame, as a union (or a difference) of signed distances, so what it leaves is
immediately sculptable. `orient_stamp` builds the frame a pointer gives: centred on a
surface point (a cone stands on it, its base a tenth of its height below), its
axis along the surface normal, turned about it. `apply_tube` adds a
round cone with spherical caps: the envelope of spheres whose radii vary along
the segment. Splitting a tapered segment leaves the same distance field. Given a
`TubeBlend`, a segment joins the stroke's own shape exactly and the clay as it
was before the stroke with a polynomial smooth maximum (a fillet of 1-2.5
voxels), so the crease meshes smoothly instead of as a staircase; `tube_to`
keeps one per stroke. A stamp's `blend` (a share of its largest half-extent,
up to 48 voxels) joins it with a wider fillet: the clay's stored distances,
and a saved stamp's, are carried past their band by a two-pass chamfer
transform over the stamp's box, then met with the same smooth maximum
(smooth minimum, carving), so the fillet follows true distances rather than
over-filling where the band is clamped. In a
session, `stamp_preview` reverts the last preview and applies the new one -- what is on
screen is exactly what committing keeps -- and `stamp_commit` makes it one undo record;
`tube_to` extends a tube inside an ordinary stroke. Measured by `sculpt.shape_tools`:
every shape encloses its analytic volume to within 1.2%, a tube of radius 10 voxels to
within 0.7%, and a preview replaced, committed, undone and cancelled leaves exactly the
field it should.

### The tube's lag

The pointer does not lay clay where it is. It holds a target, and the written end
converges on it -- `dcc::tube_follow_advance`, an exponential with a 0.18 s time
constant, floored at 0.25 brush radii a second. The low floor preserves smoothing
for slow movements as well as fast ones. Two things fall out of that lag. The
written path is an average of the pointer's, so tremor never reaches the clay; and the
span between the two ends is a shape that exists before it is written, which the
viewport draws as a shaded translucent shape, including rounded caps, using the
same radius and taper limits as `tube_to`. It remains visible as a sphere when
the follower reaches the target, and previews the brush before a stroke begins. What the ghost encloses is
what mouse-up writes: ending a stroke flushes the remaining span rather than stopping
wherever the lag had reached.

The advance is ticked once a frame rather than per motion event, which is what lets a
held pen go on closing a tube it is no longer moving, and what keeps the smoothing the
same whether the tablet reports at 60 Hz or 200. A frame longer than 0.1 s is clamped
to it, so a stall cannot teleport the tube through everything the pointer crossed
meanwhile. The floor is what makes the tube arrive: an exponential alone only
approaches its target, and the last fraction of a radius would outlast the stroke.
`viewport.input_routing` measures all of it -- that a split frame lands where a whole
one does, that the step never passes the target, and that a held pointer closes the
tube exactly.

The Tube Tool panel exposes **Smoothing (seconds)** from 0.02 to 1.0 seconds;
higher values make the path trail farther and suppress more hand jitter.

Tube thickness is constant by default. **0** or **Pressure size** in the Tool panel
enables pressure sizing and its pressure curve. Pressure sizing keeps at least
35% of the chosen radius (and at least 0.75 voxels); the radius can change by at most
0.35 world units per unit of travel. This avoids a pressure drop producing a bulb
followed immediately by a needle, and holding still cannot inflate the endpoint.
The spatial taper limit also applies when pressure increases. Tube undo and redo
include the whole stroke. Profiles and editable taper lengths are not implemented.

### Grab

`SculptSession::grab_begin` / `grab_to` pull the clay under the brush along the
pointer's travel on the view plane, with a smoothstep falloff over the radius.
The field is resampled through the inverse warp, split into steps of at most
0.4 R so each step's inverse is a contraction and solved by Newton's method;
the result depends only on the anchor and the current point, so dragging back
restores the clay. A coarse lattice (stride up to 4 voxels) is interpolated
where the warp is nearly linear, with exact solves where it bends; uniform
bricks are skipped. Paint rides along, mirror copies apply, and the whole drag
is one undo step. The pull is capped at 6 R; a deep pull smooths away relief
detail. Ctrl at the press makes it a push: the clay moves away from the camera
by the length of the drag, which presses a dent or socket. Measured by `sculpt.session`: about 9 ms
per frame at a 0.3 radius on a 0.0104 grid.

## The interactive session

The viewport's automatic starting voxel size is the mesh's longest world-space
bound divided by 96 (`kDefaultSculptResolution`). This keeps a cube-shaped
initial grid below one million bounding cells, independent of import units.
Automatic sizing follows current surface bounds when converting to voxels.
Manual sizes/density override it for the current mesh; switching objects
restores the default. The initial brush radius is 10 voxels, with per-chunk
updates. Thin details can require a finer setting; density is a performance
and detail tradeoff, not a universal latency guarantee.

In voxel mode, `-` / `=` and Ctrl+[/] adjust the prospective size only.
The separate Apply Voxel Remesh action (`Ctrl+R`) shows geometry and paint
estimates, confirms heavy work, and rejects more than 64 million padded
working cells before replacement. Previewing finer voxels does not change
brush bounds; applying the grid does. The old 384-cell prospective ceiling
is superseded by these execution budgets.

`SculptSession` is the volume the viewport drives. It has no workspace wall: raycasts
are bounded by the content's own brick bounds, and a dab is refused only when it is
nowhere near the content. Brush radius is bounded in voxels, 0.75 to 48. Dabs land every
`spacing` along the pointer's path (up to `kSculptMaxSpacing`, 3 radii: past 2 the
dabs stop touching, so an alpha lays separate prints, each carrying the whole pass at its
centre) with pressure interpolated between events -- the heading handed on as
`apply_sculpt_stroke`'s `lead_in`, so a follow-stroke alpha turns on every dab -- and each
stroke raycasts the surface as it stood when the stroke began. `surface_normal` and
`last_effect` (cells changed, furthest surface travel) feed the viewport's reticle, and
`brush_reticle` gives it the brush's radius, half-falloff radius and per-stroke
displacement from the brush's own arithmetic -- which the tuning test checks against
measured strokes.

`X` toggles X symmetry; `Shift+X`, `Shift+Y` and `Shift+Z` name the three
mirror axes. Voxel and surface sculpting both support these axes, about the
active object's origin and oriented frame rather than the world origin.
Symmetry > Show Mirror Plane (on by default) draws each active mirror plane
in its axis colour through that origin, sized to the object, so an origin
that is not at the object's middle is visible before a stroke lands wrong.
The viewport displays Blender-style axis names while density storage remains
in the engine's Y-up frame. See [Viewport UX](VIEWPORT_UX.md).

### The Tool tab in workflow order

Voxel sculpting lists its tools and brushes in four numbered stages, the
order a sculpt is made in, each hint saying what the brush is for:

1. **Block Out**: Stamp, Tube, Draw, Subtract. Big masses and long forms
   such as limbs and ribs.
2. **Build**: Clay Strips, Clay Add, Inflate, Smooth. Volume in thin layers,
   smoothed between passes.
3. **Planes**: Flatten, Scrape, Fill.
4. **Detail**: Crease, Pinch, Height Stamp.

Grab sits apart under Adjust, since proportions get fixed at any stage, and
Paint under Colour. Draw is the brush once called Add (the agent's
`voxel_brush.mode` value is now `draw`). Each voxel brush keeps its own strength: picking
it brings back what it was last used at, starting from a per-brush default
(Clay Add and Clay Strips 0.15, Inflate 0.2, Draw and Subtract 0.25, Smooth
0.5, Flatten and Scrape 0.35, the rest 0.3), so low-strength clay and
strong smoothing need no adjusting each time.

Surface sculpting lists its 27 brushes in the same stages: Block Out (Draw,
Clay, Snake Hook), Build (Clay Strips, Clay Thumb, Layer, Plateau, Inflate,
Smooth), Planes (Flatten, Scrape, Multiplane Scrape, Fill), Detail (Crease,
Draw Sharp, Pinch), Adjust (Grab, Elastic Grab, Pose, Rotate, Nudge,
Thumb) and Topology & Masks (Mask, Face Sets, Relax, Subdivide, Collapse).
Its brushes keep their own strengths too, starting at 0.2 for the clay
brushes and Inflate, 0.5 for Smooth, Relax, Nudge and Thumb (the two follow
the pointer fully from 0.5), 0.35 for the plane cutters and 0.3 otherwise.

### Hard-surface brushes

`scrape` and `fill` are the two halves of flatten: each dab fits the same plane to
the surface under it, and then one only cuts down to that plane and the other only
fills up to it. They are one piece of arithmetic run in two directions, so each
inverted lands exactly where the other lands forward -- `sculpt.brush_tuning` pins
that equality, because the day they drift apart is the day one of them has grown a
special case. Neither runs away: measured on a raised ridge, fill gains 0.20 radii
over its first five passes and 0.04 over the next six, where add goes on climbing.
The plane is refitted under every dab, so they decelerate rather than stopping dead.

`pinch` is the odd one in the set. Every other brush writes a new distance at the
cell it is looking at; pinch takes the distance from a point a little further out
and puts it here, which is the same thing as drawing the surface in toward the
dab's axis. Inverted it reads from inside instead and the surface spreads. Because
it moves the surface across itself rather than along its normal, its reticle has no
stem, and on a ridge it moves the flanks while the crest barely shifts -- which is
what separates a pinch from a carve that happens to be narrow.

### Height Stamp

`height_stamp` (**Height Stamp** in the brush list) takes the brush alpha as
true height, as ZBrush and 3DCoat stamp an alpha. One press lays one dab: the
surface moves out along its own normal by the alpha's grey times the depth, where
the depth is strength times the radius. Black stays where it was and white rises
the whole depth. Ctrl sinks the surface by the same amount instead. The field is
a distance in voxels, so adding the height to it moves the surface by exactly that
much; the curve underneath is kept, and nothing is flattened to a plane. The image
is read across the dab plane with the brush's rotation and scale and no radial
falloff on top of it; with no alpha loaded, the stamp is a dome of the falloff.
One press places one stamp, so stamps never stack. Dragging sizes and turns it,
as ZBrush's DragRect does: the press is the stamp's centre, the drag's length on
screen sets its radius and its direction turns the alpha. The clay shows the
stamp live while dragging; releasing keeps it as one undo step, and a right click
or Esc takes it back. A click without a drag stamps at the brush radius. The alpha is 8-bit here, so the deepest stamps step in 1/255 of the
depth. `sculpt.sparse_voxel` covers the height and its inversion, and
`sculpt.interactive_session` covers one stamp a press and the dragged stamp's
live preview, commit and cancel.

### Stroke modes

`M` cycles freehand, line and spline. Freehand is the pointer itself. A line is
pressed and dragged and laid on release; a spline takes a click per control, lays
on Enter, takes the last control back on Backspace and drops the lot on Escape.
Both are shown before any of them is written, with a handle on every control.

Neither is a second way of sculpting. `dcc::stroke_path_samples` turns the controls
back into the same stream of points a drag would have produced -- a straight run,
or a Catmull-Rom through every control rather than near it -- and the session
spaces its own dabs along that, so a line dab is a dab like any other and the tube
writer takes the path unchanged. The first click fixes the stroke plane the way a
tube's first hit does, so a path can be drawn off the silhouette. `viewport.input_routing`
measures the sampler: even spacing with no gaps or pile-ups, the ends landing on the
controls they were given, and the curve bowing off the straight path a polyline
would take.

In the viewport, `T` cycles Brush, Stamp, Tube, Paint and Grab. Stamp takes `1`–`5` for its shape and cuts with
Ctrl. Dragging updates a wire ghost. With **Adjust, then Enter** enabled,
release leaves a live stamp whose handles move, rotate and resize individual
axes; Shift scales uniformly and a right-drag scales the whole stamp. Enter
applies one undoable edit, Escape or a right click cancels, and clicking elsewhere applies it and begins another.
Disable that option for apply-on-release placement. Typed Scale and Rotation
remain available. World-grid alignment snaps center/size to a zoom-dependent
or explicitly typed step and rotation to 15°. The session `stamp_preview`
API evaluates geometry; the viewport calls it while the stamp is dragged out
or adjusted, at most as often as its last rewrite allows (at least 30 ms,
twice the last rewrite's time), so the clay shows the stamp throughout.
The tube trails the pointer and shows its ghost
ahead of the clay, as above. The reticle lies on the surface: its outer ring is
the radius, its inner ring where the falloff halves, and a stem along the normal shows
how far one stroke moves the surface.

### Where a large dab's time goes

`dcc_sculpt_bench phases [brush [voxels [threads]]]` breaks each dab into
gather, distance reconstruction (seed, band edge, grow, settle, or Smooth's
sweeps), blur, plane fit, decide and write, from timers in
`apply_sculpt_stroke` (`detail::sculpt_phase_times`). Measured on Windows,
16 threads, sphere 250 voxels across, default strength:

| 64-voxel dab | total | distance | of it seed + band edge | grow + settle |
| --- | --- | --- | --- | --- |
| add | 11.9 ms | 8.3 ms | 3.1 ms | 4.9 ms |
| flatten | 18.7 ms | 11.2 ms | 3.2 ms | 7.7 ms |
| smooth | 22.5 ms | 12.7 ms | 3.3 ms | 9.4 ms (sweeps) |

Reconstruction is two thirds of every dab at every size. Its full-cube
passes cover 2.25 million cells where about 80 thousand are written; the
grow and settle steps cover only the region's 85 thousand cells but read 26
scattered neighbours each across the 9 MB cube, and cost about the same
whether settled by rounds or one distance band at a time (tried: same work
on one thread). The remaining lever is the layout, not the order: a working
set of only the bricks near the surface.

**Constant tiles.** The gather records which bricks are exactly 0 or
exactly 1 (`SparseVoxelVolume::BrickClasses`), and seeding writes those
tiles' constant without reading them; the band-edge pass skips them. The
field is bit-identical with and without it in every brush at 16 to 64
voxels (the bench checksums both paths, `set_sculpt_constant_tiles`).
Seeding drops from about 2.1 to 1.4 ms at 64 voxels; whole dabs gain
0-10%, within run-to-run noise at some sizes.

## Limits

Brushes past 48 voxels need the distance reconstruction narrowed further or moved to
the GPU. Pen pressure off Windows needs the viewport built against SDL3; whether a pen
under WSLg reaches SDL at all depends on WSLg forwarding it, which has not been
verified with real hardware. Still to do: adaptive/OpenVDB-style storage for volumes
far past 400 voxels across, multiresolution, compressed undo deltas, and fsync-backed
journal durability.

## Optional performance experiments

`FORMWRIGHT_SCULPT_PROTOTYPES=ON` builds `dcc_sculpt_pipeline_bench`, an isolated
cache/worker correctness experiment. It does not change the viewport's sculpt
execution. Current results and remaining integration work are recorded in
the performance report.
